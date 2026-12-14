// Copyright 2024 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

#include <atomic>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <type_traits>

#include "pw_allocator/best_fit.h"
#include "pw_allocator/libc_allocator.h"
#include "pw_allocator/synchronized_allocator.h"
#include "pw_async_basic/dispatcher.h"
#include "pw_bytes/byte_builder.h"
#include "pw_bytes/span.h"
#include "pw_checksum/crc32.h"
#include "pw_grpc/connection.h"
#include "pw_grpc/default_send_queue.h"
#include "pw_grpc/examples/echo/echo.rpc.pwpb.h"
#include "pw_grpc/grpc_channel_output.h"
#include "pw_grpc/pw_rpc_handler.h"
#include "pw_log/log.h"
#include "pw_result/result.h"
#include "pw_rpc/internal/hash.h"
#include "pw_rpc/internal/packet.h"
#include "pw_rpc_transport/service_registry.h"
#include "pw_span/span.h"
#include "pw_status/status.h"
#include "pw_status/try.h"
#include "pw_stream/socket_stream.h"
#include "pw_stream/stream.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/mutex.h"
#include "pw_sync/thread_notification.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_thread/thread_core.h"

using pw::grpc::StreamId;

namespace {
static constexpr size_t kBufferSize = 512;

std::atomic<bool> g_fail_queue_send = false;
std::atomic<bool> g_fail_response_complete = false;

class TestSendQueue : public pw::grpc::SendQueue {
 public:
  explicit TestSendQueue(pw::grpc::SendQueue& inner)
      : inner_(inner),
        notify_thread_(notify_thread_context_.options(),
                       [this]() { RunNotifyThread(); }) {
    inner_.set_on_space_available([this]() {
      std::lock_guard cb_lock(mutex_);
      if (on_space_available_) {
        on_space_available_();
      }
    });
  }
  ~TestSendQueue() override {
    inner_.set_on_space_available(nullptr);
    set_on_space_available(nullptr);
    stop_.store(true);
    notify_.release();
    notify_thread_.join();
  }

  bool QueueSend(pw::UniquePtr<std::byte[]>&& buffer) override {
    if (g_fail_response_complete.load()) {
      if (GetType(buffer.get()) == 1 && (GetFlags(buffer.get()) & 0x01) != 0 &&
          GetStreamId(buffer.get()) != 0) {
        g_fail_response_complete.store(false);
        TriggerSpaceAvailableAsync();
        return false;
      }
    }
    if (g_fail_queue_send.load()) {
      // Only fail DATA frames on an active RPC stream (type == 0, stream_id !=
      // 0).
      if (GetType(buffer.get()) == 0 && GetStreamId(buffer.get()) != 0) {
        g_fail_queue_send.store(false);
        TriggerSpaceAvailableAsync();
        return false;
      }
    }
    return inner_.QueueSend(std::move(buffer));
  }

 private:
  void RunNotifyThread() PW_LOCKS_EXCLUDED(mutex_) {
    while (true) {
      notify_.acquire();
      if (stop_.load()) {
        return;
      }
      std::lock_guard lock(mutex_);
      if (on_space_available_) {
        on_space_available_();
      }
    }
  }

  uint8_t GetType(const std::byte* buffer) {
    return static_cast<uint8_t>(buffer[3]);
  }
  uint8_t GetFlags(const std::byte* buffer) {
    return static_cast<uint8_t>(buffer[4]);
  }
  uint32_t GetStreamId(const std::byte* buffer) {
    return (static_cast<uint32_t>(buffer[5]) << 24) |
           (static_cast<uint32_t>(buffer[6]) << 16) |
           (static_cast<uint32_t>(buffer[7]) << 8) |
           static_cast<uint32_t>(buffer[8]);
  }

  void TriggerSpaceAvailableAsync() { notify_.release(); }

  void set_on_error(ErrorHandler&& error_handler) override {
    inner_.set_on_error(std::move(error_handler));
  }

  void set_on_space_available(SpaceAvailableCallback&& callback) override
      PW_LOCKS_EXCLUDED(mutex_) {
    std::lock_guard lock(mutex_);
    on_space_available_ = std::move(callback);
  }

  void Run() override { inner_.Run(); }
  void RequestStop() override { inner_.RequestStop(); }

  pw::grpc::SendQueue& inner_;
  pw::sync::Mutex mutex_;
  SpaceAvailableCallback on_space_available_ PW_GUARDED_BY(mutex_);
  pw::sync::ThreadNotification notify_;
  std::atomic<bool> stop_{false};
  pw::thread::test::TestThreadContext notify_thread_context_;
  pw::Thread notify_thread_;
};

class EchoService
    : public ::grpc::examples::echo::pw_rpc::pwpb::Echo::Service<EchoService> {
 public:
  void UnaryEcho(pw::ConstByteSpan request,
                 pw::rpc::RawUnaryResponder& responder) {
    auto message =
        ::grpc::examples::echo::pwpb::EchoRequest::FindMessage(request);
    if (!message.ok()) {
      responder.Finish({}, pw::OkStatus()).IgnoreError();
      return;
    }

    if (message->size() < 100) {
      PW_LOG_INFO("UnaryEcho %s", message->data());
    } else {
      PW_LOG_INFO("UnaryEcho (len=%zu)", message->size());
    }

    quiet_ = message->compare("quiet") == 0;
    last_unary_responder_ = std::move(responder);
    if (quiet_) {
      return;
    }
    if (message->compare("unary_exhaust") == 0) {
      g_fail_queue_send = true;
    }
    if (message->compare("unary_complete_exhaust") == 0) {
      g_fail_response_complete = true;
    }

    std::array<std::byte, kBufferSize> mem_writer_buffer_;
    std::array<std::byte, kBufferSize> encoder_scratch_buffer_;
    pw::stream::MemoryWriter writer(mem_writer_buffer_);
    ::grpc::examples::echo::pwpb::EchoResponse::StreamEncoder encoder(
        writer, encoder_scratch_buffer_);

    auto checksum = message->rfind("crc32:", 0) == 0;
    if (checksum) {
      uint32_t crc32 = pw::checksum::Crc32::Calculate(
          pw::span(reinterpret_cast<const std::byte*>(message->data()),
                   message->size()));
      encoder.Write({.message = std::string_view(std::to_string(crc32))})
          .IgnoreError();
    } else {
      encoder.Write({.message = *message}).IgnoreError();
    }

    last_unary_responder_.Finish(writer.WrittenData(), pw::OkStatus())
        .IgnoreError();
  }

  void ServerStreamingEcho(
      const ::grpc::examples::echo::pwpb::EchoRequest::Message& request,
      ServerWriter<::grpc::examples::echo::pwpb::EchoResponse::Message>&
          writer) {
    PW_LOG_INFO("ServerStreamingEcho %s", request.message.c_str());
    quiet_ = request.message.compare("quiet") == 0;
    last_writer_ = std::move(writer);
    if (quiet_) {
      PW_LOG_INFO("not writing server streaming echo");
      return;
    }
    bool response_exhaust = request.message.compare("response_exhaust") == 0;
    if (response_exhaust) {
      auto status = last_writer_.Write({.message = "message0"});
      if (!status.ok()) {
        last_writer_.Finish(status).IgnoreError();
        return;
      }
      g_fail_response_complete = true;
      last_writer_.Finish(pw::Status::ResourceExhausted()).IgnoreError();
      return;
    }
    bool queue_exhaust = request.message.compare("queue_exhaust") == 0;
    if (queue_exhaust) {
      auto status = last_writer_.Write({.message = "message0"});
      if (!status.ok()) {
        last_writer_.Finish(status).IgnoreError();
        return;
      }
      g_fail_queue_send = true;
      status = last_writer_.Write({.message = "message1"});
      g_fail_queue_send = false;
      if (!status.ok()) {
        last_writer_.Finish(pw::Status::ResourceExhausted()).IgnoreError();
        return;
      }
      last_writer_.Finish(status).IgnoreError();
      return;
    }
    size_t num_responses = 3;
    bool block = request.message.compare("block") == 0;
    if (block) {
      num_responses = 10;
    }

    std::string big_msg(200, 'a');
    for (size_t i = 0; i < num_responses; ++i) {
      if (block) {
        auto status =
            last_writer_.Write({.message = std::string_view(big_msg)});
        if (!status.ok()) {
          PW_LOG_ERROR("Write failed with status %u", status.code());
        }
      } else {
        last_writer_.Write({.message = request.message}).IgnoreError();
      }
    }
    last_writer_.Finish(pw::OkStatus()).IgnoreError();
  }

  void ClientStreamingEcho(
      ServerReader<::grpc::examples::echo::pwpb::EchoRequest::Message,
                   ::grpc::examples::echo::pwpb::EchoResponse::Message>&
          reader) {
    PW_LOG_INFO("ClientStreamingEcho");
    last_reader_ = std::move(reader);
    last_reader_.set_on_next(
        [this](
            const ::grpc::examples::echo::pwpb::EchoRequest::Message& request) {
          quiet_ = request.message.compare("quiet") == 0;
          empty_response_ = request.message.compare("empty") == 0;
          PW_LOG_INFO("ClientStreaming message %s", request.message.c_str());
        });

    last_reader_.set_on_completion_requested([this]() {
      if (quiet_) {
        return;
      }
      if (empty_response_) {
        // This response message encodes to zero bytes.
        last_reader_.Finish({}, pw::OkStatus()).IgnoreError();
        return;
      }
      last_reader_.Finish({.message = "done"}).IgnoreError();
    });
  }

  void BidirectionalStreamingEcho(
      ServerReaderWriter<::grpc::examples::echo::pwpb::EchoRequest::Message,
                         ::grpc::examples::echo::pwpb::EchoResponse::Message>&
          reader_writer) {
    PW_LOG_INFO("BidirectionalStreamingEcho");
    last_reader_writer_ = std::move(reader_writer);
    last_reader_writer_.set_on_completion_requested([this]() {
      if (quiet_) {
        return;
      }
      last_reader_writer_.Finish(pw::OkStatus()).IgnoreError();
    });
    last_reader_writer_.set_on_next(
        [this](
            const ::grpc::examples::echo::pwpb::EchoRequest::Message& request) {
          PW_LOG_INFO("BidiStreaming message %s", request.message.c_str());
          quiet_ = request.message.compare("quiet") == 0;
          if (quiet_) {
            return;
          }
          if (request.message == "latch_then_data") {
            (void)last_reader_writer_.Write({.message = "latched"});
            g_fail_response_complete = true;
            last_reader_writer_.Finish(pw::Status::ResourceExhausted())
                .IgnoreError();
            return;
          }
          last_reader_writer_.Write({.message = request.message}).IgnoreError();
        });
  }

 private:
  pw::rpc::RawUnaryResponder last_unary_responder_{};
  ServerWriter<::grpc::examples::echo::pwpb::EchoResponse::Message>
      last_writer_{};
  ServerReader<::grpc::examples::echo::pwpb::EchoRequest::Message,
               ::grpc::examples::echo::pwpb::EchoResponse::Message>
      last_reader_{};
  ServerReaderWriter<::grpc::examples::echo::pwpb::EchoRequest::Message,
                     ::grpc::examples::echo::pwpb::EchoResponse::Message>
      last_reader_writer_{};
  bool quiet_ = false;
  bool empty_response_ = false;
};

class ConnectionThreadBase {
 protected:
  pw::async::BasicDispatcher test_read_dispatcher_;
  pw::grpc::DefaultSendQueue default_send_queue_;
  TestSendQueue test_send_queue_;
  ConnectionThreadBase(
      pw::stream::NonSeekableReaderWriter& stream,
      pw::allocator::SynchronizedAllocator<pw::sync::Mutex>& send_allocator)
      : default_send_queue_(stream, send_allocator),
        test_send_queue_(default_send_queue_) {}
};

class ConnectionThread : private ConnectionThreadBase,
                         public pw::grpc::Connection,
                         public pw::thread::ThreadCore {
 public:
  // The ConnectionCloseCallback will be called when this thread is shutting
  // down and all data has finished sending. It will be called from this
  // ConnectionThread.
  using ConnectionCloseCallback = pw::Function<void()>;

  ConnectionThread(
      pw::stream::NonSeekableReaderWriter& stream,
      const pw::thread::Options& send_thread_options,
      pw::grpc::Connection::RequestCallbacks& callbacks,
      ConnectionCloseCallback&& connection_close_callback,
      pw::allocator::SynchronizedAllocator<pw::sync::Mutex>*
          message_assembly_allocator,
      pw::allocator::SynchronizedAllocator<pw::sync::Mutex>& send_allocator,
      pw::allocator::SynchronizedAllocator<pw::sync::Mutex>* read_allocator)
      : ConnectionThreadBase(stream, send_allocator),
        pw::grpc::Connection(stream.as_reader(),
                             test_send_queue_,
                             callbacks,
                             message_assembly_allocator,
                             send_allocator,
                             std::move(connection_close_callback),
                             /*read_allocator=*/read_allocator,
                             &test_read_dispatcher_),
        send_queue_thread_options_(send_thread_options) {}

  // Process the connection. Does not return until the connection is closed.
  void Run() override {
    pw::Thread read_thread(send_queue_thread_options_,
                           [this]() { test_read_dispatcher_.Run(); });
    pw::Thread send_thread(send_queue_thread_options_,
                           [this]() { default_send_queue_.Run(); });
    pw::Status status = ProcessConnectionPreface();
    if (!status.ok())
      PW_LOG_ERROR("Preface failed: %d", status.code());
    while (status.ok()) {
      status = ProcessFrame();
      if (!status.ok())
        PW_LOG_ERROR("ProcessFrame failed: %d", status.code());
    }

    test_read_dispatcher_.RequestStop();
    read_thread.join();
    default_send_queue_.RequestStop();
    send_thread.join();
    CloseConnection();
  }

 private:
  const pw::thread::Options& send_queue_thread_options_;
};

constexpr uint32_t kTestChannelId = 1;

}  // namespace

int main(int argc, char* argv[]) {
  std::vector<std::string> args(argv, argv + argc);
  uint16_t port = 3400;
  int num_connections = 1;

  if (args.size() > 1) {
    if (args[1] == "--help") {
      PW_LOG_INFO("Usage: [port=3400] [num_connections=1]");
      PW_LOG_INFO(
          "  num_connections positional arg sets how many socket connections "
          "should be processed before exit");
      exit(0);
    }
    port = static_cast<uint16_t>(stoi(args[1]));
  }

  if (args.size() > 2) {
    num_connections = stoi(args[2]);
  }

  std::setbuf(stdout, nullptr);  // unbuffered stdout

  pw::stream::ServerSocket server;
  pw::grpc::GrpcChannelOutput rpc_egress;
  std::array<pw::rpc::Channel, 1> tx_channels(
      {pw::rpc::Channel::Create<kTestChannelId>(&rpc_egress)});
  pw::rpc::ServiceRegistry service_registry(tx_channels);

  EchoService echo_service;
  service_registry.RegisterService(echo_service);

  pw::grpc::PwRpcHandler handler(kTestChannelId,
                                 service_registry.client_server().server());
  rpc_egress.set_callbacks(handler);

  PW_LOG_INFO("Main.Listen on port=%d", port);
  if (auto status = server.Listen(port); !status.ok()) {
    PW_LOG_ERROR("Main.Listen failed code=%d", status.code());
    return 1;
  }

  for (int i = 0; i < num_connections; ++i) {
    PW_LOG_INFO("Main.Accept");
    auto socket = server.Accept();
    if (!socket.ok()) {
      PW_LOG_ERROR("Main.Accept failed code=%d", socket.status().code());
      return 1;
    }

    PW_LOG_INFO("Main.Run");

    using ReadBlockAllocator = pw::allocator::BestFitAllocator<>;
    constexpr size_t kMaxSendQueueSize = 4096;
    constexpr size_t kMaxReadWindowSize = 64 * 1024;
    constexpr size_t kMaxActiveBlocks = 64;
    constexpr size_t kReadAllocatorOverhead =
        kMaxActiveBlocks * ReadBlockAllocator::BlockType::kBlockOverhead;
    constexpr size_t kReadQueueOverhead = 2 * 1024;
    constexpr size_t kMaxReadBufferSize =
        kMaxReadWindowSize + kReadAllocatorOverhead + kReadQueueOverhead;
    pw::allocator::LibCAllocator raw_message_assembly_allocator;
    pw::allocator::SynchronizedAllocator<pw::sync::Mutex>
        message_assembly_allocator(raw_message_assembly_allocator);

    std::array<std::byte, kMaxReadBufferSize> read_allocator_data;
    ReadBlockAllocator raw_read_allocator(read_allocator_data);
    pw::allocator::SynchronizedAllocator<pw::sync::Mutex> read_allocator(
        raw_read_allocator);

    std::array<std::byte, kMaxSendQueueSize> send_allocator_data;
    pw::allocator::BestFitAllocator<> raw_send_allocator(send_allocator_data);
    pw::allocator::SynchronizedAllocator<pw::sync::Mutex> send_allocator(
        raw_send_allocator);
    pw::thread::test::TestThreadContext connection_thread_context;
    pw::thread::test::TestThreadContext send_thread_context;
    ConnectionThread conn(
        *socket,
        send_thread_context.options(),
        handler,
        [&socket]() { socket->Close(); },
        &message_assembly_allocator,
        send_allocator,
        &read_allocator);
    rpc_egress.set_connection(conn);

    pw::Thread conn_thread(connection_thread_context.options(), conn);
    conn_thread.join();
    rpc_egress.clear_connection();
  }

  PW_LOG_INFO("Main.Run completed");
  return 0;
}

// Copyright 2026 The Pigweed Authors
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

#include "pw_perf_test/perf_test.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>
#include <utility>

#include "pw_allocator/first_fit.h"
#include "pw_assert/check.h"
#include "pw_async2/await.h"
#include "pw_async2/basic_dispatcher.h"
#include "pw_async2/context.h"
#include "pw_async2/future_task.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_buf/buf.h"
#include "pw_bytes/span.h"
#include "pw_rpc2/benchmark_service.h"
#include "pw_rpc2/client.h"
#include "pw_rpc2/internal/packet.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/server.h"
#include "pw_rpc2/service_client.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"
#include "pw_rpc2/writer.h"
#include "pw_transport/forwarding_socket.h"

namespace pw::rpc2 {
namespace {

constexpr size_t kArenaBytes = 16 * 1024;
alignas(std::max_align_t) std::array<std::byte, kArenaBytes> g_arena_storage;

class BenchmarkEnvironment {
 public:
  static constexpr uint16_t kDefaultQueueDepth = 16;

  explicit BenchmarkEnvironment(uint16_t queue_depth = kDefaultQueueDepth)
      : allocator_(ByteSpan(g_arena_storage)),
        transport_(allocator_,
                   {
                       .queue_depth = queue_depth,
                       .max_message_size_bytes = 512,
                   }),
        server_(allocator_, dispatcher_) {
    PW_CHECK_OK(server_.RegisterListenerBlocking(transport_));
    PW_CHECK_OK(server_.RegisterService(benchmark_service_));
    server_.Start();

    async2::FutureTask connect_task(
        Client::Connect(dispatcher_, allocator_, transport_));
    dispatcher_.Post(connect_task);
    dispatcher_.RunUntilStalled();
    PW_CHECK(connect_task.value().ok());
    client_ = std::move(*connect_task.value());
    client_stub_ = BenchmarkClient(client_);
  }

  ~BenchmarkEnvironment() {
    auto client_closed = client_.Close();
    auto server_closed = server_.Close();
    dispatcher_.RunUntilStalled();
  }

  pw::async2::BasicDispatcher& dispatcher() { return dispatcher_; }
  BenchmarkClient& client_stub() { return client_stub_; }

 private:
  pw::allocator::FirstFitAllocator<> allocator_;
  pw::async2::BasicDispatcher dispatcher_;
  transport::ForwardingTransport transport_;
  BenchmarkService benchmark_service_;
  Server server_;
  Client client_;
  BenchmarkClient client_stub_;
};

// =============================================================================
// Benchmark 1: Zero-Copy Packet Header Encode/Decode Overhead
// =============================================================================
void BenchmarkPacketHeaderZeroCopy(pw::perf_test::State& state) {
  pw::allocator::FirstFitAllocator<> allocator(g_arena_storage);
  const char kPayload[] =
      "Pigweed RPC2 Zero-Copy Packet Header Performance Test";
  const size_t kPayloadLen = sizeof(kPayload) - 1;

  while (state.KeepRunning()) {
    auto packet = internal::OutboundPacket::ClientMessage(42);
    size_t size = packet.payload_offset() + kPayloadLen;
    auto data = pw::Buf::Allocate(allocator, size);
    std::memcpy(data.data() + packet.payload_offset(), kPayload, kPayloadLen);
    pw::Buf encoded = packet.Encode(std::move(data), kPayloadLen);
    PW_CHECK(encoded != nullptr);

    internal::InboundPacket decoded =
        internal::InboundPacket::Decode(pw::ConstBuf(std::move(encoded)));
    PW_CHECK(decoded != nullptr);
    pw::ConstBuf released = std::move(decoded).TakePayload();
    PW_CHECK_INT_EQ(released.size(), kPayloadLen);
  }
}
PW_PERF_TEST(PacketHeaderZeroCopy, BenchmarkPacketHeaderZeroCopy);

// =============================================================================
// Benchmark 2: Unary Round-Trip Latency (Echo)
// =============================================================================
class SyncUnaryCaller : public async2::Task {
 public:
  explicit SyncUnaryCaller(BenchmarkClient& client)
      : stub_(client), done_(false) {}

  void Start() {
    req_fut_ = stub_.Echo(sizeof(BenchmarkRequest));
    resp_fut_ = RawResponseFuture();
    sending_request_ = true;
    done_ = false;
  }

  bool done() const { return done_; }

 private:
  async2::Poll<> DoPend(async2::Context& cx) override {
    if (done_) {
      return async2::Ready();
    }
    if (sending_request_) {
      PW_AWAIT(RpcResult<RawUnaryReservation> reservation, req_fut_, cx);
      PW_CHECK(reservation.ok());
      std::memset(reservation->data(), 0x5A, sizeof(BenchmarkRequest));
      RpcResult<RawResponseFuture> resp_fut =
          reservation->Commit(sizeof(BenchmarkRequest));
      PW_CHECK(resp_fut.ok());
      resp_fut_ = std::move(*resp_fut);
      sending_request_ = false;
    }
    PW_AWAIT(RpcResult<pw::ConstBuf> resp, resp_fut_, cx);
    PW_CHECK(resp.ok());
    PW_CHECK_INT_EQ(resp->size(), sizeof(BenchmarkResponse));
    done_ = true;
    return async2::Ready();
  }

  BenchmarkClient& stub_;
  RawUnaryReserveFuture req_fut_;
  RawResponseFuture resp_fut_;
  bool sending_request_ = false;
  bool done_;
};

void BenchmarkUnaryEchoRoundTrip(pw::perf_test::State& state) {
  BenchmarkEnvironment env;
  SyncUnaryCaller caller(env.client_stub());

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(UnaryEchoRoundTrip, BenchmarkUnaryEchoRoundTrip);

// =============================================================================
// Benchmarks 3 & 4: Client Streaming Upload Goodput (N=10, N=250)
// =============================================================================
class UploadBenchmarkTask : public async2::Task {
 public:
  UploadBenchmarkTask(BenchmarkClient& client,
                      uint32_t num_packets,
                      uint32_t delay_cycles)
      : stub_(client),
        num_packets_(num_packets),
        delay_cycles_(delay_cycles),
        sent_count_(0),
        close_sent_(false),
        done_(false) {}

  void Start() {
    call_fut_.emplace(stub_.Upload());
    sent_count_ = 0;
    close_sent_ = false;
    done_ = false;
    stream_.reset();
    res_fut_ = ReserveWriteFuture();
    close_fut_ = WriteFuture<>();
    response_fut_ = pw::rpc2::RawReadFuture();
  }

  bool done() const { return done_; }

 private:
  async2::Poll<> DoPend(async2::Context& cx) override {
    if (done_) {
      return async2::Ready();
    }
    if (!stream_.has_value()) {
      PW_AWAIT(auto call_res, *call_fut_, cx);
      PW_CHECK(call_res.ok());
      stream_.emplace(std::move(*call_res));
    }

    auto& writer = stream_->writer();

    while (sent_count_ < num_packets_) {
      if (!res_fut_.is_pendable()) {
        res_fut_ = writer.ReserveWrite(sizeof(BenchmarkRequest));
      }
      PW_AWAIT(RpcResult<WriteReservation> res, res_fut_, cx);
      PW_CHECK(res.ok());
      std::memset(res->data(), 0, sizeof(BenchmarkRequest));
      if (sent_count_ == 0) {
        StreamControlHeader header{};
        header.num_packets = num_packets_;
        header.delay_cycles = delay_cycles_;
        PW_CHECK(
            header.Encode(ByteSpan(res->data(), sizeof(BenchmarkRequest))));
      }
      PW_CHECK(res->Commit(sizeof(BenchmarkRequest)).ok());
      sent_count_++;
    }

    if (!close_sent_) {
      if (!close_fut_.is_pendable()) {
        close_fut_ = writer.Finish();
      }
      PW_AWAIT(RpcStatus status, close_fut_, cx);
      close_sent_ = true;
      PW_CHECK(status.ok());
    }

    if (!response_fut_.is_pendable()) {
      response_fut_ = stream_->ReadResponse();
    }
    PW_AWAIT(RpcResult<pw::ConstBuf> resp, response_fut_, cx);
    PW_CHECK(resp.ok());
    std::optional<StreamControlHeader> resp_header =
        StreamControlHeader::Decode(ConstByteSpan(resp->data(), resp->size()));
    PW_CHECK(resp_header.has_value());
    PW_CHECK_INT_EQ(resp_header->num_packets, num_packets_);
    done_ = true;
    return async2::Ready();
  }

  BenchmarkClient& stub_;
  uint32_t num_packets_;
  uint32_t delay_cycles_;
  uint32_t sent_count_;
  bool close_sent_;
  bool done_;
  std::optional<RawClientStreamFuture> call_fut_;
  std::optional<ClientStreamCall<pw::ConstBuf, pw::ConstBuf>> stream_;
  ReserveWriteFuture res_fut_;
  WriteFuture<> close_fut_;
  pw::rpc2::RawReadFuture response_fut_;
};

void BenchmarkUploadGoodputSmallBurst(pw::perf_test::State& state) {
  BenchmarkEnvironment env;
  UploadBenchmarkTask caller(env.client_stub(), 10, 0);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(UploadGoodputSmallBurst, BenchmarkUploadGoodputSmallBurst);

void BenchmarkUploadGoodputSustained(pw::perf_test::State& state) {
  BenchmarkEnvironment env;
  UploadBenchmarkTask caller(env.client_stub(), 250, 0);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(UploadGoodputSustained, BenchmarkUploadGoodputSustained);

// =============================================================================
// Benchmarks 5 & 6: Server Streaming Download Goodput (N=10, N=250)
// =============================================================================
class DownloadBenchmarkTask : public async2::Task {
 public:
  DownloadBenchmarkTask(BenchmarkClient& client,
                        uint32_t num_packets,
                        uint32_t delay_cycles)
      : stub_(client),
        num_packets_(num_packets),
        delay_cycles_(delay_cycles),
        received_count_(0),
        current_delay_(0),
        done_(false) {}

  void Start() {
    req_fut_ = stub_.Download(sizeof(BenchmarkRequest));
    received_count_ = 0;
    current_delay_ = 0;
    done_ = false;
    reader_.reset();
    read_fut_ = RawReadFuture();
  }

  bool done() const { return done_; }

 private:
  async2::Poll<> DoPend(async2::Context& cx) override {
    if (done_) {
      return async2::Ready();
    }
    if (!reader_.has_value()) {
      PW_AWAIT(RpcResult<RawServerStreamReservation> reservation, req_fut_, cx);
      PW_CHECK(reservation.ok());
      std::memset(reservation->data(), 0, sizeof(BenchmarkRequest));
      StreamControlHeader header{};
      header.num_packets = num_packets_;
      header.delay_cycles = 0;  // fast server sending rate
      PW_CHECK(header.Encode(
          ByteSpan(reservation->data(), sizeof(BenchmarkRequest))));
      RpcResult<RawReader> reader =
          reservation->Commit(sizeof(BenchmarkRequest));
      PW_CHECK(reader.ok());
      reader_.emplace(std::move(*reader));
    }

    while (true) {
      if (!read_fut_.is_pendable()) {
        if (current_delay_ < delay_cycles_) {
          current_delay_++;
          cx.ReEnqueue();
          return async2::Pending();
        }
        current_delay_ = 0;
        read_fut_ = reader_->Read();
      }
      PW_AWAIT(RpcResult<pw::ConstBuf> msg, read_fut_, cx);
      if (!msg.ok()) {
        PW_CHECK(msg.status().IsEndOfStream());
        PW_CHECK_INT_EQ(received_count_, num_packets_);
        done_ = true;
        return async2::Ready();
      }
      received_count_++;
    }
  }

  BenchmarkClient& stub_;
  uint32_t num_packets_;
  uint32_t delay_cycles_;
  uint32_t received_count_;
  uint32_t current_delay_;
  bool done_;
  RawServerStreamReserveFuture req_fut_;
  std::optional<Reader<pw::ConstBuf>> reader_;
  RawReadFuture read_fut_;
};

void BenchmarkDownloadGoodputSmallBurst(pw::perf_test::State& state) {
  BenchmarkEnvironment env;
  DownloadBenchmarkTask caller(env.client_stub(), 10, 0);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(DownloadGoodputSmallBurst, BenchmarkDownloadGoodputSmallBurst);

void BenchmarkDownloadGoodputSustained(pw::perf_test::State& state) {
  BenchmarkEnvironment env;
  DownloadBenchmarkTask caller(env.client_stub(), 250, 0);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(DownloadGoodputSustained, BenchmarkDownloadGoodputSustained);

// =============================================================================
// Benchmarks 7 & 8: Constrained Transport Queue & Cooperative Yielding
// =============================================================================
// Constrains ForwardingTransport to `queue_depth = 4` (actual transport buffer
// backpressure) and inserts 2 cooperative dispatcher yields per packet
// (`delay_cycles = 2`) to measure combined `ReserveWrite` queue-full pacing and
// dispatcher re-enqueue overhead. On an idle target, `delay_cycles` primarily
// exercises dispatcher task-switching latency; real transport backpressure
// comes from the bounded queue depth (or concurrent workloads on a live board).
void BenchmarkUploadConstrainedQueueYields(pw::perf_test::State& state) {
  BenchmarkEnvironment env(/*queue_depth=*/4);
  // delay_cycles = 2 inserts two cooperative dispatcher yields per packet read.
  UploadBenchmarkTask caller(env.client_stub(), 50, 2);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(UploadConstrainedQueueYields,
             BenchmarkUploadConstrainedQueueYields);

void BenchmarkDownloadConstrainedQueueYields(pw::perf_test::State& state) {
  BenchmarkEnvironment env(/*queue_depth=*/4);
  // delay_cycles = 2 inserts two cooperative dispatcher yields per packet read.
  DownloadBenchmarkTask caller(env.client_stub(), 50, 2);

  while (state.KeepRunning()) {
    caller.Start();
    env.dispatcher().Post(caller);
    env.dispatcher().RunUntilStalled();
    PW_CHECK(caller.done());
  }
}
PW_PERF_TEST(DownloadConstrainedQueueYields,
             BenchmarkDownloadConstrainedQueueYields);

}  // namespace
}  // namespace pw::rpc2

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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>
#include <utility>

#include "pw_allocator/testing.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future_task.h"
#include "pw_bytes/endian.h"
#include "pw_rpc2/internal/call.h"
#include "pw_rpc2/internal/client_connection_task.h"
#include "pw_rpc2/internal/packet.h"
#include "pw_rpc2/internal/packet_testing.h"
#include "pw_rpc2/internal/server_connection_task.h"
#include "pw_rpc2/internal/server_task.h"
#include "pw_rpc2/internal/test_utils.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/writer.h"
#include "pw_transport/transport.h"
#include "pw_unit_test/framework.h"

namespace pw::rpc2 {
namespace {

namespace flags = ::pw::rpc2::internal::flags;

TEST(RawReaderWriterTest, RequireValidCallAndExposeCallId) {
  allocator::test::AllocatorForTest<16384> allocator;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = allocator.MakeShared<internal::ClientConnectionTask>(
      internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 123u);
  ASSERT_NE(call, nullptr);

  auto reader = internal::CallAccess::Create<RawReader>(call);
  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  EXPECT_EQ(internal::CallAccess::call_id(reader), 123u);
  EXPECT_EQ(internal::CallAccess::call_id(writer), 123u);
  EXPECT_FALSE(writer.is_closed());
}

// Verifies that calling Read() on a default-constructed empty RawReader
// returns an unpendable, incomplete RawReadFuture without crashing.
TEST(RawReaderWriterTest, DefaultConstructedEmptyRawReaderIsUnpendable) {
  RawReader empty_reader;
  auto fut = empty_reader.Read();
  EXPECT_FALSE(fut.is_pendable());
  EXPECT_FALSE(fut.is_complete());
}

// Verifies that RawWriter frames a streaming message followed by Finish().
TEST(RawWriterTest, WritesMessageAndFinish) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 77u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  // 1. Reserve 10 bytes, write 3 bytes, and commit 3 bytes.
  async2::FutureTask task1(writer.ReserveWrite(10));
  dispatcher.Post(task1);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task1.value().ok());
  WriteReservation& res1 = *task1.value();
  EXPECT_GE(res1.size(), 10u);
  EXPECT_EQ(static_cast<size_t>(res1.end() - res1.begin()), res1.size());
  EXPECT_EQ(static_cast<size_t>(res1.cend() - res1.cbegin()), res1.size());
  res1[0] = std::byte(1);
  res1[1] = std::byte(2);
  res1[2] = std::byte(3);
  PW_TEST_EXPECT_OK(res1.Commit(3));
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  auto decode1 = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode1, nullptr);
  EXPECT_EQ(decode1.type(), internal::PacketType::Make<flags::kHasPayload>());
  EXPECT_EQ(decode1.call_id(), 77u);
  ASSERT_EQ(decode1.payload().size(), 3u);
  EXPECT_EQ(decode1.payload()[0], std::byte(1));
  EXPECT_EQ(decode1.payload()[1], std::byte(2));
  EXPECT_EQ(decode1.payload()[2], std::byte(3));

  // 2. Write second message from borrowed bytes
  const std::byte msg2[2] = {std::byte(10), std::byte(20)};
  async2::FutureTask task2(writer.WriteCopy(ConstBuf::Unowned(msg2)));
  dispatcher.Post(task2);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task2.has_value() && task2.value().ok());
  EXPECT_EQ(raw_conn->commit_count(), 2u);

  auto decode2 = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode2, nullptr);
  EXPECT_EQ(decode2.type(), internal::PacketType::Make<flags::kHasPayload>());
  EXPECT_EQ(decode2.call_id(), 77u);
  EXPECT_EQ(decode2.payload().size(), 2u);
  EXPECT_EQ(decode2.payload()[0], std::byte(10));
  EXPECT_EQ(decode2.payload()[1], std::byte(20));

  // 3. Finish stream
  async2::FutureTask task3(writer.Finish());
  dispatcher.Post(task3);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task3.has_value() && task3.value().ok());
  EXPECT_TRUE(writer.is_closed());
  EXPECT_EQ(raw_conn->commit_count(), 3u);

  auto decode3 = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode3, nullptr);
  EXPECT_EQ(decode3.type(), internal::PacketType::Make<flags::kStreamEnd>());

  task1.Deregister();
  task2.Deregister();
  task3.Deregister();
}

// Raw writers are the typed writers with `ConstBuf` messages.
static_assert(std::is_same_v<RawWriter, Writer<ConstBuf>>);
static_assert(std::is_same_v<RawUnaryWriter, UnaryWriter<ConstBuf>>);

// Every writer copies bytes with `WriteCopy()` or `FinishCopy()`. Raw writers
// have no `Write()` or `Finish()` that takes a message.
template <typename W, typename Arg, typename = void>
constexpr bool kHasWrite = false;
template <typename W, typename Arg>
constexpr bool kHasWrite<
    W,
    Arg,
    std::void_t<decltype(std::declval<W&>().Write(std::declval<Arg>()))>> =
    true;

template <typename W, typename Arg, typename = void>
constexpr bool kHasFinish = false;
template <typename W, typename Arg>
constexpr bool kHasFinish<
    W,
    Arg,
    std::void_t<decltype(std::declval<W&>().Finish(std::declval<Arg>()))>> =
    true;

static_assert(!kHasWrite<RawWriter, ConstBuf>);
static_assert(!kHasWrite<RawWriter, const ConstBuf&>);
static_assert(!kHasFinish<RawUnaryWriter, ConstBuf>);
static_assert(!kHasFinish<RawUnaryWriter, const ConstBuf&>);

// `ConstBuf` is move-only, so an owned message must be moved in.
template <typename W, typename = void>
constexpr bool kWriteCopiesLvalue = false;
template <typename W>
constexpr bool
    kWriteCopiesLvalue<W,
                       std::void_t<decltype(std::declval<W&>().WriteCopy(
                           std::declval<ConstBuf&>()))>> = true;

template <typename W, typename = void>
constexpr bool kFinishCopiesLvalue = false;
template <typename W>
constexpr bool
    kFinishCopiesLvalue<W,
                        std::void_t<decltype(std::declval<W&>().FinishCopy(
                            std::declval<ConstBuf&>()))>> = true;

static_assert(!kWriteCopiesLvalue<RawWriter>);
static_assert(!kFinishCopiesLvalue<RawUnaryWriter>);
static_assert(
    std::is_same_v<decltype(std::declval<RawWriter&>().WriteCopy(ConstBuf())),
                   WriteFuture<ConstBuf>>);
static_assert(std::is_same_v<
              decltype(std::declval<RawUnaryWriter&>().FinishCopy(ConstBuf())),
              WriteFuture<ConstBuf>>);

// Typed writers serialize messages with `Write()` or `Finish()` and also copy
// encoded messages from a `ConstBuf`.
struct TypedMessage {
  int value;
};

static_assert(kHasWrite<Writer<TypedMessage>, const TypedMessage&>);
static_assert(kHasWrite<Writer<TypedMessage>, TypedMessage>);
static_assert(kHasFinish<UnaryWriter<TypedMessage>, const TypedMessage&>);
static_assert(kHasFinish<UnaryWriter<TypedMessage>, TypedMessage>);
static_assert(!kWriteCopiesLvalue<Writer<TypedMessage>>);
static_assert(!kFinishCopiesLvalue<UnaryWriter<TypedMessage>>);
static_assert(std::is_same_v<decltype(std::declval<Writer<TypedMessage>&>()
                                          .WriteCopy(ConstBuf())),
                             WriteFuture<ConstBuf>>);
static_assert(std::is_same_v<decltype(std::declval<UnaryWriter<TypedMessage>&>()
                                          .FinishCopy(ConstBuf())),
                             WriteFuture<ConstBuf>>);

// Messages whose serializer reports `kHasCallbacks = true` can only be moved
// into `Write()` or `Finish()`, never copied from an lvalue.
struct CallbackTypedMessage {
  struct Serializer {
    static constexpr bool kHasCallbacks = true;
  };
  int value;
};

static_assert(internal::kHasCallbacks<CallbackTypedMessage>);
static_assert(!internal::kIsCopyableMessage<CallbackTypedMessage>);
static_assert(
    !kHasWrite<Writer<CallbackTypedMessage>, const CallbackTypedMessage&>);
static_assert(!kHasWrite<Writer<CallbackTypedMessage>, CallbackTypedMessage&>);
static_assert(kHasWrite<Writer<CallbackTypedMessage>, CallbackTypedMessage>);
static_assert(!kHasFinish<UnaryWriter<CallbackTypedMessage>,
                          const CallbackTypedMessage&>);
static_assert(
    !kHasFinish<UnaryWriter<CallbackTypedMessage>, CallbackTypedMessage&>);
static_assert(
    kHasFinish<UnaryWriter<CallbackTypedMessage>, CallbackTypedMessage>);

TEST(RawWriterTest, WriteCopyReleasesOwnedMessageWhenSent) {
  allocator::test::AllocatorForTest<4096> allocator;
  allocator::test::AllocatorForTest<256> message_allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 78u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  constexpr std::byte kMessage[] = {std::byte(4), std::byte(5), std::byte(6)};
  Buf message = Buf::AllocateCopy(message_allocator, kMessage);
  ASSERT_NE(message, nullptr);
  ASSERT_GT(message_allocator.metrics().allocated_bytes.value(), 0u);

  // `task` keeps the `WriteFuture` alive after it completes.
  async2::FutureTask task(writer.WriteCopy(std::move(message)));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value() && task.value().ok());
  EXPECT_EQ(message_allocator.metrics().allocated_bytes.value(), 0u);

  auto decode = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode, nullptr);
  EXPECT_EQ(decode.call_id(), 78u);
  ASSERT_EQ(decode.payload().size(), sizeof(kMessage));
  EXPECT_EQ(std::memcmp(decode.payload().data(), kMessage, sizeof(kMessage)),
            0);

  task.Deregister();
}

TEST(RawWriterTest, WriteCopyEmptyBracesSendsEmptyMessage) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 79u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  async2::FutureTask task(writer.WriteCopy({}));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value() && task.value().ok());
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  auto decode = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode, nullptr);
  EXPECT_EQ(decode.call_id(), 79u);
  EXPECT_EQ(decode.payload().size(), 0u);

  task.Deregister();
}

TEST(RawWriterTest, CancelledReservationReleasesWithoutCommit) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 88u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  async2::FutureTask task(writer.ReserveWrite(10));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(task.value().ok());
  auto res = std::move(task.value().value());

  // Explicitly drop reservation without committing
  res.Drop();
  EXPECT_EQ(res.Commit(0), RpcStatus::WriteClosed());
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  task.Deregister();
}

TEST(RawWriterTest, OversizeReservationFailsWithoutClosingWriter) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  const size_t max_write =
      conn.max_write_message_size_bytes() - sizeof(internal::PacketHeader);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 89u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));
  EXPECT_EQ(writer.max_write_size_bytes(), max_write);

  // One byte past `max_write_size_bytes()` pushes the packet over the
  // transport's limit.
  async2::FutureTask oversize(writer.ReserveWrite(max_write + 1));
  dispatcher.Post(oversize);
  dispatcher.RunUntilStalled();
  EXPECT_EQ(oversize.value().status(), RpcStatus::MessageTooLarge());
  EXPECT_EQ(raw_conn->commit_count(), 0u);
  EXPECT_EQ(writer.max_write_size_bytes(), max_write);

  // A size that would overflow `sizeof(PacketHeader) + max_payload_size` must
  // also fail with kMessageTooLarge rather than wrapping around.
  async2::FutureTask overflow(
      writer.ReserveWrite(std::numeric_limits<size_t>::max()));
  dispatcher.Post(overflow);
  dispatcher.RunUntilStalled();
  EXPECT_EQ(overflow.value().status(), RpcStatus::MessageTooLarge());
  EXPECT_EQ(raw_conn->commit_count(), 0u);
  EXPECT_FALSE(writer.is_closed());

  // Reserving up to `max_write_size_bytes()` succeeds.
  async2::FutureTask fits(writer.ReserveWrite(max_write));
  dispatcher.Post(fits);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(fits.value().ok());
  EXPECT_EQ(fits.value()->size(), max_write);
  PW_TEST_EXPECT_OK(fits.value()->Commit(max_write));
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  oversize.Deregister();
  overflow.Deregister();
  fits.Deregister();
}

TEST(RawWriterTest, MaxWriteSizeBytes) {
  EXPECT_EQ(RawWriter().max_write_size_bytes(), 0u);
  EXPECT_EQ(Writer<TypedMessage>().max_write_size_bytes(), 0u);
  EXPECT_EQ(RawUnaryWriter().max_write_size_bytes(), 0u);
  EXPECT_EQ(UnaryWriter<TypedMessage>().max_write_size_bytes(), 0u);

  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;

  // Transports that cannot fit any message bytes beyond the packet header
  // report 0 even while the writer is open.
  for (size_t tiny_mtu :
       {sizeof(internal::PacketHeader), sizeof(internal::PacketHeader) - 1}) {
    auto [tiny_conn, raw_tiny] = test::MakeMockConnection(allocator, tiny_mtu);
    auto tiny_task = allocator.MakeShared<internal::ClientConnectionTask>(
        internal::EstablishedConnection{std::move(tiny_conn)}, allocator);
    auto tiny_call = internal::ClientCall::Create(*tiny_task, 90u);
    ASSERT_NE(tiny_call, nullptr);
    auto tiny_writer =
        internal::CallAccess::Create<RawWriter>(std::move(tiny_call));
    EXPECT_FALSE(tiny_writer.is_closed());
    EXPECT_EQ(tiny_writer.max_write_size_bytes(), 0u);
  }

  constexpr size_t kTransportMtu = 128;
  constexpr size_t kExpectedMaxWrite =
      kTransportMtu - sizeof(internal::PacketHeader);

  auto [conn, raw_conn] = test::MakeMockConnection(allocator, kTransportMtu);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 91u);
  ASSERT_NE(call, nullptr);

  auto writer =
      internal::CallAccess::Create<Writer<TypedMessage>>(std::move(call));
  EXPECT_EQ(writer.max_write_size_bytes(), kExpectedMaxWrite);

  Writer<TypedMessage> moved = std::move(writer);
  EXPECT_EQ(writer.max_write_size_bytes(),  // NOLINT(bugprone-use-after-move)
            0u);
  EXPECT_EQ(moved.max_write_size_bytes(), kExpectedMaxWrite);

  // A pending terminal write reports 0; dropping it without committing reopens.
  {
    WriteFuture<> pending_finish = moved.Finish();
    EXPECT_EQ(moved.max_write_size_bytes(), 0u);
  }
  EXPECT_EQ(moved.max_write_size_bytes(), kExpectedMaxWrite);

  raw_conn->Close();
  dispatcher.RunUntilStalled();
  EXPECT_EQ(moved.max_write_size_bytes(), 0u);
}

TEST(RawWriterTest, WriterErrorTransmitsErrorPacket) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 99u);
  ASSERT_NE(call, nullptr);
  // The server only learns of a call once its start packet is sent, which
  // this test bypasses.
  call->MarkStarted();

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  writer.Cancel();
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(writer.is_closed());
  EXPECT_EQ(writer.max_write_size_bytes(), 0u);
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  auto decode_res =
      internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode_res, nullptr);
  EXPECT_EQ(decode_res.type(),
            internal::PacketType::Make<flags::kErrorTerminal>());
  EXPECT_EQ(decode_res.call_id(), 99u);
  EXPECT_EQ(decode_res.error(), internal::ProtocolError::kCancelled);
}

TEST(RawWriterTest, CancelBeforeStartSendsNothing) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 99u);
  ASSERT_NE(call, nullptr);
  internal::Call& raw_call = *call;

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  // The start packet was never sent, so the server does not know the call.
  writer.Cancel();
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(writer.is_closed());
  EXPECT_EQ(raw_conn->commit_count(), 0u);
  EXPECT_TRUE(raw_call.is_completed());
  EXPECT_EQ(raw_call.completion_status(), RpcStatus::Cancelled());
}

// Destroying a `Writer` ends the outbound stream normally. This is the
// asymmetric counterpart to `UnaryWriter`, which cancels instead.
TEST(RawWriterTest, DestructorEndsStreamNormally) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 55u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  {
    auto writer = internal::CallAccess::Create<RawWriter>(call);
    EXPECT_FALSE(writer.is_closed());
  }

  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->commit_count(), 1u);

  auto decode_res =
      internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode_res, nullptr);
  EXPECT_EQ(decode_res.type(), internal::PacketType::Make<flags::kStreamEnd>());
  EXPECT_EQ(decode_res.call_id(), 55u);
}

// A unary call owes the client-facing side exactly one response, so an
// unfinished `UnaryWriter` cancels rather than ending the stream.
TEST(RawWriterTest, UnaryWriterDestructorCancels) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;
  internal::ServerTask server(allocator, dispatcher);

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  const size_t max_size = conn.max_write_message_size_bytes();
  auto connection_task = allocator.MakeShared<internal::ServerConnectionTask>(
      internal::EstablishedConnection{std::move(conn)}, allocator, server);
  auto call = test::StartServerCall(*connection_task, 56u);

  {
    auto responder = internal::CallAccess::Create<RawUnaryWriter>(call);
    EXPECT_FALSE(responder.is_closed());
    EXPECT_EQ(responder.max_write_size_bytes(),
              max_size - sizeof(internal::PacketHeader));
  }

  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->commit_count(), 1u);

  auto decode_res =
      internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decode_res, nullptr);
  EXPECT_EQ(
      decode_res.type(),
      (internal::PacketType::Make<flags::kServer, flags::kErrorTerminal>()));
  EXPECT_EQ(decode_res.call_id(), 56u);
  EXPECT_EQ(decode_res.error(),
            internal::ProtocolError::kDroppedWithoutResponse);
}

// Once the stream has been finished explicitly, the destructor must not send a
// second stream end.
TEST(RawWriterTest, DestructorAfterFinishDoesNotResend) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 57u);
  ASSERT_NE(call, nullptr);

  {
    auto writer = internal::CallAccess::Create<RawWriter>(call);
    async2::FutureTask task(writer.Finish());
    dispatcher.Post(task);
    dispatcher.RunUntilStalled();
    ASSERT_TRUE(task.has_value() && task.value().ok());
    EXPECT_FALSE(call->is_completed());
    EXPECT_TRUE(writer.is_closed());
    EXPECT_EQ(writer.max_write_size_bytes(), 0u);
    task.Deregister();
  }

  // Exactly one stream end: the explicit `Finish()`, not a second from the
  // destructor.
  EXPECT_EQ(raw_conn->commit_count(), 1u);
}

// A message reserved before the stream was finished must not be sent after the
// stream end, since the peer would see a message on a closed stream.
TEST(RawWriterTest, MessageCommittedAfterFinishIsRejected) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 58u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  async2::FutureTask message(writer.ReserveWrite(2));
  dispatcher.Post(message);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(message.value().ok());

  async2::FutureTask finish(writer.Finish());
  dispatcher.Post(finish);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(finish.has_value() && finish.value().ok());
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  EXPECT_EQ(message.value()->Commit(2), RpcStatus::WriteClosed());
  EXPECT_EQ(raw_conn->commit_count(), 1u);
  auto decoded = internal::InboundPacket::Decode(raw_conn->last_written_buf());
  ASSERT_NE(decoded, nullptr);
  EXPECT_EQ(decoded.type(), internal::PacketType::Make<flags::kStreamEnd>());

  message.Deregister();
  finish.Deregister();
}

// A message reserved before the call was cancelled reports the cancellation
// when committed, and is not sent.
TEST(RawWriterTest, MessageCommittedAfterCancelReportsCancellation) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 59u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  async2::FutureTask message(writer.ReserveWrite(2));
  dispatcher.Post(message);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(message.value().ok());

  writer.Cancel();
  EXPECT_EQ(message.value()->Commit(2), RpcStatus::Cancelled());
  dispatcher.RunUntilStalled();
  // The call was never started, so nothing at all reaches the peer.
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  message.Deregister();
}

TEST(RawReaderTest, ReadsPayloadBufFromCall) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 99u);
  ASSERT_NE(call, nullptr);
  auto reader = internal::CallAccess::Create<RawReader>(call);

  async2::FutureTask task(reader.Read());
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(task.has_value());

  Buf msg = Buf::Allocate(allocator, 4);
  std::memset(msg.data(), 0x55, 4);

  EXPECT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(ConstBuf(std::move(msg)));

  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value() && task.value().ok());
  EXPECT_EQ(task.value().value().size(), 4u);

  task.Deregister();
}

// Reads a single message, expecting the read to resolve within this call.
template <typename Fut>
void ReadOneMessage(async2::DispatcherForTest& dispatcher,
                    Allocator& allocator,
                    internal::Call& call,
                    Fut read_fut,
                    size_t expected_size) {
  async2::FutureTask task(std::move(read_fut));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  Buf msg = Buf::Allocate(allocator, expected_size);
  std::memset(msg.data(), 0x11, expected_size);
  ASSERT_TRUE(call.ReserveMessageSlot());
  call.OnMessage(ConstBuf(std::move(msg)));

  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value() && task.value().ok());
  EXPECT_EQ(task.value().value().size(), expected_size);
  task.Deregister();
}

TEST(RawReaderTest, SequentialReadsReuseTheCall) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 101u);
  ASSERT_NE(call, nullptr);
  auto reader = internal::CallAccess::Create<RawReader>(call);

  // Each read completes before the next one starts, so only one read is ever
  // outstanding on the call.
  ReadOneMessage(dispatcher, allocator, *call, reader.Read(), 4u);
  ReadOneMessage(dispatcher, allocator, *call, reader.Read(), 2u);

  // A completed future that is still alive must not block the next read.
  RawReadFuture read_fut = reader.Read();
  async2::FutureTask task(std::move(read_fut));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  Buf msg = Buf::Allocate(allocator, 3);
  std::memset(msg.data(), 0x22, 3);
  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(ConstBuf(std::move(msg)));
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value() && task.value().ok());

  // `task` still owns the completed future here.
  RawReadFuture next_fut = reader.Read();
  EXPECT_TRUE(next_fut.is_pendable());

  task.Deregister();
}

TEST(RawResponseFutureTest, ResolvesToResponse) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 102u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  auto response = internal::CallAccess::Create<RawResponseFuture>(
      IntrusivePtr<internal::Call>(call));
  EXPECT_TRUE(response.is_pendable());
  EXPECT_FALSE(call->is_completed());
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  ReadOneMessage(dispatcher, allocator, *call, std::move(response), 4u);
}

TEST(RawResponseFutureTest, DroppingPendingFutureCancelsCall) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 104u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  {
    async2::FutureTask task(internal::CallAccess::Create<RawResponseFuture>(
        IntrusivePtr<internal::Call>(call)));
    dispatcher.Post(task);
    dispatcher.RunUntilStalled();
    EXPECT_FALSE(task.has_value());
    task.Deregister();
  }
  // Nothing is left to observe the response, so the call is cancelled.
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(call->is_completed());
  EXPECT_EQ(call->completion_status(), RpcStatus::Cancelled());
  EXPECT_EQ(raw_conn->commit_count(), 1u);
}

TEST(RawResponseFutureTest, CancelResolvesPendingFutureToCancelled) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 103u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  auto future =
      internal::CallAccess::Create<RawResponseFuture>(std::move(call));
  async2::FutureTask task(future);
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(task.has_value());

  future.Cancel();
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(task.has_value());
  EXPECT_EQ(task.value().status(), RpcStatus::Cancelled());
  EXPECT_EQ(raw_conn->commit_count(), 1u);

  // Cancelling again, after the call has ended, does nothing.
  future.Cancel();
  dispatcher.RunUntilStalled();
  EXPECT_EQ(raw_conn->commit_count(), 1u);
}

TEST(RawResponseFutureTest, CancelWithoutCallIsNoOp) {
  RawResponseFuture response;
  EXPECT_FALSE(response.is_pendable());
  response.Cancel();
  EXPECT_FALSE(response.is_pendable());
}

TEST(RawWriterTest, PollingOnWrongDispatcherCrashes) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;
  async2::DispatcherForTest wrong_dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 105u);
  ASSERT_NE(call, nullptr);

  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));
  auto fut = writer.Finish();
  EXPECT_DEATH_IF_SUPPORTED(
      wrong_dispatcher.RunInTaskUntilStalled(fut).IgnorePoll(), "");
}

TEST(RawReaderTest, PollingOnWrongDispatcherCrashes) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;
  async2::DispatcherForTest wrong_dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 106u);
  ASSERT_NE(call, nullptr);

  auto reader = internal::CallAccess::Create<RawReader>(std::move(call));
  auto fut = reader.Read();
  EXPECT_DEATH_IF_SUPPORTED(
      wrong_dispatcher.RunInTaskUntilStalled(fut).IgnorePoll(), "");
}

TEST(RawResponseFutureTest, PollingOnWrongDispatcherCrashes) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;
  async2::DispatcherForTest wrong_dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 107u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  auto fut = internal::CallAccess::Create<RawResponseFuture>(std::move(call));
  EXPECT_DEATH_IF_SUPPORTED(
      wrong_dispatcher.RunInTaskUntilStalled(fut).IgnorePoll(), "");
}

// Verifies that when a held WriteReservation fails to commit because the
// underlying socket closed after Writer destruction, pending_writes_ rolls back
// cleanly without leaking the Call.
TEST(RawWriterTest, FailedSocketCommitAfterWriterDropRollsBackPendingWrite) {
  allocator::test::AllocatorForTest<8192> allocator;
  {
    async2::DispatcherForTest dispatcher;
    auto [conn, raw_conn] = test::MakeMockConnection(allocator);
    transport::ReliableSocket extra_handle = raw_conn->WrapSocket();
    auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
        allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
    auto call = internal::ClientCall::Create(*connection_task, 201u);
    ASSERT_NE(call, nullptr);
    call->MarkStarted();

    std::optional<RawWriter> writer =
        internal::CallAccess::Create<RawWriter>(call);
    async2::FutureTask res_task(writer->ReserveWrite(4));
    dispatcher.Post(res_task);
    dispatcher.RunUntilStalled();
    ASSERT_TRUE(res_task.has_value());
    PW_TEST_ASSERT_OK(res_task.value());

    writer.reset();
    EXPECT_TRUE(call->has_pending_writes());
    extra_handle.Close();
    EXPECT_EQ(res_task.value()->Commit(2), RpcStatus::Disconnected());
    EXPECT_FALSE(call->has_pending_writes());

    res_task.Deregister();
    connection_task->Deregister();
  }
  EXPECT_EQ(allocator.metrics().allocated_bytes.value(), 0u);
}

// Verifies that move-assigning over an active WriteReservation after ~Writer
// decrements pending_writes_ without prematurely flushing the deferred finish
// packet, and that committing the remaining reservation flushes it afterwards.
TEST(RawWriterTest, WriteReservationMoveAssignOverActiveDefersFinish) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 202u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);

  async2::FutureTask t1(writer->ReserveWrite(4));
  async2::FutureTask t2(writer->ReserveWrite(4));
  dispatcher.Post(t1);
  dispatcher.Post(t2);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(t1.has_value() && t2.has_value());
  PW_TEST_ASSERT_OK(t1.value());
  PW_TEST_ASSERT_OK(t2.value());

  WriteReservation active = std::move(*t1.value());
  writer.reset();
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);

  // Overwriting `active` drops the first reservation (pending_writes_: 2 -> 1),
  // which must not flush the deferred finish while the second is still held.
  active = std::move(*t2.value());
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);

  active[0] = std::byte{0x7E};
  PW_TEST_EXPECT_OK(active.Commit(1));
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 2u);

  auto msg_pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(msg_pkt, nullptr);
  EXPECT_EQ(msg_pkt.type(), internal::PacketType::Make<flags::kHasPayload>());
  static constexpr std::byte kExpected[] = {std::byte{0x7E}};
  test::ExpectBytes(msg_pkt.payload(), kExpected);

  auto end_pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(1)));
  ASSERT_NE(end_pkt, nullptr);
  EXPECT_EQ(end_pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());

  t1.Deregister();
  t2.Deregister();
  connection_task->Deregister();
}

// Verifies that const WriteReservation data() and operator[] accessors expose
// bytes written into the reserved payload buffer.
TEST(RawWriterTest, WriteReservationConstAccessors) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 207u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);

  async2::FutureTask res_task(writer->ReserveWrite(4));
  dispatcher.Post(res_task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(res_task.has_value());
  PW_TEST_ASSERT_OK(res_task.value());

  WriteReservation active = std::move(*res_task.value());
  active[0] = std::byte{0x7E};
  const WriteReservation& const_view = active;
  EXPECT_NE(const_view.data(), nullptr);
  EXPECT_EQ(const_view[0], std::byte{0x7E});
  PW_TEST_EXPECT_OK(active.Commit(1));

  res_task.Deregister();
  writer.reset();
  connection_task->Deregister();
}

// Verifies that 120 sequential reserve/drop/commit cycles do not leak or
// overflow the 6-bit pending_writes_ counter.
TEST(RawWriterTest, SequentialWriteDropAndCommitCyclesDoNotLeakPendingWrites) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 208u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);

  for (size_t i = 0; i < 120u; ++i) {
    async2::FutureTask loop_res(writer->ReserveWrite(4));
    dispatcher.Post(loop_res);
    dispatcher.RunUntilStalled();
    ASSERT_TRUE(loop_res.has_value());
    PW_TEST_ASSERT_OK(loop_res.value());
    if ((i % 2u) == 0u) {
      loop_res.value()->Drop();
    } else {
      (*loop_res.value())[0] = static_cast<std::byte>(i & 0xffu);
      PW_TEST_EXPECT_OK(loop_res.value()->Commit(1));
      raw_conn->clear_written();
    }
    loop_res.Deregister();
  }
  EXPECT_FALSE(call->has_pending_writes());
  writer.reset();
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 1u);
  connection_task->Deregister();
}

// Verifies that destroying a Writer while a non-terminal WriteFuture is parked
// on transport backpressure defers the automatic stream-end packet until the
// pending message commits, delivering the message followed by STREAM_END.
TEST(RawWriterTest, DestroyingWriterWithPendingWriteCommitsMessageBeforeEnd) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 108u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);
  raw_conn->SetBlockReserveWrite(true);

  static constexpr std::byte kPayload[] = {std::byte{0xAB}, std::byte{0xCD}};
  async2::FutureTask write_task(writer->WriteCopy(ConstBuf::Unowned(kPayload)));
  dispatcher.Post(write_task);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(write_task.has_value());

  // Drop the Writer while `write_task` is still awaiting socket buffer space.
  writer.reset();
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);
  EXPECT_FALSE(call->is_write_closed());

  raw_conn->SetBlockReserveWrite(false);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(write_task.has_value());
  PW_TEST_EXPECT_OK(write_task.value());
  ASSERT_EQ(raw_conn->written_packet_count(), 2u);

  auto msg_pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(msg_pkt, nullptr);
  EXPECT_EQ(msg_pkt.type(), internal::PacketType::Make<flags::kHasPayload>());
  test::ExpectBytes(msg_pkt.payload(), kPayload);

  auto end_pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(1)));
  ASSERT_NE(end_pkt, nullptr);
  EXPECT_EQ(end_pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());

  write_task.Deregister();
  connection_task->Deregister();
}

// Verifies that dropping an unpolled ReserveWriteFuture after ~Writer rolls
// back pending_writes_ and flushes the deferred STREAM_END packet.
TEST(RawWriterTest, DroppingUnpolledReserveFutureAfterWriterDropFlushesEnd) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 203u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);
  std::optional<ReserveWriteFuture> pending_fut = writer->ReserveWrite(4);
  writer.reset();
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);

  pending_fut.reset();
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 1u);
  auto pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(pkt, nullptr);
  EXPECT_EQ(pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());
  connection_task->Deregister();
}

// Verifies that move-assigning over an unpolled ReserveWriteFuture after
// ~Writer rolls back pending_writes_ and flushes the deferred STREAM_END
// packet.
TEST(RawWriterTest,
     MoveAssigningUnpolledReserveFutureAfterWriterDropFlushesEnd) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 204u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);
  ReserveWriteFuture fut_a = writer->ReserveWrite(4);
  writer.reset();
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);

  fut_a = ReserveWriteFuture();
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 1u);
  auto pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(pkt, nullptr);
  EXPECT_EQ(pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());
  connection_task->Deregister();
}

// Verifies that closing the socket while ReserveWriteFuture::Pend() is parked
// on backpressure after ~Writer rolls back pending_writes_ and closes writes.
TEST(RawWriterTest, SocketCloseDuringParkedReserveFutureAfterWriterDrop) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  transport::ReliableSocket extra_handle = raw_conn->WrapSocket();
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 205u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  raw_conn->SetBlockReserveWrite(true);
  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);
  async2::FutureTask res_task(writer->ReserveWrite(4));
  dispatcher.Post(res_task);
  dispatcher.RunUntilStalled();
  ASSERT_FALSE(res_task.has_value());

  writer.reset();
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());

  extra_handle.Close();
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(res_task.has_value());
  EXPECT_EQ(res_task.value().status(), RpcStatus::Disconnected());
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_TRUE(call->is_write_closed());
  res_task.Deregister();
  connection_task->Deregister();
}

// Verifies that dropping or move-assigning a polled ReserveWriteFuture parked
// on transport backpressure after ~Writer cancels the transport reservation
// before flushing and sending the deferred STREAM_END packet.
TEST(RawWriterTest, DropAndMoveAssignParkedReserveFutureAfterWriterDrop) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  // Drop a polled ReserveWriteFuture parked on backpressure.
  {
    auto [conn, raw_conn] = test::MakeMockConnection(allocator);
    auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
        allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
    auto call = internal::ClientCall::Create(*connection_task, 209u);
    ASSERT_NE(call, nullptr);
    call->MarkStarted();

    raw_conn->SetBlockReserveWrite(true);
    std::optional<RawWriter> writer =
        internal::CallAccess::Create<RawWriter>(call);
    std::optional<async2::FutureTask<ReserveWriteFuture>> res_task(
        std::in_place, writer->ReserveWrite(4));
    dispatcher.Post(*res_task);
    dispatcher.RunUntilStalled();
    ASSERT_FALSE(res_task->has_value());

    writer.reset();
    EXPECT_TRUE(call->has_pending_writes());
    EXPECT_FALSE(call->is_write_closed());
    EXPECT_EQ(raw_conn->written_packet_count(), 0u);

    res_task->Deregister();
    res_task.reset();
    EXPECT_FALSE(call->has_pending_writes());
    EXPECT_TRUE(call->is_write_closed());

    raw_conn->SetBlockReserveWrite(false);
    dispatcher.RunUntilStalled();
    ASSERT_EQ(raw_conn->written_packet_count(), 1u);
    auto pkt = internal::InboundPacket::Decode(
        ConstBuf::Unowned(raw_conn->written_packet(0)));
    ASSERT_NE(pkt, nullptr);
    EXPECT_EQ(pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());
    connection_task->Deregister();
  }

  // Move-assign over a polled ReserveWriteFuture parked on backpressure.
  {
    auto [conn, raw_conn] = test::MakeMockConnection(allocator);
    auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
        allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
    auto call = internal::ClientCall::Create(*connection_task, 210u);
    ASSERT_NE(call, nullptr);
    call->MarkStarted();

    raw_conn->SetBlockReserveWrite(true);
    std::optional<RawWriter> writer =
        internal::CallAccess::Create<RawWriter>(call);
    ReserveWriteFuture parked_fut = writer->ReserveWrite(4);
    async2::FuncTask poll_task(
        [&parked_fut](async2::Context& cx) -> async2::Poll<> {
          auto poll = parked_fut.Pend(cx);
          return poll.IsReady() ? async2::Ready() : async2::Pending();
        });
    dispatcher.Post(poll_task);
    dispatcher.RunUntilStalled();
    ASSERT_TRUE(poll_task.IsRegistered());

    writer.reset();
    EXPECT_TRUE(call->has_pending_writes());
    EXPECT_FALSE(call->is_write_closed());
    EXPECT_EQ(raw_conn->written_packet_count(), 0u);

    poll_task.Deregister();
    parked_fut = ReserveWriteFuture();
    EXPECT_FALSE(call->has_pending_writes());
    EXPECT_TRUE(call->is_write_closed());

    raw_conn->SetBlockReserveWrite(false);
    dispatcher.RunUntilStalled();
    ASSERT_EQ(raw_conn->written_packet_count(), 1u);
    auto pkt = internal::InboundPacket::Decode(
        ConstBuf::Unowned(raw_conn->written_packet(0)));
    ASSERT_NE(pkt, nullptr);
    EXPECT_EQ(pkt.type(), internal::PacketType::Make<flags::kStreamEnd>());
    connection_task->Deregister();
  }
}

// Verifies that when two non-terminal writes are in flight as ~Writer runs,
// resolving the first write decrements pending_writes_ from 2 to 1 without
// sending a finish packet, and resolving the second flushes the finish packet.
TEST(RawWriterTest, TwoPendingWritesAfterWriterDropFlushFinishOnlyOnSecond) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 206u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);
  async2::FutureTask res1(writer->ReserveWrite(4));
  async2::FutureTask res2(writer->ReserveWrite(4));
  dispatcher.Post(res1);
  dispatcher.Post(res2);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(res1.has_value() && res2.has_value());
  PW_TEST_ASSERT_OK(res1.value());
  PW_TEST_ASSERT_OK(res2.value());

  writer.reset();
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);

  (*res1.value())[0] = std::byte{0x01};
  PW_TEST_EXPECT_OK(res1.value()->Commit(1));
  EXPECT_TRUE(call->has_pending_writes());
  EXPECT_FALSE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 1u);
  auto pkt0 = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(pkt0, nullptr);
  EXPECT_EQ(pkt0.type(), internal::PacketType::Make<flags::kHasPayload>());

  (*res2.value())[0] = std::byte{0x02};
  PW_TEST_EXPECT_OK(res2.value()->Commit(1));
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 3u);

  auto pkt1 = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(1)));
  ASSERT_NE(pkt1, nullptr);
  EXPECT_EQ(pkt1.type(), internal::PacketType::Make<flags::kHasPayload>());

  auto pkt2 = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(2)));
  ASSERT_NE(pkt2, nullptr);
  EXPECT_EQ(pkt2.type(), internal::PacketType::Make<flags::kStreamEnd>());

  res1.Deregister();
  res2.Deregister();
  connection_task->Deregister();
}

// Verifies that destroying a server Writer while a WriteReservation is held
// defers sending OK_TERMINAL until the reservation is dropped or committed.
TEST(RawWriterTest, DestroyingServerWriterThenDroppingReservationFlushesEnd) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;
  internal::ServerTask server(allocator, dispatcher);

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ServerConnectionTask>(
      allocator,
      internal::EstablishedConnection{std::move(conn)},
      allocator,
      server);
  ASSERT_NE(connection_task, nullptr);

  auto call = test::StartServerCall(*connection_task, 109u);

  std::optional<RawWriter> writer =
      internal::CallAccess::Create<RawWriter>(call);

  async2::FutureTask res_task(writer->ReserveWrite(4));
  dispatcher.Post(res_task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(res_task.has_value());
  PW_TEST_ASSERT_OK(res_task.value());

  writer.reset();
  EXPECT_EQ(raw_conn->written_packet_count(), 0u);
  EXPECT_FALSE(call->is_write_closed());

  res_task.value()->Drop();
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(call->is_write_closed());
  ASSERT_EQ(raw_conn->written_packet_count(), 1u);
  auto fin_pkt = internal::InboundPacket::Decode(
      ConstBuf::Unowned(raw_conn->written_packet(0)));
  ASSERT_NE(fin_pkt, nullptr);
  const auto expected_type =
      internal::PacketType::Make<flags::kServer, flags::kOkTerminal>();
  EXPECT_EQ(fin_pkt.type(), expected_type);

  res_task.Deregister();
  connection_task->Deregister();
}

// Verifies that cancelling a call while ReserveWriteFuture is parked on
// backpressure aborts the reservation when re-polled while socket backpressure
// is still active.
TEST(RawWriterTest, CancellingCallDuringActiveBackpressureFailsReserveWrite) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 110u);
  ASSERT_NE(call, nullptr);
  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  raw_conn->SetBlockReserveWrite(true);
  ReserveWriteFuture parked_fut = writer.ReserveWrite(8);
  EXPECT_TRUE(dispatcher.RunInTaskUntilStalled(parked_fut).IsPending());

  writer.Cancel();
  auto parked_poll = dispatcher.RunInTaskUntilStalled(parked_fut);
  ASSERT_TRUE(parked_poll.IsReady());
  EXPECT_EQ(parked_poll->status(), RpcStatus::Cancelled());
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  connection_task->Deregister();
}

// Verifies that cancelling a call while ReserveWriteFuture is parked on
// backpressure aborts the reservation once transport buffer space unblocks.
TEST(RawWriterTest, CancellingCallBeforeBackpressureUnblocksFailsReserveWrite) {
  allocator::test::AllocatorForTest<4096> allocator;
  async2::DispatcherForTest dispatcher;

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);

  auto call = internal::ClientCall::Create(*connection_task, 111u);
  ASSERT_NE(call, nullptr);
  auto writer = internal::CallAccess::Create<RawWriter>(std::move(call));

  raw_conn->SetBlockReserveWrite(true);
  async2::FutureTask unblocked_task(writer.ReserveWrite(8));
  dispatcher.Post(unblocked_task);
  dispatcher.RunUntilStalled();
  ASSERT_FALSE(unblocked_task.has_value());

  writer.Cancel();
  raw_conn->SetBlockReserveWrite(false);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(unblocked_task.has_value());
  EXPECT_EQ(unblocked_task.value().status(), RpcStatus::Cancelled());
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  unblocked_task.Deregister();
  connection_task->Deregister();
}

class CloseCallOnReserveSocket final : public test::MockConnection {
 public:
  explicit CloseCallOnReserveSocket(pw::Allocator& allocator)
      : test::MockConnection(allocator) {}

  void set_call_to_close(internal::Call* call) { call_to_close_ = call; }

  std::optional<transport::WriteReservation> DoTryReserveWrite(
      size_t size) override PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    auto res = test::MockConnection::DoTryReserveWrite(size);
    if (res.has_value() && call_to_close_ != nullptr) {
      internal::Call* call = std::exchange(call_to_close_, nullptr);
      call->CloseWrite();
    }
    return res;
  }

 private:
  internal::Call* call_to_close_ = nullptr;
};

// Verifies that when the call's write side closes during the exact poll in
// which the transport grants a WriteReservation, ReserveWriteFuture cancels the
// transport reservation and abandons the pending write cleanly.
TEST(RawWriterTest, SimultaneousTransportReadyAndCallCloseCancelsReservation) {
  allocator::test::AllocatorForTest<8192> allocator;
  async2::DispatcherForTest dispatcher;

  auto* raw_conn = allocator.New<CloseCallOnReserveSocket>(allocator);
  transport::ReliableSocket conn = raw_conn->WrapSocket();
  auto connection_task = dispatcher.Post<internal::ClientConnectionTask>(
      allocator, internal::EstablishedConnection{std::move(conn)}, allocator);
  auto call = internal::ClientCall::Create(*connection_task, 220u);
  ASSERT_NE(call, nullptr);
  call->MarkStarted();

  RawWriter writer = internal::CallAccess::Create<RawWriter>(call);
  raw_conn->SetBlockReserveWrite(true);

  async2::FutureTask task(writer.ReserveWrite(8));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  ASSERT_FALSE(task.has_value());

  raw_conn->set_call_to_close(call.get());
  raw_conn->SetBlockReserveWrite(false);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(task.has_value());
  EXPECT_EQ(task.value().status(), RpcStatus::WriteClosed());
  EXPECT_FALSE(call->has_pending_writes());
  EXPECT_EQ(raw_conn->commit_count(), 0u);

  task.Deregister();
  connection_task->Deregister();
}

}  // namespace
}  // namespace pw::rpc2

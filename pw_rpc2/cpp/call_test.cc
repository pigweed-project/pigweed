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

#include "pw_rpc2/internal/call.h"

#include <cstddef>
#include <limits>
#include <optional>
#include <utility>

#include "pw_allocator/testing.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future_task.h"
#include "pw_rpc2/internal/call_handle.h"
#include "pw_rpc2/internal/client_connection_task.h"
#include "pw_rpc2/internal/server_connection_task.h"
#include "pw_rpc2/internal/server_task.h"
#include "pw_rpc2/internal/test_utils.h"
#include "pw_rpc2/reader.h"
#include "pw_transport/transport.h"
#include "pw_unit_test/framework.h"

namespace pw::rpc2::internal {
namespace {

static_assert(sizeof(Call) <= 9 * sizeof(void*));
static_assert(sizeof(ClientCall) == sizeof(Call));

ConstBuf MakePayload(Allocator& alloc, size_t size, std::byte val) {
  Buf payload = Buf::Allocate(alloc, size);
  std::memset(payload.data(), static_cast<int>(val), size);
  return ConstBuf(std::move(payload));
}

TEST(CallTest, IngressMessageQueueAndBackpressure) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 100u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  EXPECT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 5, std::byte(0xAA)));

  // The queue holds one message, so no second slot is available until the
  // reader drains it.
  EXPECT_TRUE(call->has_buffered_message());
  EXPECT_FALSE(call->ReserveMessageSlot());

  async2::FutureTask read(reader.Read());
  dispatcher.Post(read);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(read.has_value());
  PW_TEST_ASSERT_OK(read.value());
  EXPECT_EQ(read.value()->size(), 5u);

  // Now queue has space again
  EXPECT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 3, std::byte(0xCC)));

  connection_task->Deregister();
}

TEST(CallTest, IngressMessageDroppedWhenReadClosed) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 200u);
  ASSERT_NE(call, nullptr);

  call->CloseReadOnReaderDestroy();
  EXPECT_TRUE(call->is_read_closed());

  // A closed reader never blocks delivery: no slot is needed because the
  // payload is dropped.
  EXPECT_TRUE(call->ReserveMessageSlot());

  // Message should be consumed (dropped) without stalling
  call->OnMessage(MakePayload(allocator, 5, std::byte(0xDD)));
  connection_task->Deregister();
}

TEST(CallTest, DeferredResourceResetPostCompletion) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 300u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  // Buffer a message before completion
  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 4, std::byte(0x11)));

  // Wire completion occurs
  call->Complete(RpcStatus());
  EXPECT_TRUE(call->is_completed());

  // Buffered message can still be drained cleanly
  async2::FutureTask read1(reader.Read());
  dispatcher.Post(read1);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(read1.has_value());
  PW_TEST_ASSERT_OK(read1.value());
  EXPECT_EQ(read1.value()->size(), 4u);

  // Next read reports the end of the stream (kEndOfStream)
  async2::FutureTask read2(reader.Read());
  dispatcher.Post(read2);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(read2.has_value());
  EXPECT_EQ(read2.value().status(), RpcStatus::EndOfStream());

  // Write on a call that completed with kOk fails with kWriteClosed
  call->CloseWrite();
  EXPECT_TRUE(call->is_write_closed());
  EXPECT_EQ(call->ReserveWrite(0, 8).status(), RpcStatus::WriteClosed());
  connection_task->Deregister();
}

TEST(CallTest, ReserveWriteReturnsCompletionErrorWhenCompletedWithError) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 300u);
  ASSERT_NE(call, nullptr);

  call->CloseWrite();
  call->Complete(RpcStatus::ProtocolError());
  EXPECT_EQ(call->ReserveWrite(0, 8).status(), RpcStatus::ProtocolError());
  connection_task->Deregister();
}

TEST(CallTest, ReserveWriteReturnsWriteClosedWhenOnlyWriteClosed) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 301u);
  ASSERT_NE(call, nullptr);

  call->CloseWrite();
  EXPECT_TRUE(call->is_write_closed());
  EXPECT_FALSE(call->is_completed());
  EXPECT_EQ(call->ReserveWrite(0, 8).status(), RpcStatus::WriteClosed());
  connection_task->Deregister();
}

TEST(CallTest, ReserveWriteRejectsWritesLargerThanTransportLimit) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  const size_t max_size = conn.max_write_message_size_bytes();
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 302u);
  ASSERT_NE(call, nullptr);

  EXPECT_EQ(call->ReserveWrite(0, max_size + 1).status(),
            RpcStatus::MessageTooLarge());
  EXPECT_FALSE(call->is_write_closed());
  PW_TEST_EXPECT_OK(call->ReserveWrite(0, max_size).status());

  // Sizes whose sum would overflow are rejected rather than wrapping around.
  EXPECT_EQ(call->ReserveWrite(1, std::numeric_limits<size_t>::max()).status(),
            RpcStatus::MessageTooLarge());
  EXPECT_EQ(call->ReserveWrite(max_size + 1, 0).status(),
            RpcStatus::MessageTooLarge());
  connection_task->Deregister();
}

TEST(CallTest, CallCreatedOnClosedConnectionUsesConnectionCloseStatus) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  connection_task->CloseConnection(RpcStatus::ProtocolError());
  EXPECT_TRUE(connection_task->is_closed());

  auto call = ClientCall::Create(*connection_task, 302u);
  ASSERT_NE(call, nullptr);
  EXPECT_TRUE(call->is_completed());
  EXPECT_EQ(call->completion_status(), RpcStatus::ProtocolError());
  connection_task->Deregister();
}

TEST(CallTest, FinishFollowedByConnectionClosePreservesEndOfStream) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 303u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 3, std::byte(0x42)));
  call->Complete(RpcStatus());

  // Connection closes before the caller drains the final message and EOF.
  connection_task->CloseConnection(RpcStatus::Closed());

  async2::FutureTask first_read(reader.Read());
  dispatcher.Post(first_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(first_read.has_value());
  PW_TEST_ASSERT_OK(first_read.value());
  EXPECT_EQ(first_read.value()->size(), 3u);

  async2::FutureTask eof_read(reader.Read());
  dispatcher.Post(eof_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(eof_read.has_value());
  EXPECT_EQ(eof_read.value().status(), RpcStatus::EndOfStream());

  connection_task->Deregister();
}

// A server may half-close its stream before ending the RPC. The client's
// reader stays open until the terminal packet, which carries the status.
TEST(CallTest, PeerStreamEndKeepsClientReaderOpenUntilTerminal) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 303u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 3, std::byte(0x42)));
  call->OnPeerStreamEnd();
  EXPECT_TRUE(call->peer_ended_stream());
  EXPECT_FALSE(call->is_read_closed());
  EXPECT_FALSE(call->is_completed());

  async2::FutureTask first_read(reader.Read());
  dispatcher.Post(first_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(first_read.has_value());
  PW_TEST_ASSERT_OK(first_read.value());

  async2::FutureTask final_read(reader.Read());
  dispatcher.Post(final_read);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(final_read.has_value());

  call->Complete(RpcStatus::ProtocolError());
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(final_read.has_value());
  EXPECT_EQ(final_read.value().status(), RpcStatus::ProtocolError());

  connection_task->Deregister();
}

TEST(CallTest, PeerStreamEndThenConnectionCloseReportsCloseStatus) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 303u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  call->OnPeerStreamEnd();
  // The RPC never finished, so the reader reports why rather than EOF.
  connection_task->CloseConnection(RpcStatus::Closed());

  async2::FutureTask read(reader.Read());
  dispatcher.Post(read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read.value().status(), RpcStatus::Closed());

  connection_task->Deregister();
}

TEST(CallTest, ServerPeerStreamEndThenConnectionClosePreservesEndOfStream) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  ServerTask server(allocator, dispatcher);
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ServerConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator, server);
  ASSERT_NE(connection_task, nullptr);

  auto call = test::StartServerCall(*connection_task, 303u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  // Unlike a client call, a server call's incoming stream ends cleanly once the
  // client half-closes it, even if the call later fails before the server
  // drains the stream.
  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 3, std::byte(0x42)));
  call->OnPeerStreamEnd();
  connection_task->CloseConnection(RpcStatus::Closed());

  async2::FutureTask first_read(reader.Read());
  dispatcher.Post(first_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(first_read.has_value());
  PW_TEST_ASSERT_OK(first_read.value());
  EXPECT_EQ(first_read.value()->size(), 3u);

  async2::FutureTask eof_read(reader.Read());
  dispatcher.Post(eof_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(eof_read.has_value());
  EXPECT_EQ(eof_read.value().status(), RpcStatus::EndOfStream());

  connection_task->Deregister();
}

TEST(CallTest, ServerConnectionCloseWithoutPeerStreamEndReportsCloseStatus) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  ServerTask server(allocator, dispatcher);
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ServerConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator, server);
  ASSERT_NE(connection_task, nullptr);

  auto call = test::StartServerCall(*connection_task, 303u);
  ASSERT_NE(call, nullptr);
  RawReader reader = CallAccess::Create<RawReader>(call);

  connection_task->CloseConnection(RpcStatus::Closed());

  async2::FutureTask read(reader.Read());
  dispatcher.Post(read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(read.has_value());
  EXPECT_EQ(read.value().status(), RpcStatus::Closed());

  connection_task->Deregister();
}

// See also ConnectionTaskTest.ClosingReaderUnblocksStalledIngress, which checks
// that the connection task resumes delivery.
TEST(CallTest, DroppingReaderFreesMessageSlot) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 304u);
  ASSERT_NE(call, nullptr);

  std::optional<RawReader> reader = CallAccess::Create<RawReader>(call);

  // Fill the single message slot.
  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 4, std::byte(0xAA)));

  // A second reservation fails because the 1-slot buffer is full.
  EXPECT_FALSE(call->ReserveMessageSlot());

  // Dropping the Reader closes the read side and frees the buffered payload,
  // so delivery no longer blocks on this call.
  reader.reset();
  EXPECT_TRUE(call->is_read_closed());
  EXPECT_FALSE(call->has_buffered_message());
  EXPECT_TRUE(call->ReserveMessageSlot());

  connection_task->Deregister();
}

TEST(CallTest, ClientCallAutoDetachesOnBothSidesClosed) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ClientConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 305u);
  ASSERT_NE(call, nullptr);
  EXPECT_TRUE(call->is_attached());

  call->CloseWrite();
  EXPECT_TRUE(call->is_attached());

  // A server half-close leaves the call waiting for the terminal packet.
  call->OnPeerStreamEnd();
  EXPECT_TRUE(call->is_attached());

  call->CloseReadOnReaderDestroy();
  EXPECT_FALSE(call->is_attached());

  connection_task->Deregister();
}

TEST(CallTest, CallOutlivesItsConnection) {
  allocator::test::AllocatorForTest<16384> allocator;
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = allocator.MakeShared<ClientConnectionTask>(
      EstablishedConnection{std::move(conn)}, allocator);
  ASSERT_NE(connection_task, nullptr);

  auto call = ClientCall::Create(*connection_task, 306u);
  ASSERT_NE(call, nullptr);
  EXPECT_TRUE(call->is_attached());

  // Destroying the connection detaches the call.
  connection_task = nullptr;

  EXPECT_FALSE(call->is_attached());
  EXPECT_TRUE(call->is_completed());
  EXPECT_EQ(call->completion_status(), RpcStatus::Closed());
}

// Verifies that when a server call closes its outbound stream before the client
// sends STREAM_END, draining any buffered message is followed by
// RpcStatus::Closed rather than a false RpcStatus::EndOfStream.
TEST(CallTest, ServerCloseWriteWithoutPeerStreamEndReportsClosed) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  ServerTask server(allocator, dispatcher);
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ServerConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator, server);
  ASSERT_NE(connection_task, nullptr);

  auto call = test::StartServerCall(*connection_task, 307u);
  RawReader reader = CallAccess::Create<RawReader>(call);

  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 3, std::byte(0x5A)));

  call->CloseWrite();
  EXPECT_FALSE(call->peer_ended_stream());

  async2::FutureTask first_read(reader.Read());
  dispatcher.Post(first_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(first_read.has_value());
  PW_TEST_ASSERT_OK(first_read.value());
  EXPECT_EQ(first_read.value()->size(), 3u);

  async2::FutureTask cutoff_read(reader.Read());
  dispatcher.Post(cutoff_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(cutoff_read.has_value());
  EXPECT_EQ(cutoff_read.value().status(), RpcStatus::Closed());

  connection_task->Deregister();
}

// Verifies that once server CloseWrite() has closed ingress and dropped further
// client messages, a subsequent OnPeerStreamEnd() does not mark
// peer_ended_stream() true or cause Read() to report EndOfStream.
TEST(CallTest, ServerCloseWriteIgnoresLatePeerStreamEndAfterDroppedMessages) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  ServerTask server(allocator, dispatcher);
  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ServerConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator, server);
  ASSERT_NE(connection_task, nullptr);

  auto call = test::StartServerCall(*connection_task, 308u);
  RawReader reader = CallAccess::Create<RawReader>(call);

  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 4, std::byte(0x11)));

  call->CloseWrite();
  ASSERT_TRUE(call->is_read_closed());

  // Inbound message arriving after CloseIngress() is dropped; a trailing
  // STREAM_END must not retroactively mark the truncated stream as complete.
  ASSERT_TRUE(call->ReserveMessageSlot());
  call->OnMessage(MakePayload(allocator, 4, std::byte(0x22)));
  call->OnPeerStreamEnd();
  EXPECT_FALSE(call->peer_ended_stream());

  async2::FutureTask first_read(reader.Read());
  dispatcher.Post(first_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(first_read.has_value());
  PW_TEST_ASSERT_OK(first_read.value());
  EXPECT_EQ(first_read.value()->size(), 4u);

  async2::FutureTask second_read(reader.Read());
  dispatcher.Post(second_read);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(second_read.has_value());
  EXPECT_EQ(second_read.value().status(), RpcStatus::Closed());

  connection_task->Deregister();
}

class EmptyTestCallHandle final : public CallHandle {
 public:
  EmptyTestCallHandle() = default;
  Reservation TryReserve() { return ReserveOutbound(sizeof(PacketHeader), 0u); }
};

// Verifies server Cancel() no-op after CloseWrite(), detached Call
// max_write_size_bytes() and ConnectionClosedStatus(), and empty CallHandle
// ReserveOutbound().
TEST(CallTest, CancelWhenWriteClosedDetachedStatusAndEmptyHandle) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;
  ServerTask server(allocator, dispatcher);

  auto [conn, raw_conn] = test::MakeMockConnection(allocator);
  auto connection_task = dispatcher.Post<ServerConnectionTask>(
      allocator, EstablishedConnection{conn}, allocator, server);
  ASSERT_NE(connection_task, nullptr);

  auto server_call = test::StartServerCall(*connection_task, 501u);
  server_call->CloseWrite();
  ASSERT_TRUE(server_call->is_write_closed());
  const size_t before_cancel = raw_conn->written_packet_count();
  server_call->Cancel();
  EXPECT_EQ(raw_conn->written_packet_count(), before_cancel);

  auto server_call2 = test::StartServerCall(*connection_task, 502u);
  server_call2->Complete(RpcStatus::Unimplemented());
  connection_task->CloseConnection(RpcStatus::Disconnected());
  dispatcher.RunUntilStalled();
  EXPECT_EQ(server_call2->max_write_size_bytes(sizeof(PacketHeader)), 0u);
  EXPECT_EQ(server_call2->ConnectionClosedStatus(), RpcStatus::Unimplemented());
  connection_task->Deregister();

  EmptyTestCallHandle empty_handle;
  EXPECT_EQ(empty_handle.TryReserve().future.status(),
            RpcStatus::WriteClosed());
}

}  // namespace
}  // namespace pw::rpc2::internal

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
#include <limits>
#include <utility>

#include "pw_allocator/testing.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future_task.h"
#include "pw_buf/buf.h"
#include "pw_rpc2/internal/test_utils.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/service_client.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/write_reservation.h"
#include "pw_rpc2_test_pb/pw_rpc2_test.pwpb.rpc2.h"
#include "pw_rpc2_test_pb/pw_rpc2_test.raw.rpc2.h"
#include "pw_unit_test/framework.h"

namespace pw::rpc2 {
namespace {

using EchoRequest = test::pwpb::EchoRequest::Message;
using EchoResponse = test::pwpb::EchoResponse::Message;

// Generated clients route calls with the service and method IDs from the
// public method descriptors, and the raw and pwpb clients of a service agree
// on them.
TEST(GeneratedClientTest, ClientsRouteCallsByMethodDescriptorIds) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client pwpb_client(peer.client());
  test::pw_rpc2::raw::TestEcho::Client raw_client(peer.client());

  async2::FutureTask unary_call(pwpb_client.EchoUnary(EchoRequest{.val = 1}));
  dispatcher.Post(unary_call);
  auto call0 =
      peer.ExpectInvocation<test::pw_rpc2::pwpb::TestEcho::EchoUnary>();

  async2::FutureTask server_stream_call(
      pwpb_client.CountUpServerStream(EchoRequest{.val = 3}));
  dispatcher.Post(server_stream_call);
  auto call1 = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::CountUpServerStream>();

  async2::FutureTask raw_call(raw_client.AccumulateClientStream());
  dispatcher.Post(raw_call);
  // Claim the raw client's call with the pwpb method descriptor to verify that
  // the raw and pwpb clients route with the same service and method IDs.
  auto call2 = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::AccumulateClientStream>();

  // The clients draw call IDs from the one shared connection.
  EXPECT_NE(call0.call_id(), call1.call_id());
  EXPECT_NE(call1.call_id(), call2.call_id());
  EXPECT_NE(call0.call_id(), call2.call_id());
}

TEST(GeneratedPwpbClientTest, ServerStreamSendsRequestAndReadsMessages) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client client(peer.client());

  auto reader = test::RunToCompletion(
      dispatcher, client.CountUpServerStream(EchoRequest{.val = 10}));
  PW_TEST_ASSERT_OK(reader);

  auto call = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::CountUpServerStream>();
  auto request = call.request();
  PW_TEST_ASSERT_OK(request);
  EXPECT_EQ(request->val, 10u);

  call.Write(EchoResponse{.val = 11});
  auto first = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(first);
  EXPECT_EQ(first->val, 11u);

  call.Write(EchoResponse{.val = 12});
  auto second = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(second);
  EXPECT_EQ(second->val, 12u);

  call.Finish();
  auto end = test::RunToCompletion(dispatcher, reader->Read());
  EXPECT_EQ(end.status(), RpcStatus::EndOfStream());
}

// Messages the server sends before the client reads wait in order until the
// client reads them, and the end of the stream follows the last one.
TEST(GeneratedPwpbClientTest, ServerStreamQueuesMessagesUntilRead) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client client(peer.client());

  auto reader = test::RunToCompletion(
      dispatcher, client.CountUpServerStream(EchoRequest{.val = 10}));
  PW_TEST_ASSERT_OK(reader);

  auto call = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::CountUpServerStream>();
  call.Write(EchoResponse{.val = 11});
  call.Write(EchoResponse{.val = 12});
  call.Finish();

  auto first = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(first);
  EXPECT_EQ(first->val, 11u);

  auto second = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(second);
  EXPECT_EQ(second->val, 12u);

  auto end = test::RunToCompletion(dispatcher, reader->Read());
  EXPECT_EQ(end.status(), RpcStatus::EndOfStream());
}

TEST(GeneratedPwpbClientTest, ClientStreamWritesMessagesAndReceivesResponse) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client client(peer.client());

  auto stream =
      test::RunToCompletion(dispatcher, client.AccumulateClientStream());
  PW_TEST_ASSERT_OK(stream);

  auto call = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::AccumulateClientStream>();
  EXPECT_EQ(call.stream_message_count(), 0u);

  PW_TEST_ASSERT_OK(test::RunToCompletion(
      dispatcher, stream->writer().Write(EchoRequest{.val = 20})));
  PW_TEST_ASSERT_OK(test::RunToCompletion(
      dispatcher, stream->writer().Write(EchoRequest{.val = 22})));

  // The peer receives the streamed requests in order.
  ASSERT_EQ(call.stream_message_count(), 2u);
  auto first = call.stream_message(0);
  PW_TEST_ASSERT_OK(first);
  EXPECT_EQ(first->val, 20u);
  auto second = call.stream_message(1);
  PW_TEST_ASSERT_OK(second);
  EXPECT_EQ(second->val, 22u);
  EXPECT_EQ(call.stream_message(2).status(), RpcStatus::EndOfStream());

  EXPECT_FALSE(call.client_stream_finished());
  PW_TEST_ASSERT_OK(
      test::RunToCompletion(dispatcher, stream->writer().Finish()));
  EXPECT_TRUE(call.client_stream_finished());

  async2::FutureTask response(std::move(*stream).response());
  dispatcher.Post(response);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(response.has_value());

  call.Finish(EchoResponse{.val = 42});
  ASSERT_TRUE(response.has_value());
  PW_TEST_ASSERT_OK(response.value());
  EXPECT_EQ(response.value()->val, 42u);
}

TEST(GeneratedPwpbClientTest, BidiStreamExchangesMessages) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client client(peer.client());

  auto stream = test::RunToCompletion(dispatcher, client.EchoBidiStream());
  PW_TEST_ASSERT_OK(stream);

  auto call =
      peer.ExpectInvocation<test::pw_rpc2::pwpb::TestEcho::EchoBidiStream>();

  PW_TEST_ASSERT_OK(test::RunToCompletion(
      dispatcher, stream->writer().Write(EchoRequest{.val = 7})));
  ASSERT_EQ(call.stream_message_count(), 1u);
  auto request = call.stream_message(0);
  PW_TEST_ASSERT_OK(request);
  EXPECT_EQ(request->val, 7u);

  call.Write(EchoResponse{.val = 14});
  auto response = test::RunToCompletion(dispatcher, stream->reader().Read());
  PW_TEST_ASSERT_OK(response);
  EXPECT_EQ(response->val, 14u);

  PW_TEST_ASSERT_OK(
      test::RunToCompletion(dispatcher, stream->writer().Finish()));
  EXPECT_TRUE(call.client_stream_finished());

  call.Finish();
  auto end = test::RunToCompletion(dispatcher, stream->reader().Read());
  EXPECT_EQ(end.status(), RpcStatus::EndOfStream());
}

// Raw unary and server-streaming calls send a `ConstBuf` request, which may
// own its bytes or borrow them.
TEST(GeneratedRawClientTest, UnaryCallSendsOwnedRequest) {
  allocator::test::AllocatorForTest<16384> allocator;
  allocator::test::AllocatorForTest<256> request_allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  constexpr std::byte kRequest[] = {std::byte{0x12}, std::byte{0x34}};
  async2::FutureTask response(
      client.EchoUnary::Copy(Buf::AllocateCopy(request_allocator, kRequest)));
  dispatcher.Post(response);

  auto invocation =
      peer.ExpectInvocation<test::pw_rpc2::raw::TestEcho::EchoUnary>();
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);

  // The request is released once sent, before the response arrives.
  EXPECT_EQ(request_allocator.metrics().allocated_bytes.value(), 0u);

  constexpr std::byte kResponse[] = {std::byte{0x56}};
  invocation.Finish(ConstBuf::Unowned(kResponse));
  ASSERT_TRUE(response.has_value());
  PW_TEST_ASSERT_OK(response.value());
  test::ExpectBytes(*response.value(), kResponse);
}

TEST(GeneratedRawClientTest, ServerStreamSendsBorrowedRequest) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  constexpr std::byte kRequest[] = {std::byte{0x02}};
  auto reader = test::RunToCompletion(
      dispatcher,
      client.CountUpServerStream::Copy(ConstBuf::Unowned(kRequest)));
  PW_TEST_ASSERT_OK(reader);

  auto invocation = peer.ExpectInvocation<
      test::pw_rpc2::raw::TestEcho::CountUpServerStream>();
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);
}

TEST(GeneratedRawClientTest, ServerStreamReleasesOwnedRequestWhenSent) {
  allocator::test::AllocatorForTest<16384> allocator;
  allocator::test::AllocatorForTest<256> request_allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  constexpr std::byte kRequest[] = {std::byte{0x03}};
  // `reader` keeps the `RequestFuture` alive after it completes.
  async2::FutureTask reader(client.CountUpServerStream::Copy(
      Buf::AllocateCopy(request_allocator, kRequest)));
  ASSERT_GT(request_allocator.metrics().allocated_bytes.value(), 0u);
  dispatcher.Post(reader);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(reader.has_value());
  PW_TEST_ASSERT_OK(reader.value());

  EXPECT_EQ(request_allocator.metrics().allocated_bytes.value(), 0u);

  auto invocation = peer.ExpectInvocation<
      test::pw_rpc2::raw::TestEcho::CountUpServerStream>();
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);
}

// An owned request is released when the call fails before sending it, even
// while its future is still alive.
TEST(GeneratedRawClientTest, OwnedRequestReleasedWhenSendFails) {
  allocator::test::AllocatorForTest<256> request_allocator;
  async2::DispatcherForTest dispatcher;

  // A client with no connection fails every call with `kClosed`.
  const test::pw_rpc2::raw::TestEcho::Client client;

  constexpr std::byte kRequest[] = {std::byte{0x12}, std::byte{0x34}};
  async2::FutureTask unary(
      client.EchoUnary::Copy(Buf::AllocateCopy(request_allocator, kRequest)));
  async2::FutureTask server_stream(client.CountUpServerStream::Copy(
      Buf::AllocateCopy(request_allocator, kRequest)));
  ASSERT_GT(request_allocator.metrics().allocated_bytes.value(), 0u);

  dispatcher.Post(unary);
  dispatcher.Post(server_stream);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(unary.has_value());
  EXPECT_EQ(unary.value().status(), RpcStatus::Closed());
  ASSERT_TRUE(server_stream.has_value());
  EXPECT_EQ(server_stream.value().status(), RpcStatus::Closed());
  EXPECT_EQ(request_allocator.metrics().allocated_bytes.value(), 0u);
}

// Typed writers also copy encoded messages from a `ConstBuf`.
TEST(GeneratedPwpbClientTest, ClientStreamWriteCopySendsEncodedMessage) {
  allocator::test::AllocatorForTest<16384> allocator;
  allocator::test::AllocatorForTest<256> message_allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::pwpb::TestEcho::Client client(peer.client());

  auto stream =
      test::RunToCompletion(dispatcher, client.AccumulateClientStream());
  PW_TEST_ASSERT_OK(stream);
  auto call = peer.ExpectInvocation<
      test::pw_rpc2::pwpb::TestEcho::AccumulateClientStream>();

  // EchoRequest{.val = 21}: field 1, varint 21.
  constexpr std::byte kEncoded[] = {std::byte{0x08}, std::byte{0x15}};
  // `write` keeps the `WriteFuture` alive after it completes.
  async2::FutureTask write(stream->writer().WriteCopy(
      Buf::AllocateCopy(message_allocator, kEncoded)));
  dispatcher.Post(write);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(write.has_value());
  PW_TEST_ASSERT_OK(write.value());
  EXPECT_EQ(message_allocator.metrics().allocated_bytes.value(), 0u);

  ASSERT_EQ(call.stream_message_count(), 1u);
  auto message = call.stream_message(0);
  PW_TEST_ASSERT_OK(message);
  EXPECT_EQ(message->val, 21u);
}

// `client.Method()` reserves the request in place: await the
// reservation future, write the payload, and `Commit()` it to send the request
// and obtain the reader.
constexpr size_t kMaxRawPayloadSize = 16;

TEST(GeneratedRawClientTest, UnaryCallSendsReservedRequestAndReadsResponse) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  auto reservation =
      test::RunToCompletion(dispatcher, client.EchoUnary(kMaxRawPayloadSize));
  PW_TEST_ASSERT_OK(reservation);
  EXPECT_GE(reservation->size(), kMaxRawPayloadSize);

  constexpr std::byte kRequest[] = {std::byte{0x12}, std::byte{0x34}};
  RpcResult<RawResponseFuture> response_future =
      test::CommitCopy(*reservation, kRequest);
  PW_TEST_ASSERT_OK(response_future);

  async2::FutureTask response(std::move(*response_future));
  dispatcher.Post(response);

  auto invocation =
      peer.ExpectInvocation<test::pw_rpc2::raw::TestEcho::EchoUnary>();
  EXPECT_FALSE(response.has_value());
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);

  constexpr std::byte kResponse[] = {std::byte{0x56}, std::byte{0x78}};
  invocation.Finish(ConstBuf::Unowned(kResponse));
  ASSERT_TRUE(response.has_value());
  PW_TEST_ASSERT_OK(response.value());
  test::ExpectBytes(*response.value(), kResponse);
}

TEST(GeneratedRawClientTest, UnaryCallWithEmptyPayloads) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  auto reservation = test::RunToCompletion(dispatcher, client.EchoUnary(0));
  PW_TEST_ASSERT_OK(reservation);
  RpcResult<RawResponseFuture> response_future = reservation->Commit(0);
  PW_TEST_ASSERT_OK(response_future);

  async2::FutureTask response(std::move(*response_future));
  dispatcher.Post(response);

  auto invocation =
      peer.ExpectInvocation<test::pw_rpc2::raw::TestEcho::EchoUnary>();
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  EXPECT_EQ(request->size(), 0u);

  invocation.Finish(ConstBuf());
  ASSERT_TRUE(response.has_value());
  PW_TEST_ASSERT_OK(response.value());
  EXPECT_EQ(response.value()->size(), 0u);
}

TEST(GeneratedRawClientTest, ServerStreamSendsReservedRequestAndReadsMessages) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  auto reservation = test::RunToCompletion(
      dispatcher, client.CountUpServerStream(kMaxRawPayloadSize));
  PW_TEST_ASSERT_OK(reservation);

  constexpr std::byte kRequest[] = {std::byte{0x01}};
  RpcResult<RawReader> reader = test::CommitCopy(*reservation, kRequest);
  PW_TEST_ASSERT_OK(reader);

  auto invocation = peer.ExpectInvocation<
      test::pw_rpc2::raw::TestEcho::CountUpServerStream>();
  auto request = invocation.request();
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);

  constexpr std::byte kFirst[] = {std::byte{0xA1}};
  invocation.Write(ConstBuf::Unowned(kFirst));
  auto first = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(first);
  test::ExpectBytes(*first, kFirst);

  constexpr std::byte kSecond[] = {std::byte{0xB1}, std::byte{0xB2}};
  invocation.Write(ConstBuf::Unowned(kSecond));
  auto second = test::RunToCompletion(dispatcher, reader->Read());
  PW_TEST_ASSERT_OK(second);
  test::ExpectBytes(*second, kSecond);

  invocation.Finish();
  auto end = test::RunToCompletion(dispatcher, reader->Read());
  EXPECT_EQ(end.status(), RpcStatus::EndOfStream());
}

TEST(GeneratedRawClientTest, ClientStreamWritesMessagesAndReceivesResponse) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  auto stream =
      test::RunToCompletion(dispatcher, client.AccumulateClientStream());
  PW_TEST_ASSERT_OK(stream);

  auto invocation = peer.ExpectInvocation<
      test::pw_rpc2::raw::TestEcho::AccumulateClientStream>();

  static constexpr std::byte kFirst[] = {std::byte{0x01}, std::byte{0x02}};
  static constexpr std::byte kSecond[] = {std::byte{0x03}};
  PW_TEST_ASSERT_OK(test::RunToCompletion(
      dispatcher, stream->writer().WriteCopy(ConstBuf::Unowned(kFirst))));
  PW_TEST_ASSERT_OK(test::RunToCompletion(
      dispatcher, stream->writer().WriteCopy(ConstBuf::Unowned(kSecond))));

  ASSERT_EQ(invocation.stream_message_count(), 2u);
  auto first = invocation.stream_message(0);
  PW_TEST_ASSERT_OK(first);
  test::ExpectBytes(*first, kFirst);
  auto second = invocation.stream_message(1);
  PW_TEST_ASSERT_OK(second);
  test::ExpectBytes(*second, kSecond);

  EXPECT_FALSE(invocation.client_stream_finished());
  PW_TEST_ASSERT_OK(
      test::RunToCompletion(dispatcher, stream->writer().Finish()));
  EXPECT_TRUE(invocation.client_stream_finished());

  async2::FutureTask response(std::move(*stream).response());
  dispatcher.Post(response);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(response.has_value());

  constexpr std::byte kResponse[] = {std::byte{0x99}};
  invocation.Finish(ConstBuf::Unowned(kResponse));
  ASSERT_TRUE(response.has_value());
  PW_TEST_ASSERT_OK(response.value());
  test::ExpectBytes(*response.value(), kResponse);
}

TEST(GeneratedRawClientTest, BidiStreamExchangesMessages) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  test::pw_rpc2::raw::TestEcho::Client client(peer.client());

  auto stream = test::RunToCompletion(dispatcher, client.EchoBidiStream());
  PW_TEST_ASSERT_OK(stream);

  auto invocation =
      peer.ExpectInvocation<test::pw_rpc2::raw::TestEcho::EchoBidiStream>();

  // Write the request in place through a reservation.
  constexpr std::byte kRequest[] = {std::byte{0x07}, std::byte{0x08}};
  auto reservation = test::RunToCompletion(
      dispatcher, stream->writer().ReserveWrite(sizeof(kRequest)));
  PW_TEST_ASSERT_OK(reservation);
  PW_TEST_ASSERT_OK(test::CommitCopy(*reservation, kRequest));
  dispatcher.RunUntilStalled();

  ASSERT_EQ(invocation.stream_message_count(), 1u);
  auto request = invocation.stream_message(0);
  PW_TEST_ASSERT_OK(request);
  test::ExpectBytes(*request, kRequest);

  constexpr std::byte kResponse[] = {std::byte{0x14}};
  invocation.Write(ConstBuf::Unowned(kResponse));
  auto response = test::RunToCompletion(dispatcher, stream->reader().Read());
  PW_TEST_ASSERT_OK(response);
  test::ExpectBytes(*response, kResponse);

  PW_TEST_ASSERT_OK(
      test::RunToCompletion(dispatcher, stream->writer().Finish()));
  EXPECT_TRUE(invocation.client_stream_finished());

  invocation.Finish();
  auto end = test::RunToCompletion(dispatcher, stream->reader().Read());
  EXPECT_EQ(end.status(), RpcStatus::EndOfStream());
}

struct CustomSizedTestMessage {
  size_t reservation_size = 8u;
  Status serialize_status = OkStatus();
  bool* size_called = nullptr;
  bool* serialize_called = nullptr;

  struct Serializer {
    static constexpr bool kHasCallbacks = false;
    static size_t MaxEncodedSize(const CustomSizedTestMessage& msg) {
      if (msg.size_called != nullptr) {
        *msg.size_called = true;
      }
      return msg.reservation_size;
    }
    static size_t ReservationSize(const CustomSizedTestMessage& msg, size_t) {
      return MaxEncodedSize(msg);
    }
    static StatusWithSize Serialize(const CustomSizedTestMessage& msg,
                                    ByteSpan) {
      if (msg.serialize_called != nullptr) {
        *msg.serialize_called = true;
      }
      if (!msg.serialize_status.ok()) {
        return StatusWithSize(msg.serialize_status, 0);
      }
      return StatusWithSize(msg.reservation_size);
    }
    template <typename T>
    static Result<T> Deserialize(ConstByteSpan) {
      return Status::DataLoss();
    }
  };
};

class CustomSizedServiceClient final : public internal::GeneratedServiceClient {
 public:
  explicit CustomSizedServiceClient(const Client& client)
      : internal::GeneratedServiceClient(client, /*service_id=*/98u) {}

  ClientStreamFuture<CustomSizedTestMessage, EchoResponse> OpenClientStream()
      const {
    return CallClientStream<CustomSizedTestMessage, EchoResponse>(
        /*method_id=*/1u);
  }
};

// Verifies that the const-lvalue Writer::Write(const Message&) overload
// propagates sizing failures as DataError, tracks WriteFutureBase::is_complete,
// and reports RpcStatus::MessageTooLarge for valid oversized messages.
TEST(GeneratedPwpbClientTest,
     ConstLvalueWriteAndOversizedMessageReportExpectedStatuses) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  CustomSizedServiceClient failing_client(peer.client());

  auto stream =
      test::RunToCompletion(dispatcher, failing_client.OpenClientStream());
  PW_TEST_ASSERT_OK(stream);

  bool lvalue_sized = false;
  bool lvalue_serialized = false;
  const CustomSizedTestMessage const_msg{
      .reservation_size = internal::kInvalidReservationSize,
      .size_called = &lvalue_sized,
      .serialize_called = &lvalue_serialized,
  };
  WriteFuture<CustomSizedTestMessage> lvalue_fut =
      stream->writer().Write(const_msg);
  EXPECT_FALSE(lvalue_fut.is_complete());
  async2::FutureTask<WriteFuture<CustomSizedTestMessage>&> lvalue_task(
      lvalue_fut);
  dispatcher.Post(lvalue_task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(lvalue_task.has_value());
  EXPECT_TRUE(lvalue_fut.is_complete());
  EXPECT_TRUE(lvalue_sized);
  EXPECT_FALSE(lvalue_serialized);
  EXPECT_EQ(lvalue_task.value(), RpcStatus::DataError());

  CustomSizedServiceClient custom_client(peer.client());
  auto custom_stream =
      test::RunToCompletion(dispatcher, custom_client.OpenClientStream());
  PW_TEST_ASSERT_OK(custom_stream);

  const CustomSizedTestMessage huge_msg{
      .reservation_size = std::numeric_limits<size_t>::max() - 1u,
  };
  EXPECT_EQ(test::RunToCompletion(dispatcher,
                                  custom_stream->writer().Write(huge_msg)),
            RpcStatus::MessageTooLarge());

  const CustomSizedTestMessage exhaust_msg{
      .reservation_size = 4u,
      .serialize_status = Status::ResourceExhausted(),
  };
  WriteFuture<CustomSizedTestMessage> exhaust_fut =
      custom_stream->writer().Write(exhaust_msg);
  EXPECT_FALSE(exhaust_fut.is_complete());
  async2::FutureTask<WriteFuture<CustomSizedTestMessage>&> exhaust_task(
      exhaust_fut);
  dispatcher.Post(exhaust_task);
  dispatcher.RunUntilStalled();
  ASSERT_TRUE(exhaust_task.has_value());
  EXPECT_TRUE(exhaust_fut.is_complete());
  EXPECT_EQ(exhaust_task.value(), RpcStatus::MessageTooLarge());
}

struct FailingSizingMessage {
  bool* size_called = nullptr;
  bool* serialize_called = nullptr;

  struct Serializer {
    static constexpr bool kHasCallbacks = true;

    static size_t MaxEncodedSize(const FailingSizingMessage& msg) {
      if (msg.size_called != nullptr) {
        *msg.size_called = true;
      }
      return std::numeric_limits<size_t>::max();
    }

    static size_t ReservationSize(const FailingSizingMessage& msg, size_t) {
      return MaxEncodedSize(msg);
    }

    static StatusWithSize Serialize(const FailingSizingMessage& msg, ByteSpan) {
      if (msg.serialize_called != nullptr) {
        *msg.serialize_called = true;
      }
      return StatusWithSize::DataLoss();
    }

    template <typename T>
    static Result<T> Deserialize(ConstByteSpan) {
      return Status::DataLoss();
    }
  };
};

class FailingSizingTestClient final : public internal::GeneratedServiceClient {
 public:
  explicit FailingSizingTestClient(const Client& client)
      : internal::GeneratedServiceClient(client, /*service_id=*/99u) {}

  UnaryFuture<FailingSizingMessage, EchoResponse> StartUnaryCall(
      FailingSizingMessage&& request) const {
    return CallUnary<FailingSizingMessage, EchoResponse>(/*method_id=*/1u,
                                                         std::move(request));
  }

  ClientStreamFuture<FailingSizingMessage, EchoResponse> OpenClientStream()
      const {
    return CallClientStream<FailingSizingMessage, EchoResponse>(
        /*method_id=*/2u);
  }
};

// Verifies that client start calls and typed writers report
// RpcStatus::DataError instead of RpcStatus::MessageTooLarge when
// pre-reservation message sizing fails, and skip sizing callbacks when the
// writer is already closed.
TEST(GeneratedPwpbClientTest, SizingFailureReportsDataErrorInsteadOfTooLarge) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  FailingSizingTestClient client(peer.client());

  bool unary_sized = false;
  bool unary_serialized = false;
  auto unary_res =
      test::RunToCompletion(dispatcher,
                            client.StartUnaryCall(FailingSizingMessage{
                                .size_called = &unary_sized,
                                .serialize_called = &unary_serialized,
                            }));
  EXPECT_TRUE(unary_sized);
  EXPECT_FALSE(unary_serialized);
  EXPECT_EQ(unary_res.status(), RpcStatus::DataError());

  auto stream = test::RunToCompletion(dispatcher, client.OpenClientStream());
  PW_TEST_ASSERT_OK(stream);

  bool writer_sized = false;
  bool writer_serialized = false;
  RpcStatus write_status =
      test::RunToCompletion(dispatcher,
                            stream->writer().Write(FailingSizingMessage{
                                .size_called = &writer_sized,
                                .serialize_called = &writer_serialized,
                            }));
  EXPECT_TRUE(writer_sized);
  EXPECT_FALSE(writer_serialized);
  EXPECT_EQ(write_status, RpcStatus::DataError());

  // Once cancelled, Write() must report Cancelled without running sizing.
  stream->writer().Cancel();
  bool closed_sized = false;
  RpcStatus cancelled_status = test::RunToCompletion(
      dispatcher,
      stream->writer().Write(
          FailingSizingMessage{.size_called = &closed_sized}));
  EXPECT_FALSE(closed_sized);
  EXPECT_EQ(cancelled_status, RpcStatus::Cancelled());
}

class BackpressureUnaryTestClient final
    : public internal::GeneratedServiceClient {
 public:
  explicit BackpressureUnaryTestClient(const Client& client)
      : internal::GeneratedServiceClient(client, /*service_id=*/100u) {}

  UnaryFuture<CustomSizedTestMessage, EchoResponse> StartUnaryCall(
      CustomSizedTestMessage&& request) const {
    return CallUnary<CustomSizedTestMessage, EchoResponse>(/*method_id=*/1u,
                                                           std::move(request));
  }
};

// Verifies that cancelling a UnaryFuture while its request reservation is
// waiting on transport backpressure resolves to RpcStatus::Cancelled without
// invoking the request serializer once buffer space becomes available.
TEST(GeneratedPwpbClientTest,
     CancellingUnaryFutureDuringBackpressureSkipsSerialization) {
  allocator::test::AllocatorForTest<16384> allocator;
  async2::DispatcherForTest dispatcher;

  auto peer = test::MakeMockPeer(dispatcher, allocator);
  BackpressureUnaryTestClient client(peer.client());

  peer.connection().SetBlockReserveWrite(true);

  bool sized = false;
  bool serialized = false;
  auto unary_fut = client.StartUnaryCall(CustomSizedTestMessage{
      .serialize_status = Status::DataLoss(),
      .size_called = &sized,
      .serialize_called = &serialized,
  });
  EXPECT_TRUE(sized);

  async2::FutureTask<decltype(unary_fut)&> unary_task(unary_fut);
  dispatcher.Post(unary_task);
  dispatcher.RunUntilStalled();
  ASSERT_FALSE(unary_task.has_value());

  unary_fut.Cancel();
  peer.connection().SetBlockReserveWrite(false);
  dispatcher.RunUntilStalled();

  ASSERT_TRUE(unary_task.has_value());
  EXPECT_FALSE(serialized);
  EXPECT_EQ(unary_task.value().status(), RpcStatus::Cancelled());
  EXPECT_EQ(peer.unclaimed_packet_count(), 0u);
}

}  // namespace
}  // namespace pw::rpc2

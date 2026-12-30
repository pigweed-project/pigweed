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

// Tests for client timeouts: `client.Method(request, timeout)`,
// `client.Method::Copy(request, timeout)`, `client.Method(timeout)` for
// methods with a request stream, `pw::rpc2::WithTimeout()` for futures, and
// `TimeoutReader` and `TimeoutWriter` for the reads and writes of a stream.

#include "pw_rpc2/timeout.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <type_traits>
#include <utility>

#include "pw_async2/await.h"
#include "pw_async2/context.h"
#include "pw_async2/poll.h"
#include "pw_async2/simulated_time_provider.h"
#include "pw_async2/waker.h"
#include "pw_buf/buf.h"
#include "pw_chrono/system_clock.h"
#include "pw_rpc2/internal/test_utils.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/test_harness.h"
#include "pw_rpc2/writer.h"
#include "pw_rpc2_test_pb/pw_rpc2_test.pwpb.rpc2.h"
#include "pw_rpc2_test_pb/pw_rpc2_test.raw.rpc2.h"
#include "pw_unit_test/framework.h"

namespace {

namespace async2 = ::pw::async2;

using ::pw::chrono::SystemClock;
using ::pw::rpc2::Reader;
using ::pw::rpc2::ReadFuture;
using ::pw::rpc2::RpcResult;
using ::pw::rpc2::RpcStatus;
using ::pw::rpc2::TimeoutReader;
using ::pw::rpc2::TimeoutWriter;
using ::pw::rpc2::UnaryWriter;
using ::pw::rpc2::WriteFuture;
using ::pw::rpc2::Writer;
using ::pw::rpc2::test::TestFuture;
using ::pw::rpc2::test::TestHarness;

using EchoRequest = ::pw::rpc2::test::pwpb::EchoRequest::Message;
using EchoResponse = ::pw::rpc2::test::pwpb::EchoResponse::Message;
namespace TestEcho = ::pw::rpc2::test::pw_rpc2::pwpb::TestEcho;

using SimulatedTime = async2::SimulatedTimeProvider<SystemClock>;

constexpr SystemClock::duration kTimeout =
    SystemClock::for_at_least(std::chrono::seconds(5));

// Counts the calls a service is running. The server destroys a method's future
// when its call ends, so a future holds one of these to count itself.
class ActiveCall {
 public:
  constexpr ActiveCall() = default;
  explicit ActiveCall(int& count) : count_(&count) { ++*count_; }

  ActiveCall(ActiveCall&& other) noexcept
      : count_(std::exchange(other.count_, nullptr)) {}
  ActiveCall& operator=(ActiveCall&& other) noexcept {
    if (this != &other) {
      Release();
      count_ = std::exchange(other.count_, nullptr);
    }
    return *this;
  }

  ~ActiveCall() { Release(); }

 private:
  void Release() {
    if (count_ != nullptr) {
      --*count_;
      count_ = nullptr;
    }
  }

  int* count_ = nullptr;
};

// `EchoUnary` doubles the request's value, or never responds if the service
// was constructed with `respond = false`, like a device that forgets to reply.
class EchoService : public TestEcho::Service<EchoService> {
 public:
  explicit EchoService(bool respond) : respond_(respond) {}

  // The number of `EchoUnary` calls the server is still running.
  int active_calls() const { return active_calls_; }

  class EchoUnaryFuture : public TestFuture {
   public:
    EchoUnaryFuture() = default;
    EchoUnaryFuture(EchoService& service,
                    EchoRequest request,
                    UnaryWriter<EchoResponse> writer)
        : TestFuture(true),
          respond_(service.respond_),
          value_(request.val),
          writer_(std::move(writer)),
          active_call_(service.active_calls_) {}

    async2::Poll<> Pend(async2::Context& cx) {
      if (!respond_) {
        // Hold the call open forever.
        PW_ASYNC_STORE_WAKER(cx, waker_, "never responding");
        return async2::Pending();
      }
      if (!finish_.is_pendable()) {
        finish_ = writer_.Finish(EchoResponse{.val = value_ * 2});
      }
      PW_AWAIT(RpcStatus status, finish_, cx);
      PW_TEST_EXPECT_OK(status);
      return Complete();
    }

   private:
    bool respond_ = false;
    uint32_t value_ = 0;
    UnaryWriter<EchoResponse> writer_;
    WriteFuture<EchoResponse> finish_;
    async2::Waker waker_;
    ActiveCall active_call_;
  };

  // Counts the call as started and completes immediately.
  class StartedFuture : public TestFuture {
   public:
    StartedFuture() = default;
    StartedFuture(EchoService& service, EchoRequest, Writer<EchoResponse>)
        : TestFuture(true) {
      service.streams_started_ += 1;
    }
    StartedFuture(EchoService& service,
                  Reader<EchoRequest>,
                  Writer<EchoResponse>)
        : TestFuture(true) {
      service.streams_started_ += 1;
    }

    async2::Poll<> Pend(async2::Context&) { return Complete(); }
  };

  using CountUpServerStreamFuture = StartedFuture;
  using EchoBidiStreamFuture = StartedFuture;

  // The number of `CountUpServerStream` and `EchoBidiStream` calls that
  // reached the service.
  int streams_started() const { return streams_started_; }

  // `AccumulateClientStream` does not read its requests until
  // `ReadRequests()` is called. The server stops reading from the transport
  // while a request waits to be read, so the client can no longer send.
  class AccumulateClientStreamFuture : public TestFuture {
   public:
    AccumulateClientStreamFuture() = default;
    AccumulateClientStreamFuture(EchoService& service,
                                 Reader<EchoRequest> reader,
                                 UnaryWriter<EchoResponse> writer)
        : TestFuture(true),
          service_(&service),
          reader_(std::move(reader)),
          writer_(std::move(writer)) {}

    async2::Poll<> Pend(async2::Context& cx) {
      if (!service_->read_requests_) {
        PW_ASYNC_STORE_WAKER(
            cx, service_->read_requests_waker_, "not reading requests");
        return async2::Pending();
      }
      service_->read_requests_waker_.Clear();
      while (true) {
        if (!read_.is_pendable()) {
          read_ = reader_.Read();
        }
        PW_AWAIT(RpcResult<EchoRequest> request, read_, cx);
        if (!request.ok()) {
          return Complete();
        }
      }
    }

   private:
    EchoService* service_ = nullptr;
    Reader<EchoRequest> reader_;
    UnaryWriter<EchoResponse> writer_;
    ReadFuture<EchoRequest> read_;
  };

  void ReadRequests() {
    read_requests_ = true;
    read_requests_waker_.Wake();
  }

 private:
  bool respond_;
  int active_calls_ = 0;
  int streams_started_ = 0;
  bool read_requests_ = false;
  async2::Waker read_requests_waker_;
};

TEST(RpcTimeout, ResponseBeforeTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;

  auto future =
      harness.pwpb_client().EchoUnary(EchoRequest{.val = 21}, kTimeout, time);
  static_assert(
      std::is_same_v<decltype(future)::value_type, RpcResult<EchoResponse>>,
      "The timeout overload keeps the RPC's return type");

  RpcResult<EchoResponse> result = harness.RunToCompletion(future);
  ASSERT_TRUE(result.ok()) << result.status().str();
  EXPECT_EQ(result->val, 42u);
}

TEST(RpcTimeout, NoResponseTimesOut) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  auto future =
      harness.pwpb_client().EchoUnary(EchoRequest{.val = 21}, kTimeout, time);

  // The server never responds, so the call is still pending...
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());

  // ...and stays pending through the full timeout. `TimeProvider::WaitFor()`
  // waits at least `timeout`, so the deadline is one tick after it.
  time.AdvanceTime(kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  EXPECT_EQ(harness.service().active_calls(), 1);

  time.AdvanceTime(SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  // The timeout cancelled the call, so the server stopped running it.
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(RpcTimeout, WithTimeoutWrapsAnyRpcFuture) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  auto future = pw::rpc2::WithTimeout(
      harness.pwpb_client().EchoUnary(EchoRequest{.val = 1}), time, kTimeout);

  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();
}

TEST(RpcTimeout, WithTimeoutSystemClockOverload) {
  TestHarness<EchoService> harness(/*respond=*/true);

  auto future = pw::rpc2::WithTimeout(
      harness.pwpb_client().EchoUnary(EchoRequest{.val = 21}), kTimeout);
  static_assert(
      std::is_same_v<decltype(future)::value_type, RpcResult<EchoResponse>>,
      "The 2-argument WithTimeout overload keeps the RPC's return type");

  RpcResult<EchoResponse> result = harness.RunToCompletion(future);
  ASSERT_TRUE(result.ok()) << result.status().str();
  EXPECT_EQ(result->val, 42u);
}

// Holds streaming calls open without reading or responding, so tests can
// exercise `WithTimeout()` on `ResponseFuture`, `ReadFuture`, and
// `WriteFuture`.
class SilentStreamService : public TestEcho::Service<SilentStreamService> {
 public:
  int active_calls() const { return active_calls_; }

  class EchoUnaryFuture : public TestFuture {
   public:
    EchoUnaryFuture() = default;
    EchoUnaryFuture(SilentStreamService&,
                    EchoRequest,
                    UnaryWriter<EchoResponse>)
        : TestFuture(true) {}
    async2::Poll<> Pend(async2::Context&) { return Complete(); }
  };

  class SilentStreamFuture : public TestFuture {
   public:
    SilentStreamFuture() = default;
    SilentStreamFuture(SilentStreamService& service,
                       EchoRequest,
                       Writer<EchoResponse> writer)
        : TestFuture(true),
          writer_(std::move(writer)),
          active_call_(service.active_calls_) {}
    SilentStreamFuture(SilentStreamService& service,
                       Reader<EchoRequest> reader,
                       UnaryWriter<EchoResponse> unary_writer)
        : TestFuture(true),
          reader_(std::move(reader)),
          unary_writer_(std::move(unary_writer)),
          active_call_(service.active_calls_) {}
    SilentStreamFuture(SilentStreamService& service,
                       Reader<EchoRequest> reader,
                       Writer<EchoResponse> writer)
        : TestFuture(true),
          reader_(std::move(reader)),
          writer_(std::move(writer)),
          active_call_(service.active_calls_) {}

    async2::Poll<> Pend(async2::Context& cx) {
      PW_ASYNC_STORE_WAKER(cx, waker_, "holding stream open");
      return async2::Pending();
    }

   private:
    Reader<EchoRequest> reader_;
    Writer<EchoResponse> writer_;
    UnaryWriter<EchoResponse> unary_writer_;
    async2::Waker waker_;
    ActiveCall active_call_;
  };

  using CountUpServerStreamFuture = SilentStreamFuture;
  using AccumulateClientStreamFuture = SilentStreamFuture;
  using EchoBidiStreamFuture = SilentStreamFuture;

 private:
  int active_calls_ = 0;
};

TEST(RpcTimeout, WithTimeoutResponseFutureCancelsCall) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto reservation,
      harness.RunToCompletion(harness.raw_client().EchoUnary(0)));
  PW_TEST_ASSERT_OK_AND_ASSIGN(auto response, reservation.Commit(0));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  auto future = pw::rpc2::WithTimeout(std::move(response), time, kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<pw::ConstBuf>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(RpcTimeout, WithTimeoutReadFutureLeavesCallOpen) {
  TestHarness<SilentStreamService> harness;
  SimulatedTime time;

  auto reader = harness.RunToCompletion(
      harness.pwpb_client().CountUpServerStream(EchoRequest{.val = 1}));
  ASSERT_TRUE(reader.ok()) << reader.status().str();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  auto read_future = pw::rpc2::WithTimeout(reader->Read(), time, kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read_future).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(read_future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  // Timing out a ReadFuture gives up only that read; the call stays open.
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);
}

TEST(RpcTimeout, WithTimeoutWriteFutureLeavesCallOpen) {
  TestHarness<SilentStreamService> harness;
  SimulatedTime time;

  auto call =
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream());
  ASSERT_TRUE(call.ok()) << call.status().str();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  // Fill the transport until a write pends (the service never reads).
  bool timed_out = false;
  for (int i = 0; i < 16 && !timed_out; ++i) {
    auto write_future = pw::rpc2::WithTimeout(
        call->writer().Write(EchoRequest{.val = 1}), time, kTimeout);
    static_assert(std::is_same_v<decltype(write_future)::value_type, RpcStatus>,
                  "WithTimeout preserves RpcStatus value_type for WriteFuture");
    if (harness.RunInTaskUntilStalled(write_future).IsPending()) {
      time.AdvanceTime(kTimeout + SystemClock::duration(1));
      async2::Poll<RpcStatus> poll =
          harness.RunInTaskUntilStalled(write_future);
      ASSERT_TRUE(poll.IsReady());
      EXPECT_TRUE(poll->IsDeadlineExceeded()) << poll->str();
      timed_out = true;
    }
  }
  ASSERT_TRUE(timed_out);

  // Timing out a WriteFuture gives up only that write; the call stays open.
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);
}

TEST(RpcTimeout, CopiedRequestResponseBeforeTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;

  // An lvalue request selects the overload that copies the request.
  const EchoRequest request{.val = 4};
  auto future = harness.pwpb_client().EchoUnary(request, kTimeout, time);

  RpcResult<EchoResponse> result = harness.RunToCompletion(future);
  ASSERT_TRUE(result.ok()) << result.status().str();
  EXPECT_EQ(result->val, 8u);
}

// Wire encoding of `EchoRequest{.val = 21}`.
constexpr std::array<std::byte, 2> kRawRequest{std::byte{0x08}, std::byte{21}};

TEST(RpcTimeout, RawCopyResponseBeforeTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;

  auto future = harness.raw_client().EchoUnary::Copy(
      pw::ConstBuf::Unowned(kRawRequest), kTimeout, time);
  static_assert(
      std::is_same_v<decltype(future)::value_type, RpcResult<pw::ConstBuf>>,
      "The timeout overload keeps the RPC's return type");

  RpcResult<pw::ConstBuf> result = harness.RunToCompletion(future);
  ASSERT_TRUE(result.ok()) << result.status().str();
  // Wire encoding of `EchoResponse{.val = 42}`.
  ASSERT_EQ(result->size(), 2u);
  EXPECT_EQ((*result)[0], std::byte{0x08});
  EXPECT_EQ((*result)[1], std::byte{42});
}

TEST(RpcTimeout, RawCopyNoResponseTimesOut) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  auto future = harness.raw_client().EchoUnary::Copy(
      pw::ConstBuf::Unowned(kRawRequest), kTimeout, time);

  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  EXPECT_EQ(harness.service().active_calls(), 1);
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<pw::ConstBuf>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  // The timeout cancelled the call, so the server stopped running it.
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(RpcTimeout, NegativeTimeoutExpiresImmediately) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  // At epoch 0, `now() + duration(-1) + 1 == time_point{}`.
  auto future = harness.pwpb_client().EchoUnary(
      EchoRequest{.val = 1}, SystemClock::duration(-1), time);
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();
}

TEST(RpcTimeout, MaxDurationDoesNotOverflow) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;
  time.AdvanceTime(SystemClock::duration(100));

  auto future = harness.pwpb_client().EchoUnary(
      EchoRequest{.val = 21}, SystemClock::duration::max(), time);
  RpcResult<EchoResponse> result = harness.RunToCompletion(future);
  ASSERT_TRUE(result.ok()) << result.status().str();
  EXPECT_EQ(result->val, 42u);
}

// Starting a streaming call with a timeout resolves to the same type as
// starting it without one.
template <typename WithTimeout, typename WithoutTimeout>
constexpr bool kSameValueType =
    std::is_same_v<typename WithTimeout::value_type,
                   typename WithoutTimeout::value_type>;

TEST(RpcTimeout, PwpbStreamsStartBeforeTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;
  auto client = harness.pwpb_client();

  auto server_stream =
      client.CountUpServerStream(EchoRequest{.val = 1}, kTimeout, time);
  static_assert(
      kSameValueType<decltype(server_stream),
                     decltype(client.CountUpServerStream(EchoRequest{}))>);
  EXPECT_TRUE(harness.RunToCompletion(server_stream).ok());

  // An lvalue request selects the overload that copies the request.
  const EchoRequest request{.val = 1};
  auto copied_server_stream =
      client.CountUpServerStream(request, kTimeout, time);
  EXPECT_TRUE(harness.RunToCompletion(copied_server_stream).ok());

  auto client_stream = client.AccumulateClientStream(kTimeout, time);
  static_assert(kSameValueType<decltype(client_stream),
                               decltype(client.AccumulateClientStream())>);
  EXPECT_TRUE(harness.RunToCompletion(client_stream).ok());

  auto bidi_stream = client.EchoBidiStream(kTimeout, time);
  static_assert(
      kSameValueType<decltype(bidi_stream), decltype(client.EchoBidiStream())>);
  EXPECT_TRUE(harness.RunToCompletion(bidi_stream).ok());

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().streams_started(), 3);
}

TEST(RpcTimeout, RawStreamsStartBeforeTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;
  auto client = harness.raw_client();

  auto server_stream = client.CountUpServerStream::Copy(
      pw::ConstBuf::Unowned(kRawRequest), kTimeout, time);
  static_assert(kSameValueType<decltype(server_stream),
                               decltype(client.CountUpServerStream::Copy(
                                   pw::ConstBuf()))>);
  EXPECT_TRUE(harness.RunToCompletion(server_stream).ok());

  auto client_stream = client.AccumulateClientStream(kTimeout, time);
  static_assert(kSameValueType<decltype(client_stream),
                               decltype(client.AccumulateClientStream())>);
  EXPECT_TRUE(harness.RunToCompletion(client_stream).ok());

  auto bidi_stream = client.EchoBidiStream(kTimeout, time);
  static_assert(
      kSameValueType<decltype(bidi_stream), decltype(client.EchoBidiStream())>);
  EXPECT_TRUE(harness.RunToCompletion(bidi_stream).ok());

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().streams_started(), 2);
}

// The status a future resolved to: a write resolves to an `RpcStatus`, and a
// read to an `RpcResult`.
RpcStatus StatusOf(const RpcStatus& status) { return status; }

template <typename T>
RpcStatus StatusOf(const RpcResult<T>& result) {
  return result.status();
}

// Checks that `future` is still pending before `timeout` has passed and
// resolves to `kDeadlineExceeded` after.
template <typename Harness, typename Future>
void ExpectTimesOut(Harness& harness,
                    SimulatedTime& time,
                    Future future,
                    SystemClock::duration timeout = kTimeout) {
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(timeout + SystemClock::duration(1));
  auto poll = harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  const RpcStatus status = StatusOf(*poll);
  EXPECT_TRUE(status.IsDeadlineExceeded()) << status.str();
}

TEST(RpcTimeout, StreamStartTimesOutWhenRequestCannotBeSent) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;
  auto client = harness.pwpb_client();

  // The service does not read this call's requests, so writing them fills the
  // transport until the client cannot send anything more.
  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto blocking_call,
      harness.RunToCompletion(client.AccumulateClientStream()));
  decltype(blocking_call.writer().Write(EchoRequest{})) write;
  bool blocked = false;
  for (int i = 0; i < 16 && !blocked; ++i) {
    write = blocking_call.writer().Write(EchoRequest{.val = 1});
    blocked = harness.RunInTaskUntilStalled(write).IsPending();
  }
  ASSERT_TRUE(blocked);

  // No call can be started now, so each attempt times out.
  ExpectTimesOut(harness, time, client.EchoBidiStream(kTimeout, time));
  ExpectTimesOut(
      harness,
      time,
      client.CountUpServerStream(EchoRequest{.val = 1}, kTimeout, time));
  ExpectTimesOut(harness,
                 time,
                 harness.raw_client().CountUpServerStream::Copy(
                     pw::ConstBuf::Unowned(kRawRequest), kTimeout, time));

  // The calls that timed out were never started: once the client can send
  // again, the service does not see them.
  harness.service().ReadRequests();
  EXPECT_TRUE(harness.RunToCompletion(write).ok());
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().streams_started(), 0);

  // A call started now does reach the service.
  EXPECT_TRUE(harness.RunToCompletion(client.EchoBidiStream()).ok());
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().streams_started(), 1);
}

// A service whose streams do nothing until the test tells them to, like a
// device that goes silent in the middle of a stream.
class StreamService : public TestEcho::Service<StreamService> {
 public:
  // Completes immediately. This service is not used for unary calls.
  class EchoUnaryFuture : public TestFuture {
   public:
    EchoUnaryFuture() = default;
    EchoUnaryFuture(StreamService&, EchoRequest, UnaryWriter<EchoResponse>)
        : TestFuture(true) {}

    async2::Poll<> Pend(async2::Context&) { return Complete(); }
  };

  // Sends one response each time the test calls `SendResponse()`, counting up
  // from the request's value.
  class CountUpServerStreamFuture : public TestFuture {
   public:
    CountUpServerStreamFuture() = default;
    CountUpServerStreamFuture(StreamService& service,
                              EchoRequest request,
                              Writer<EchoResponse> writer)
        : TestFuture(true),
          service_(&service),
          next_value_(request.val),
          writer_(std::move(writer)),
          active_call_(service.active_calls_) {}

    async2::Poll<> Pend(async2::Context& cx) {
      while (true) {
        if (!write_.is_pendable()) {
          if (service_->responses_to_send_ == 0) {
            PW_ASYNC_STORE_WAKER(
                cx, service_->send_response_waker_, "silent until told");
            return async2::Pending();
          }
          service_->send_response_waker_.Clear();
          service_->responses_to_send_ -= 1;
          write_ = writer_.Write(EchoResponse{.val = next_value_});
          next_value_ += 1;
        }
        PW_AWAIT(RpcStatus status, write_, cx);
        if (!status.ok()) {
          return Complete();
        }
      }
    }

   private:
    StreamService* service_ = nullptr;
    uint32_t next_value_ = 0;
    Writer<EchoResponse> writer_;
    WriteFuture<EchoResponse> write_;
    ActiveCall active_call_;
  };

  // Does not read its requests until `ReadRequests()` is called, so the
  // client can no longer send once the transport is full. Then responds with
  // the sum of the requests.
  class AccumulateClientStreamFuture : public TestFuture {
   public:
    AccumulateClientStreamFuture() = default;
    AccumulateClientStreamFuture(StreamService& service,
                                 Reader<EchoRequest> reader,
                                 UnaryWriter<EchoResponse> writer)
        : TestFuture(true),
          service_(&service),
          reader_(std::move(reader)),
          writer_(std::move(writer)),
          active_call_(service.active_calls_) {}

    async2::Poll<> Pend(async2::Context& cx) {
      if (!service_->read_requests_) {
        PW_ASYNC_STORE_WAKER(
            cx, service_->read_requests_waker_, "not reading requests");
        return async2::Pending();
      }
      service_->read_requests_waker_.Clear();
      while (!finish_.is_pendable()) {
        if (!read_.is_pendable()) {
          read_ = reader_.Read();
        }
        PW_AWAIT(RpcResult<EchoRequest> request, read_, cx);
        if (request.ok()) {
          sum_ += request->val;
        } else {
          finish_ = writer_.Finish(EchoResponse{.val = sum_});
        }
      }
      PW_AWAIT(RpcStatus status, finish_, cx);
      static_cast<void>(status);
      return Complete();
    }

   private:
    StreamService* service_ = nullptr;
    uint32_t sum_ = 0;
    Reader<EchoRequest> reader_;
    UnaryWriter<EchoResponse> writer_;
    ReadFuture<EchoRequest> read_;
    WriteFuture<EchoResponse> finish_;
    ActiveCall active_call_;
  };

  // Sends each request back, then finishes when the client does.
  class EchoBidiStreamFuture : public TestFuture {
   public:
    EchoBidiStreamFuture() = default;
    EchoBidiStreamFuture(StreamService&,
                         Reader<EchoRequest> reader,
                         Writer<EchoResponse> writer)
        : TestFuture(true),
          reader_(std::move(reader)),
          writer_(std::move(writer)) {}

    async2::Poll<> Pend(async2::Context& cx) {
      while (!finish_.is_pendable()) {
        if (write_.is_pendable()) {
          PW_AWAIT(RpcStatus status, write_, cx);
          if (!status.ok()) {
            return Complete();
          }
        }
        if (!read_.is_pendable()) {
          read_ = reader_.Read();
        }
        PW_AWAIT(RpcResult<EchoRequest> request, read_, cx);
        if (request.ok()) {
          write_ = writer_.Write(EchoResponse{.val = request->val});
        } else {
          finish_ = writer_.Finish();
        }
      }
      PW_AWAIT(RpcStatus status, finish_, cx);
      static_cast<void>(status);
      return Complete();
    }

   private:
    Reader<EchoRequest> reader_;
    Writer<EchoResponse> writer_;
    ReadFuture<EchoRequest> read_;
    WriteFuture<EchoResponse> write_;
    WriteFuture<> finish_;
  };

  // The number of `CountUpServerStream` and `AccumulateClientStream` calls the
  // server is still running.
  int active_calls() const { return active_calls_; }

  // Lets `CountUpServerStream` send one more response.
  void SendResponse() {
    responses_to_send_ += 1;
    send_response_waker_.Wake();
  }

  // Lets `AccumulateClientStream` read its requests.
  void ReadRequests() {
    read_requests_ = true;
    read_requests_waker_.Wake();
  }

 private:
  int active_calls_ = 0;
  int responses_to_send_ = 0;
  async2::Waker send_response_waker_;
  bool read_requests_ = false;
  async2::Waker read_requests_waker_;
};

// `WithTimeout()` wraps a reader or writer in a `TimeoutReader` or
// `TimeoutWriter`, and still wraps a future in a future.
static_assert(std::is_same_v<
              decltype(pw::rpc2::WithTimeout(Reader<EchoResponse>(), kTimeout)),
              TimeoutReader<EchoResponse>>);
static_assert(std::is_same_v<
              decltype(pw::rpc2::WithTimeout(Writer<EchoRequest>(), kTimeout)),
              TimeoutWriter<EchoRequest>>);
static_assert(
    std::is_same_v<decltype(pw::rpc2::WithTimeout(ReadFuture<EchoResponse>(),
                                                  kTimeout)),
                   pw::rpc2::TimeoutFuture<ReadFuture<EchoResponse>>>);
static_assert(
    std::is_same_v<TimeoutReader<EchoResponse>::ReadFuture,
                   pw::rpc2::OptionalTimeoutFuture<ReadFuture<EchoResponse>>>);
static_assert(
    std::is_same_v<TimeoutReader<EchoResponse>::ReadFuture::value_type,
                   RpcResult<EchoResponse>>,
    "A read with a timeout resolves to the same type as one without");
static_assert(
    std::is_same_v<TimeoutWriter<EchoRequest>::WriteFuture::value_type,
                   RpcStatus>,
    "A write with a timeout resolves to the same type as one without");

TEST(StreamTimeout, ReadBeforeTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      Reader<EchoResponse> plain_reader,
      harness.RunToCompletion(
          harness.pwpb_client().CountUpServerStream(EchoRequest{.val = 7})));
  TimeoutReader<EchoResponse> reader =
      pw::rpc2::WithTimeout(std::move(plain_reader), time, kTimeout);
  EXPECT_EQ(reader.timeout(), kTimeout);

  // The read is still pending when the full timeout has passed: the deadline
  // is one tick after it.
  auto read = reader.Read();
  time.AdvanceTime(kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());

  harness.service().SendResponse();
  RpcResult<EchoResponse> response = harness.RunToCompletion(read);
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 7u);
}

TEST(StreamTimeout, ReadTimesOutThenReadsAgain) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      Reader<EchoResponse> plain_reader,
      harness.RunToCompletion(
          harness.pwpb_client().CountUpServerStream(EchoRequest{.val = 7})));
  TimeoutReader<EchoResponse> reader =
      pw::rpc2::WithTimeout(std::move(plain_reader), time, kTimeout);

  // The server sends nothing, so the read times out.
  auto timed_out_read = reader.Read();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(timed_out_read).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(timed_out_read);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  // The timeout did not cancel the call: the server is still running it.
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  // The timed-out future is still in scope, but it no longer claims the read,
  // so the next read can start. It gets the response the server sends later.
  auto read = reader.Read();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  harness.service().SendResponse();
  RpcResult<EchoResponse> response = harness.RunToCompletion(read);
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 7u);

  // A second read can time out and be retried too.
  ExpectTimesOut(harness, time, reader.Read());
  harness.service().SendResponse();
  response = harness.RunToCompletion(reader.Read());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 8u);

  // `Cancel()` is how to give up on the call.
  reader.Cancel();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(StreamTimeout, RawReadTimesOutThenReadsAgain) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  // The request's value is 21, so the stream counts up from 21.
  PW_TEST_ASSERT_OK_AND_ASSIGN(
      Reader<pw::ConstBuf> plain_reader,
      harness.RunToCompletion(harness.raw_client().CountUpServerStream::Copy(
          pw::ConstBuf::Unowned(kRawRequest))));
  TimeoutReader<pw::ConstBuf> reader =
      pw::rpc2::WithTimeout(std::move(plain_reader), time, kTimeout);

  ExpectTimesOut(harness, time, reader.Read());
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  // A response that arrives between reads is not lost: the next read gets it.
  harness.service().SendResponse();
  harness.RunUntilStalled();
  RpcResult<pw::ConstBuf> response = harness.RunToCompletion(reader.Read());
  ASSERT_TRUE(response.ok()) << response.status().str();
  // Wire encoding of `EchoResponse{.val = 21}`.
  ASSERT_EQ(response->size(), 2u);
  EXPECT_EQ((*response)[0], std::byte{0x08});
  EXPECT_EQ((*response)[1], std::byte{21});

  // Destroying the reader cancels the call, as destroying a `Reader` does.
  reader = {};
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

// Writes requests with value 1 until the transport is full, without a
// timeout. Returns the number of requests written.
uint32_t WriteUntilBlocked(TestHarness<StreamService>& harness,
                           Writer<EchoRequest>& writer) {
  uint32_t written = 0;
  bool blocked = false;
  for (int i = 0; i < 16 && !blocked; ++i) {
    auto write = writer.Write(EchoRequest{.val = 1});
    blocked = harness.RunInTaskUntilStalled(write).IsPending();
    if (!blocked) {
      written += 1;
    }
  }
  EXPECT_TRUE(blocked);
  return written;
}

TEST(StreamTimeout, WritesBeforeTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;
  harness.service().ReadRequests();

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  TimeoutWriter<EchoRequest> writer =
      pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);
  EXPECT_EQ(writer.max_write_size_bytes(),
            writer.writer().max_write_size_bytes());
  EXPECT_GT(writer.max_write_size_bytes(), 0u);

  // A moved request, a copied request, and bytes that are already encoded.
  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 1})).ok());
  const EchoRequest request{.val = 2};
  EXPECT_TRUE(harness.RunToCompletion(writer.Write(request)).ok());
  EXPECT_TRUE(
      harness
          .RunToCompletion(writer.WriteCopy(pw::ConstBuf::Unowned(kRawRequest)))
          .ok());

  // A request written in place.
  PW_TEST_ASSERT_OK_AND_ASSIGN(
      pw::rpc2::WriteReservation reservation,
      harness.RunToCompletion(writer.ReserveWrite(kRawRequest.size())));
  std::copy(kRawRequest.begin(), kRawRequest.end(), reservation.begin());
  EXPECT_TRUE(reservation.Commit(kRawRequest.size()).ok());

  EXPECT_FALSE(writer.is_closed());
  EXPECT_TRUE(harness.RunToCompletion(writer.Finish()).ok());
  EXPECT_TRUE(writer.is_closed());

  RpcResult<EchoResponse> response =
      harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 1u + 2u + 21u + 21u);
}

TEST(StreamTimeout, WriteTimesOutThenWritesAgain) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  TimeoutWriter<EchoRequest> writer =
      pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  // The service does not read its requests, so the transport fills up.
  uint32_t requests_sent = WriteUntilBlocked(harness, writer.writer());

  // Nothing can be sent now, so every kind of write times out.
  ExpectTimesOut(harness, time, writer.Write(EchoRequest{.val = 100}));
  ExpectTimesOut(
      harness, time, writer.WriteCopy(pw::ConstBuf::Unowned(kRawRequest)));
  ExpectTimesOut(harness, time, writer.ReserveWrite(kRawRequest.size()));
  EXPECT_FALSE(writer.is_closed());

  // Once the server reads again, the same writer can write.
  harness.service().ReadRequests();
  harness.RunUntilStalled();
  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 1})).ok());
  requests_sent += 1;
  EXPECT_TRUE(harness.RunToCompletion(writer.Finish()).ok());

  // The server got only the requests whose writes succeeded: the writes that
  // timed out sent nothing.
  RpcResult<EchoResponse> response =
      harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, requests_sent);
}

TEST(StreamTimeout, FinishTimesOutThenFinishesAgain) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  TimeoutWriter<EchoRequest> writer =
      pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);
  uint32_t requests_sent = WriteUntilBlocked(harness, writer.writer());

  // The writer is closed while `Finish()` is pending...
  auto finish = writer.Finish();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(finish).IsPending());
  EXPECT_TRUE(writer.is_closed());

  // ...and open again once `Finish()` has timed out.
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcStatus> poll = harness.RunInTaskUntilStalled(finish);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->IsDeadlineExceeded()) << poll->str();
  EXPECT_FALSE(writer.is_closed());

  // The stream was not finished, so the writer can still write, and
  // `Finish()` can be tried again.
  harness.service().ReadRequests();
  harness.RunUntilStalled();
  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 1})).ok());
  requests_sent += 1;
  EXPECT_TRUE(harness.RunToCompletion(writer.Finish()).ok());
  EXPECT_TRUE(writer.is_closed());

  RpcResult<EchoResponse> response =
      harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, requests_sent);
}

TEST(StreamTimeout, BidiStreamReaderAndWriter) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 5})).ok());
  RpcResult<EchoResponse> response = harness.RunToCompletion(reader.Read());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 5u);

  // The server has nothing to echo, so this read times out.
  ExpectTimesOut(harness, time, reader.Read());

  // The call is still usable in both directions.
  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 6})).ok());
  response = harness.RunToCompletion(reader.Read());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 6u);
}

TEST(StreamTimeout, SetTimeoutAppliesToLaterReads) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);

  reader.set_timeout(2 * kTimeout);
  EXPECT_EQ(reader.timeout(), 2 * kTimeout);
  auto read = reader.Read();
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  time.AdvanceTime(kTimeout);
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(read);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();
}

TEST(StreamTimeout, PerCallReadTimeoutOverridesDefault) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  ExpectTimesOut(harness, time, reader.Read(kShortTimeout), kShortTimeout);
  EXPECT_EQ(reader.timeout(), kTimeout);
  ExpectTimesOut(harness, time, reader.Read(), kTimeout);
}

TEST(StreamTimeout, PerCallWriteTimeoutOverridesDefault) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);
  WriteUntilBlocked(harness, writer.writer());

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  const EchoRequest req{.val = 7};
  ExpectTimesOut(
      harness, time, writer.Write(req, kShortTimeout), kShortTimeout);
  ExpectTimesOut(harness,
                 time,
                 writer.Write(EchoRequest{.val = 8}, kShortTimeout),
                 kShortTimeout);
  ExpectTimesOut(
      harness,
      time,
      writer.WriteCopy(pw::ConstBuf::Unowned(kRawRequest), kShortTimeout),
      kShortTimeout);
  ExpectTimesOut(harness,
                 time,
                 writer.ReserveWrite(kRawRequest.size(), kShortTimeout),
                 kShortTimeout);
  ExpectTimesOut(harness, time, writer.Finish(kShortTimeout), kShortTimeout);
  EXPECT_EQ(writer.timeout(), kTimeout);

  harness.service().ReadRequests();
}

struct OtherClock {
  using rep = int64_t;
  using period = std::milli;
  using duration = std::chrono::duration<rep, period>;
  using time_point = std::chrono::time_point<OtherClock>;
};

template <typename T, typename = void>
struct CanCallWithTimeoutOtherClock : std::false_type {};

template <typename T>
struct CanCallWithTimeoutOtherClock<
    T,
    std::void_t<decltype(pw::rpc2::WithTimeout(
        std::declval<T>(),
        std::declval<async2::TimeProvider<OtherClock>&>(),
        OtherClock::duration{}))>> : std::true_type {};

static_assert(!CanCallWithTimeoutOtherClock<pw::rpc2::RawReader&&>::value);
static_assert(!CanCallWithTimeoutOtherClock<pw::rpc2::RawWriter&&>::value);

TEST(StreamTimeout, TakeReturnsPlainReaderAndWriter) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  Reader<EchoResponse> plain_reader = std::move(reader).Take();
  Writer<EchoRequest> plain_writer = std::move(writer).Take();

  // The plain reader and writer work as before, without a timeout.
  EXPECT_TRUE(harness.RunToCompletion(plain_writer.Finish()).ok());
  auto read = plain_reader.Read();
  time.AdvanceTime(2 * kTimeout);
  RpcResult<EchoResponse> response = harness.RunToCompletion(read);
  EXPECT_TRUE(response.status().IsEndOfStream()) << response.status().str();
}

// `time` has a timer running only while a future that started a timeout is
// alive, so this tells whether the futures in scope started one.
bool TimeoutIsRunning(SimulatedTime& time) {
  return time.NextExpiration().has_value();
}

// An empty `TimeoutReader` reads like an empty `Reader`: the future is empty
// too, and must not be polled. No timeout is started for it.
template <typename Message>
void ExpectReadsLikeEmptyReader(TimeoutReader<Message>& reader,
                                SimulatedTime& time) {
  ReadFuture<Message> plain_read = reader.reader().Read();
  EXPECT_FALSE(plain_read.is_pendable());
  EXPECT_FALSE(plain_read.is_complete());

  auto read = reader.Read();
  EXPECT_FALSE(read.is_pendable());
  EXPECT_FALSE(read.is_complete());
  EXPECT_FALSE(TimeoutIsRunning(time));
}

TEST(StreamTimeout, EmptyReaderReturnsEmptyFuture) {
  SimulatedTime time;

  TimeoutReader<EchoResponse> reader =
      pw::rpc2::WithTimeout(Reader<EchoResponse>(), time, kTimeout);
  ExpectReadsLikeEmptyReader(reader, time);

  TimeoutReader<pw::ConstBuf> raw_reader =
      pw::rpc2::WithTimeout(Reader<pw::ConstBuf>(), time, kTimeout);
  ExpectReadsLikeEmptyReader(raw_reader, time);

  // A default-constructed `TimeoutReader` uses the system clock.
  TimeoutReader<EchoResponse> default_constructed;
  EXPECT_FALSE(default_constructed.Read().is_pendable());
}

TEST(StreamTimeout, ReaderIsEmptyAfterTake) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);

  // While the reader has a call, a read starts a timeout, which ends with the
  // read.
  {
    auto read = reader.Read();
    EXPECT_TRUE(read.is_pendable());
    EXPECT_TRUE(TimeoutIsRunning(time));
  }
  EXPECT_FALSE(TimeoutIsRunning(time));

  Reader<EchoResponse> plain_reader = std::move(reader).Take();
  ExpectReadsLikeEmptyReader(reader, time);  // NOLINT(bugprone-use-after-move)
}

// Checks that `write`, started through a closed or empty `TimeoutWriter`,
// resolves to `expected` the first time it is polled, as `plain_write` does:
// the same write, started through the `Writer` it wraps. No timeout is started
// for `write`.
template <typename TimeoutWrite, typename PlainWrite>
void ExpectFailsLikePlainWrite(TestHarness<StreamService>& harness,
                               SimulatedTime& time,
                               TimeoutWrite write,
                               PlainWrite plain_write,
                               RpcStatus expected) {
  EXPECT_FALSE(TimeoutIsRunning(time));
  EXPECT_TRUE(plain_write.is_pendable());
  EXPECT_TRUE(write.is_pendable());

  auto plain_poll = harness.RunInTaskUntilStalled(plain_write);
  ASSERT_TRUE(plain_poll.IsReady());
  EXPECT_EQ(StatusOf(*plain_poll), expected) << StatusOf(*plain_poll).str();

  auto poll = harness.RunInTaskUntilStalled(write);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(StatusOf(*poll), expected) << StatusOf(*poll).str();
  EXPECT_TRUE(write.is_complete());
  EXPECT_FALSE(write.is_pendable());
}

// Checks every kind of write through `writer`, which is closed or empty.
void ExpectWritesFailLikePlainWriter(TestHarness<StreamService>& harness,
                                     SimulatedTime& time,
                                     TimeoutWriter<EchoRequest>& writer,
                                     RpcStatus expected) {
  EXPECT_TRUE(writer.is_closed());
  Writer<EchoRequest>& plain_writer = writer.writer();
  const EchoRequest request{.val = 1};

  ExpectFailsLikePlainWrite(harness,
                            time,
                            writer.Write(request),
                            plain_writer.Write(request),
                            expected);
  ExpectFailsLikePlainWrite(harness,
                            time,
                            writer.Write(EchoRequest{.val = 1}),
                            plain_writer.Write(EchoRequest{.val = 1}),
                            expected);
  ExpectFailsLikePlainWrite(
      harness,
      time,
      writer.WriteCopy(pw::ConstBuf::Unowned(kRawRequest)),
      plain_writer.WriteCopy(pw::ConstBuf::Unowned(kRawRequest)),
      expected);
  ExpectFailsLikePlainWrite(harness,
                            time,
                            writer.ReserveWrite(kRawRequest.size()),
                            plain_writer.ReserveWrite(kRawRequest.size()),
                            expected);
  ExpectFailsLikePlainWrite(
      harness, time, writer.Finish(), plain_writer.Finish(), expected);
  EXPECT_FALSE(TimeoutIsRunning(time));
}

TEST(StreamTimeout, EmptyWriterFailsWithoutTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  TimeoutWriter<EchoRequest> writer =
      pw::rpc2::WithTimeout(Writer<EchoRequest>(), time, kTimeout);
  ExpectWritesFailLikePlainWriter(
      harness, time, writer, RpcStatus::WriteClosed());

  // A default-constructed `TimeoutWriter` uses the system clock.
  TimeoutWriter<EchoRequest> default_constructed;
  RpcStatus status = harness.RunToCompletion(default_constructed.Finish());
  EXPECT_EQ(status, RpcStatus::WriteClosed()) << status.str();
}

TEST(StreamTimeout, WriterIsEmptyAfterTake) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  // While the writer is open, a write starts a timeout, which ends with the
  // write.
  {
    auto write = writer.Write(EchoRequest{.val = 1});
    EXPECT_TRUE(TimeoutIsRunning(time));
  }
  EXPECT_FALSE(TimeoutIsRunning(time));

  Writer<EchoRequest> plain_writer = std::move(writer).Take();
  ExpectWritesFailLikePlainWriter(harness,
                                  time,
                                  writer,  // NOLINT(bugprone-use-after-move)
                                  RpcStatus::WriteClosed());

  // The `Writer` that was taken is still open.
  EXPECT_FALSE(plain_writer.is_closed());
  EXPECT_TRUE(harness.RunToCompletion(plain_writer.Finish()).ok());
}

TEST(StreamTimeout, FinishedWriterFailsWithoutTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  // `Finish()` on an open writer starts a timeout, although the writer is
  // closed from then on.
  {
    auto finish = writer.Finish();
    EXPECT_TRUE(writer.is_closed());
    EXPECT_TRUE(TimeoutIsRunning(time));
    EXPECT_TRUE(harness.RunToCompletion(finish).ok());
  }
  EXPECT_FALSE(TimeoutIsRunning(time));

  ExpectWritesFailLikePlainWriter(
      harness, time, writer, RpcStatus::WriteClosed());
}

TEST(StreamTimeout, CancelledWriterFailsWithoutTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  // A write through a call that ended resolves to the status it ended with.
  writer.Cancel();
  ExpectWritesFailLikePlainWriter(
      harness, time, writer, RpcStatus::Cancelled());
}

// A timeout for starting a call covers only sending the packet that starts it.
// It says nothing about the reads that follow.
TEST(StreamTimeout, StartTimeoutDoesNotLimitReads) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      Reader<EchoResponse> reader,
      harness.RunToCompletion(harness.pwpb_client().CountUpServerStream(
          EchoRequest{.val = 7}, kTimeout, time)));

  // The server sends nothing, and the read waits for it well past the timeout.
  auto read = reader.Read();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  EXPECT_EQ(harness.service().active_calls(), 1);

  harness.service().SendResponse();
  RpcResult<EchoResponse> response = harness.RunToCompletion(read);
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 7u);
}

TEST(StreamTimeout, ClientStreamResponseBeforeTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;
  harness.service().ReadRequests();

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(call.writer().Write(EchoRequest{.val = 3})).ok());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());

  auto response_future =
      pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout);
  RpcResult<EchoResponse> response = harness.RunToCompletion(response_future);
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 3u);
}

TEST(StreamTimeout, ClientStreamResponseTimesOutThenReceivesResponse) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  // The service does not read requests yet, so it does not respond.
  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(call.writer().Write(EchoRequest{.val = 5})).ok());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  ExpectTimesOut(harness,
                 time,
                 pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  // The call stays open; calling ReadResponse() again receives the reply.
  harness.service().ReadRequests();
  RpcResult<EchoResponse> response = harness.RunToCompletion(
      pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout));
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 5u);
}

TEST(StreamTimeout, ClientStreamResponseArrivesBeforeReadResponse) {
  TestHarness<StreamService> harness;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(call.writer().Write(EchoRequest{.val = 5})).ok());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());

  // Let the server send the response before any ReadResponse() wait starts.
  harness.service().ReadRequests();
  harness.RunUntilStalled();

  RpcResult<EchoResponse> response =
      harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 5u);
}

TEST(StreamTimeout, ClientStreamReadResponseAfterReadReturnsEndOfStream) {
  TestHarness<StreamService> harness;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(call.writer().Write(EchoRequest{.val = 5})).ok());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
  harness.service().ReadRequests();

  RpcResult<EchoResponse> first = harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(first.ok()) << first.status().str();
  EXPECT_EQ(first->val, 5u);

  RpcResult<EchoResponse> second = harness.RunToCompletion(call.ReadResponse());
  EXPECT_TRUE(second.status().IsEndOfStream()) << second.status().str();
}

TEST(StreamTimeout, ClientStreamResponseTimesOutThenCancelEndsCall) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  ExpectTimesOut(harness,
                 time,
                 pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  call.Cancel();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(StreamTimeout, ClientStreamResponseTimesOutThenDestroyCancelsCall) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  {
    PW_TEST_ASSERT_OK_AND_ASSIGN(
        auto call,
        harness.RunToCompletion(
            harness.pwpb_client().AccumulateClientStream()));
    EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
    harness.RunUntilStalled();
    EXPECT_EQ(harness.service().active_calls(), 1);

    ExpectTimesOut(harness,
                   time,
                   pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout));
    harness.RunUntilStalled();
    EXPECT_EQ(harness.service().active_calls(), 1);
  }

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(StreamTimeout, ClientStreamResponseFutureOutlivesCallAndCancelsOnTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  pw::rpc2::ReadFuture<EchoResponse> response_future;
  {
    PW_TEST_ASSERT_OK_AND_ASSIGN(
        auto call,
        harness.RunToCompletion(
            harness.pwpb_client().AccumulateClientStream()));
    EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
    response_future = call.ReadResponse();
  }

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  ExpectTimesOut(
      harness,
      time,
      pw::rpc2::WithTimeout(std::move(response_future), time, kTimeout));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(StreamTimeout, RawClientStreamResponseTimesOutAndLeavesCallOpen) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.raw_client().AccumulateClientStream()));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  ExpectTimesOut(harness,
                 time,
                 pw::rpc2::WithTimeout(call.ReadResponse(), time, kTimeout));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  call.Cancel();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

// =============================================================================
// Per-client default timeouts (`TimeoutClient` / `WithTimeout(client, ...)`)
// =============================================================================

TEST(StreamTimeout, TimeoutReaderAndWriterAllowNulloptTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call,
      harness.RunToCompletion(harness.pwpb_client().EchoBidiStream()));
  auto reader = pw::rpc2::WithTimeout(std::move(call.reader()), time, kTimeout);
  auto writer = pw::rpc2::WithTimeout(std::move(call.writer()), time, kTimeout);

  reader.set_timeout(std::nullopt);
  writer.set_timeout(std::nullopt);
  EXPECT_FALSE(reader.timeout().has_value());
  EXPECT_FALSE(writer.timeout().has_value());

  auto read = reader.Read();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());

  EXPECT_TRUE(
      harness.RunToCompletion(writer.Write(EchoRequest{.val = 4})).ok());
  harness.service().ReadRequests();
  harness.service().SendResponse();
  RpcResult<EchoResponse> response = harness.RunToCompletion(read);
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 4u);
}

TEST(TimeoutClientTest, UnarySucceedsBeforeDefaultTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);
  EXPECT_TRUE(echo.is_open());
  EXPECT_EQ(echo.timeouts().unary, kTimeout);
  EXPECT_FALSE(echo.timeouts().read.has_value());
  EXPECT_FALSE(echo.timeouts().write.has_value());
  EXPECT_FALSE(echo.timeouts().client_stream_response.has_value());

  const EchoRequest request{.val = 21};
  auto copy_result = harness.RunToCompletion(echo.EchoUnary(request));
  ASSERT_TRUE(copy_result.ok()) << copy_result.status().str();
  EXPECT_EQ(copy_result->val, 42u);

  auto move_result =
      harness.RunToCompletion(echo.EchoUnary(EchoRequest{.val = 5}));
  ASSERT_TRUE(move_result.ok()) << move_result.status().str();
  EXPECT_EQ(move_result->val, 10u);
}

TEST(TimeoutClientTest, UnaryTimesOutWithDefaultTimeout) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  TestEcho::TimeoutClient echo(harness.client(), timeouts, time);
  auto future = echo.EchoUnary(EchoRequest{.val = 21});

  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  EXPECT_EQ(harness.service().active_calls(), 1);

  time.AdvanceTime(SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(TimeoutClientTest, EmptyClientTimeoutsDoNotTimeOut) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  auto untimed = pw::rpc2::WithTimeout(
      harness.pwpb_client(), time, pw::rpc2::ClientTimeouts{});
  auto unary_fut = untimed.EchoUnary(EchoRequest{.val = 1});
  EXPECT_TRUE(harness.RunInTaskUntilStalled(unary_fut).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(unary_fut).IsPending());
}

TEST(TimeoutClientTest, UnaryOnlyTimeoutLeavesStreamsUntimed) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  pw::rpc2::ClientTimeouts unary_only;
  unary_only.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, unary_only);

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto reader,
      harness.RunToCompletion(echo.CountUpServerStream(EchoRequest{.val = 3})));
  EXPECT_FALSE(reader.timeout().has_value());
  auto read = reader.Read();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  harness.service().SendResponse();
  ASSERT_TRUE(harness.RunToCompletion(read).ok());

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
  EXPECT_FALSE(call.writer().timeout().has_value());
  EXPECT_FALSE(call.response_timeout().has_value());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
  auto resp = call.ReadResponse();
  EXPECT_TRUE(harness.RunInTaskUntilStalled(resp).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(resp).IsPending());
}

TEST(TimeoutClientTest, ShorterPerCallTimeoutOverridesDefault) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  auto short_future = echo.EchoUnary(EchoRequest{.val = 1}, kShortTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(short_future).IsPending());
  time.AdvanceTime(kShortTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> short_poll =
      harness.RunInTaskUntilStalled(short_future);
  ASSERT_TRUE(short_poll.IsReady());
  EXPECT_TRUE(short_poll->status().IsDeadlineExceeded())
      << short_poll->status().str();
}

TEST(TimeoutClientTest, LongerPerCallTimeoutOutlivesDefault) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  constexpr SystemClock::duration kLongTimeout = 2 * kTimeout;
  auto long_future = echo.EchoUnary(EchoRequest{.val = 2}, kLongTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(long_future).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  EXPECT_TRUE(harness.RunInTaskUntilStalled(long_future).IsPending());

  time.AdvanceTime(kTimeout);
  async2::Poll<RpcResult<EchoResponse>> long_poll =
      harness.RunInTaskUntilStalled(long_future);
  ASSERT_TRUE(long_poll.IsReady());
  EXPECT_TRUE(long_poll->status().IsDeadlineExceeded())
      << long_poll->status().str();
}

TEST(TimeoutClientTest, PerCallTimeProviderOverride) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime default_time;
  SimulatedTime override_time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo =
      pw::rpc2::WithTimeout(harness.pwpb_client(), default_time, timeouts);
  auto future = echo.EchoUnary(EchoRequest{.val = 1}, kTimeout, override_time);

  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  default_time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());

  override_time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();
}

TEST(TimeoutClientTest, SetTimeoutsUpdatesSubsequentCalls) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  constexpr SystemClock::duration kNewTimeout =
      SystemClock::for_at_least(std::chrono::seconds(2));
  timeouts.unary = kNewTimeout;
  echo.set_timeouts(timeouts);
  EXPECT_EQ(echo.timeouts().unary, kNewTimeout);

  ExpectTimesOut(
      harness, time, echo.EchoUnary(EchoRequest{.val = 1}), kNewTimeout);
}

TEST(TimeoutClientTest, ServiceClientCallsHaveNoTimeout) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);
  auto future = echo.service_client().EchoUnary(EchoRequest{.val = 1});

  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
}

TEST(TimeoutClientTest, RawCopyUsesDefaultAndOverrideTimeout) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto raw_echo = pw::rpc2::WithTimeout(harness.raw_client(), time, timeouts);
  const std::byte request[] = {std::byte{0x08}, std::byte{0x15}};

  ExpectTimesOut(
      harness, time, raw_echo.EchoUnary::Copy(pw::ConstBuf::Unowned(request)));

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  ExpectTimesOut(
      harness,
      time,
      raw_echo.EchoUnary::Copy(pw::ConstBuf::Unowned(request), kShortTimeout),
      kShortTimeout);
}

TEST(TimeoutClientTest, StreamStartUsesDefaultWriteTimeout) {
  TestHarness<EchoService> harness(/*respond=*/true);
  SimulatedTime time;

  // Fill the transport with unread requests so the next stream start pends.
  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto blocker,
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream()));
  decltype(blocker.writer().Write(EchoRequest{})) write;
  bool blocked = false;
  for (uint32_t i = 0; i < 16 && !blocked; ++i) {
    write = blocker.writer().Write(EchoRequest{.val = i});
    blocked = harness.RunInTaskUntilStalled(write).IsPending();
  }
  ASSERT_TRUE(blocked);

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.write = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);
  ExpectTimesOut(
      harness, time, echo.CountUpServerStream(EchoRequest{.val = 1}));
  ExpectTimesOut(harness, time, echo.AccumulateClientStream());
  ExpectTimesOut(harness, time, echo.EchoBidiStream());

  auto raw_echo = pw::rpc2::WithTimeout(harness.raw_client(), time, timeouts);
  ExpectTimesOut(harness, time, raw_echo.EchoBidiStream());

  timeouts.unary = kTimeout;
  raw_echo.set_timeouts(timeouts);
  ExpectTimesOut(harness, time, raw_echo.EchoUnary(16));

  harness.service().ReadRequests();
}

TEST(TimeoutClientTest, ServerStreamUsesReadTimeoutAndOverrideStartTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  constexpr SystemClock::duration kReadTimeout =
      SystemClock::for_at_least(std::chrono::seconds(2));
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.write = kTimeout;
  timeouts.read = kReadTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto reader,
      harness.RunToCompletion(echo.CountUpServerStream(
          EchoRequest{.val = 10},
          SystemClock::for_at_least(std::chrono::seconds(1)))));
  EXPECT_EQ(reader.timeout(), kReadTimeout);

  // Read times out after `kReadTimeout`, leaving the stream open.
  ExpectTimesOut(harness, time, reader.Read(), kReadTimeout);
  EXPECT_EQ(harness.service().active_calls(), 1);

  harness.service().SendResponse();
  RpcResult<EchoResponse> response = harness.RunToCompletion(reader.Read());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 10u);
}

TEST(TimeoutClientTest, ClientStreamWriteTimesOutAfterDefaultWrite) {
  constexpr SystemClock::duration kWriteTimeout =
      SystemClock::for_at_least(std::chrono::seconds(2));
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.write = kWriteTimeout;

  TestHarness<SilentStreamService> harness;
  SimulatedTime time;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
  EXPECT_EQ(call.writer().timeout(), kWriteTimeout);

  bool timed_out = false;
  for (uint32_t i = 0; i < 16 && !timed_out; ++i) {
    auto write = call.writer().Write(EchoRequest{.val = i});
    if (harness.RunInTaskUntilStalled(write).IsPending()) {
      time.AdvanceTime(kWriteTimeout + SystemClock::duration(1));
      async2::Poll<RpcStatus> poll = harness.RunInTaskUntilStalled(write);
      ASSERT_TRUE(poll.IsReady());
      EXPECT_TRUE(poll->IsDeadlineExceeded()) << poll->str();
      timed_out = true;
    }
  }
  ASSERT_TRUE(timed_out);
}

TEST(TimeoutClientTest, ClientStreamResponseTimerStartsOnResponseAccess) {
  constexpr SystemClock::duration kResponseTimeout =
      SystemClock::for_at_least(std::chrono::seconds(3));
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.client_stream_response = kResponseTimeout;

  TestHarness<SilentStreamService> harness;
  SimulatedTime time;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  {
    PW_TEST_ASSERT_OK_AND_ASSIGN(
        auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
    EXPECT_EQ(call.response_timeout(), kResponseTimeout);
    time.AdvanceTime(2 * kResponseTimeout);
    EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
    harness.RunUntilStalled();
    EXPECT_EQ(harness.service().active_calls(), 1);

    ExpectTimesOut(harness, time, call.ReadResponse(), kResponseTimeout);

    // Timing out only ends that wait; the call stays open until cancelled or
    // the handle is destroyed.
    harness.RunUntilStalled();
    EXPECT_EQ(harness.service().active_calls(), 1);
  }

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(TimeoutClientTest, BidiStreamUsesWriteAndReadTimeouts) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  constexpr SystemClock::duration kWriteTimeout =
      SystemClock::for_at_least(std::chrono::seconds(2));
  constexpr SystemClock::duration kReadTimeout =
      SystemClock::for_at_least(std::chrono::seconds(3));
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.read = kReadTimeout;
  timeouts.write = kWriteTimeout;
  auto raw_echo = pw::rpc2::WithTimeout(harness.raw_client(), time, timeouts);

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call, harness.RunToCompletion(raw_echo.EchoBidiStream()));
  EXPECT_EQ(call.writer().timeout(), kWriteTimeout);
  EXPECT_EQ(call.reader().timeout(), kReadTimeout);

  ExpectTimesOut(harness, time, call.reader().Read(), kReadTimeout);

  // The stream is still open: write a request and read the echoed response.
  EXPECT_TRUE(harness
                  .RunToCompletion(call.writer().WriteCopy(
                      pw::ConstBuf::Unowned(kRawRequest)))
                  .ok());
  RpcResult<pw::ConstBuf> echoed =
      harness.RunToCompletion(call.reader().Read());
  ASSERT_TRUE(echoed.ok()) << echoed.status().str();
  EXPECT_EQ(echoed->size(), kRawRequest.size());
}

TEST(TimeoutClientTest, EmptyTimeoutClientFailsWithClosed) {
  TestHarness<EchoService> harness(/*respond=*/true);
  TestEcho::TimeoutClient empty;
  EXPECT_FALSE(empty.is_open());

  RpcResult<EchoResponse> result =
      harness.RunToCompletion(empty.EchoUnary(EchoRequest{.val = 1}));
  EXPECT_TRUE(result.status().IsClosed()) << result.status().str();
}

TEST(TimeoutClientTest, PerCallReadOverrideAppliesWhenDefaultUnset) {
  TestHarness<StreamService> harness;
  SimulatedTime time;
  auto echo = pw::rpc2::WithTimeout(
      harness.pwpb_client(), time, pw::rpc2::ClientTimeouts{});

  PW_TEST_ASSERT_OK_AND_ASSIGN(auto call,
                               harness.RunToCompletion(echo.EchoBidiStream()));
  EXPECT_FALSE(call.reader().timeout().has_value());

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  ExpectTimesOut(
      harness, time, call.reader().Read(kShortTimeout), kShortTimeout);
  EXPECT_FALSE(call.reader().timeout().has_value());
}

TEST(TimeoutClientTest, ClientStreamResponseOverrideLeavesDefaultUnchanged) {
  TestHarness<StreamService> harness;
  SimulatedTime time;
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.client_stream_response = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(call.writer().Write(EchoRequest{.val = 4})).ok());
  EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());

  constexpr SystemClock::duration kShortTimeout =
      SystemClock::for_at_least(std::chrono::seconds(1));
  ExpectTimesOut(
      harness, time, call.ReadResponse(kShortTimeout), kShortTimeout);
  EXPECT_EQ(call.response_timeout(), kTimeout);
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  // Calling ReadResponse() again waits on the still-open call and gets the
  // reply.
  harness.service().ReadRequests();
  RpcResult<EchoResponse> response =
      harness.RunToCompletion(call.ReadResponse());
  ASSERT_TRUE(response.ok()) << response.status().str();
  EXPECT_EQ(response->val, 4u);
}

TEST(TimeoutClientTest,
     ClientStreamMovedResponseOutlivesCallAndCancelsOnTimeout) {
  TestHarness<SilentStreamService> harness;
  SimulatedTime time;
  pw::rpc2::ClientTimeouts timeouts;
  timeouts.client_stream_response = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  pw::rpc2::TimeoutClientStreamCall<EchoRequest, EchoResponse>::ResponseFuture
      response_future;
  {
    PW_TEST_ASSERT_OK_AND_ASSIGN(
        auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
    EXPECT_TRUE(harness.RunToCompletion(call.writer().Finish()).ok());
    response_future = call.ReadResponse();
  }

  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  ExpectTimesOut(harness, time, std::move(response_future), kTimeout);
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

template <typename T, typename = void>
struct HasCancel : std::false_type {};

template <typename T>
struct HasCancel<T, std::void_t<decltype(std::declval<T&>().Cancel())>>
    : std::true_type {};

static_assert(HasCancel<pw::rpc2::OptionalTimeoutFuture<
                  pw::rpc2::UnaryFuture<EchoRequest, EchoResponse>>>::value);
static_assert(!HasCancel<pw::rpc2::OptionalTimeoutFuture<
                  pw::rpc2::ReadFuture<EchoResponse>>>::value);

TEST(TimeoutClientTest, OptionalTimeoutFutureCancelForwardsToUnaryFuture) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.unary = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  auto future = echo.EchoUnary(EchoRequest{.val = 1});
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());

  future.Cancel();
  RpcResult<EchoResponse> result = harness.RunToCompletion(future);
  EXPECT_TRUE(result.status().IsCancelled()) << result.status().str();
}

TEST(TimeoutClientTest, TimeoutClientStreamCallCancelEndsCall) {
  TestHarness<SilentStreamService> harness;
  SimulatedTime time;
  auto echo = pw::rpc2::WithTimeout(
      harness.pwpb_client(), time, pw::rpc2::ClientTimeouts{});

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto call, harness.RunToCompletion(echo.AccumulateClientStream()));
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  call.Cancel();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 0);
}

TEST(TimeoutClientTest, PerOperationNulloptDisablesDefaultTimeout) {
  TestHarness<StreamService> harness;
  SimulatedTime time;

  pw::rpc2::ClientTimeouts timeouts;
  timeouts.read = kTimeout;
  timeouts.write = kTimeout;
  timeouts.client_stream_response = kTimeout;
  auto echo = pw::rpc2::WithTimeout(harness.pwpb_client(), time, timeouts);

  PW_TEST_ASSERT_OK_AND_ASSIGN(auto bidi,
                               harness.RunToCompletion(echo.EchoBidiStream()));
  auto read = bidi.reader().Read(std::nullopt);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(read).IsPending());

  PW_TEST_ASSERT_OK_AND_ASSIGN(
      auto client_stream,
      harness.RunToCompletion(echo.AccumulateClientStream()));
  EXPECT_TRUE(
      harness.RunToCompletion(client_stream.writer().Finish(std::nullopt))
          .ok());
  auto response_wait = client_stream.ReadResponse(std::nullopt);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(response_wait).IsPending());
  time.AdvanceTime(10 * kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(response_wait).IsPending());
}

template <typename T, typename = void>
struct CanWrapClientWithOtherClock : std::false_type {};

template <typename T>
struct CanWrapClientWithOtherClock<
    T,
    std::void_t<decltype(pw::rpc2::WithTimeout(
        std::declval<T>(),
        std::declval<async2::TimeProvider<OtherClock>&>(),
        pw::rpc2::ClientTimeouts{}))>> : std::true_type {};

static_assert(!CanWrapClientWithOtherClock<const TestEcho::Client&>::value);

}  // namespace

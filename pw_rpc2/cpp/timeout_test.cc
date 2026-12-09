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

// Tests for per-call client timeouts on unary RPCs:
// `client.Method(request, timeout)`, `client.Method::Copy(request, timeout)`,
// and `pw::rpc2::WithTimeout()`.

#include "pw_rpc2/timeout.h"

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
using ::pw::rpc2::RpcResult;
using ::pw::rpc2::RpcStatus;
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

// Completes immediately. Used for the methods these tests don't call.
class DoneFuture : public TestFuture {
 public:
  DoneFuture() = default;
  DoneFuture(EchoRequest, Writer<EchoResponse>) : TestFuture(true) {}
  DoneFuture(Reader<EchoRequest>, UnaryWriter<EchoResponse>)
      : TestFuture(true) {}
  DoneFuture(Reader<EchoRequest>, Writer<EchoResponse>) : TestFuture(true) {}

  async2::Poll<> Pend(async2::Context&) { return Complete(); }
};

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

  using CountUpServerStreamFuture = DoneFuture;
  using AccumulateClientStreamFuture = DoneFuture;
  using EchoBidiStreamFuture = DoneFuture;

 private:
  bool respond_;
  int active_calls_ = 0;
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
  TestHarness<SilentStreamService> harness;
  SimulatedTime time;

  auto call =
      harness.RunToCompletion(harness.pwpb_client().AccumulateClientStream());
  ASSERT_TRUE(call.ok()) << call.status().str();
  harness.RunUntilStalled();
  EXPECT_EQ(harness.service().active_calls(), 1);

  auto future =
      pw::rpc2::WithTimeout(std::move(call->response()), time, kTimeout);
  EXPECT_TRUE(harness.RunInTaskUntilStalled(future).IsPending());
  time.AdvanceTime(kTimeout + SystemClock::duration(1));
  async2::Poll<RpcResult<EchoResponse>> poll =
      harness.RunInTaskUntilStalled(future);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_TRUE(poll->status().IsDeadlineExceeded()) << poll->status().str();

  // Timing out a ResponseFuture cancels the call on the server.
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

TEST(RpcTimeout, NegativeTimeoutExpiresWithoutEpochAssert) {
  TestHarness<EchoService> harness(/*respond=*/false);
  SimulatedTime time;

  // At epoch 0, `now() + duration(-1) + 1 == time_point{}`. `WithTimeout()`
  // must avoid the epoch sentinel asserted by `TimeFuture` and time out.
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

}  // namespace

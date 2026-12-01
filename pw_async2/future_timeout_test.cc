// Copyright 2025 The Pigweed Authors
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

#include "pw_async2/future_timeout.h"

#include <chrono>  // IWYU pragma: keep
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_async2/await.h"
#include "pw_async2/channel.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/func_task.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/simulated_time_provider.h"
#include "pw_async2/task.h"
#include "pw_async2/value_future.h"
#include "pw_async2_private/in_place_test_util.h"
#include "pw_chrono/system_clock.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_function/function.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

namespace {

using namespace std::chrono_literals;

using pw::Function;
using pw::Result;
using pw::Status;
using pw::async2::BroadcastValueProvider;
using pw::async2::ChannelStorage;
using pw::async2::Context;
using pw::async2::CreateSpscChannel;
using pw::async2::DispatcherForTest;
using pw::async2::FuncTask;
using pw::async2::Poll;
using pw::async2::Ready;
using pw::async2::ReadyType;
using pw::async2::ReceiveFuture;
using pw::async2::ReceiveFutureWithTimeout;
using pw::async2::ReceiveFutureWithTimeoutOrClosed;
using pw::async2::Receiver;
using pw::async2::ReserveSendFutureWithTimeout;
using pw::async2::ReserveSendFutureWithTimeoutOrClosed;
using pw::async2::Sender;
using pw::async2::SendFutureWithTimeout;
using pw::async2::SendFutureWithTimeoutOrClosed;
using pw::async2::SendReservation;
using pw::async2::SimulatedTimeProvider;
using pw::async2::Timeout;
using pw::async2::TimeoutOr;
using pw::async2::TimeoutOrClosed;
using pw::chrono::SystemClock;

template <typename FutureType, typename ProviderFunction>
typename FutureType::value_type DoDispatchCommon(
    FutureType future, ProviderFunction&& provider_function) {
  DispatcherForTest dispatcher;

  typename FutureType::value_type result{};
  FuncTask task([&result, pend_future = std::move(future)](
                    Context& cx) mutable -> Poll<> {
    PW_AWAIT(result, pend_future, cx);
    return Ready();
  });

  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  std::forward<ProviderFunction>(provider_function)();
  EXPECT_FALSE(dispatcher.RunUntilStalled());
  return result;
}

TEST(FutureTimeout, IntValueTimeoutOrResolvesWithoutTimeoutRealClock) {
  // Since we are intentionally using the default system clock for this test...
  // One hundred hours shouldn't cause trouble or flakiness, when we don't
  // expect a timeout, and we are resolving the future manually almost
  // immediately.
  constexpr auto large_timeout = 100h;

  BroadcastValueProvider<int> value_provider;
  auto future = TimeoutOr(value_provider.Get(), large_timeout, 9999);
  static_assert(pw::async2::Future<decltype(future)>);

  const int result =
      DoDispatchCommon(std::move(future), [&] { value_provider.Resolve(27); });
  EXPECT_EQ(result, 27);
}

TEST(FutureTimeout, DefaultConstructAndAssign) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto future =
      TimeoutOr(value_provider.Get(), time_provider, 30s, [] { return 9999; });

  decltype(future) other;
  EXPECT_FALSE(other.is_pendable());
  EXPECT_FALSE(other.is_complete());

  other = std::move(future);

  EXPECT_FALSE(future.is_pendable());  // NOLINT(bugprone-use-after-move)
  EXPECT_FALSE(future.is_complete());  // NOLINT(bugprone-use-after-move)

  EXPECT_TRUE(other.is_pendable());
  EXPECT_FALSE(other.is_complete());
}

TEST(FutureTimeout, IntValueTimeoutOrFunctionReturnResolvesOnTimeout) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto future =
      TimeoutOr(value_provider.Get(), time_provider, 30s, [] { return 9999; });

  const int result = DoDispatchCommon(std::move(future),
                                      [&] { time_provider.AdvanceTime(31s); });

  EXPECT_EQ(result, 9999);
}

TEST(FutureTimeout, IntValueTimeoutOrRuntimeValueResolvesOnTimeout) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto future = TimeoutOr(value_provider.Get(), time_provider, 30s, 8888);

  const int result = DoDispatchCommon(std::move(future),
                                      [&] { time_provider.AdvanceTime(31s); });

  EXPECT_EQ(result, 8888);
}

TEST(FutureTimeout, IntValueTimeoutOrCompileTimeConstantResolvesOnTimeout) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto future = TimeoutOr(value_provider.Get(),
                          time_provider,
                          30s,
                          std::integral_constant<int, 7777>());

  const int result = DoDispatchCommon(std::move(future),
                                      [&] { time_provider.AdvanceTime(31s); });

  EXPECT_EQ(result, 7777);
}

TEST(FutureTimeout, IntValueTimeoutResolvesToDeadlineExceededOnTimeout) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto future = Timeout(value_provider.Get(), time_provider, 30s);

  const Result<int> result = DoDispatchCommon(
      std::move(future), [&] { time_provider.AdvanceTime(31s); });

  EXPECT_TRUE(result.status().IsDeadlineExceeded());
}

TEST(FutureTimeout, IntValueTimeoutResolvesToProviderValueOnRace) {
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;

  auto future = TimeoutOr(value_provider.Get(), time_provider, 30s, 9999);

  const int result = DoDispatchCommon(std::move(future), [&] {
    value_provider.Resolve(27);
    time_provider.AdvanceTime(31s);
  });

  EXPECT_EQ(result, 27);
}

[[maybe_unused]] void CannotConstructTimeoutOrWithVoidValueFuture() {
#if PW_NC_TEST(TestCannotConstructTimeoutOrWithVoidValueFuture)
  PW_NC_EXPECT("ValueFuture<void> cannot be used with TimeoutOr");
  BroadcastValueProvider<void> void_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  [[maybe_unused]] TimeoutOr(void_provider.Get(), time_provider, 30s);
#endif  // PW_NC_TEST
}

TEST(FutureTimeout, VoidValueTimeoutResolvesWithoutTimeout) {
  // If a `void` future is resolved before timing out, it resolves as completed.
  BroadcastValueProvider<void> void_provider;
  SimulatedTimeProvider<SystemClock> time_provider;

  auto future = Timeout(void_provider.Get(), time_provider, 30s);

  [[maybe_unused]] const Result<ReadyType> result =
      DoDispatchCommon(std::move(future), [&] { void_provider.Resolve(); });

  EXPECT_TRUE(result.status().ok());
}

TEST(FutureTimeout, VoidValueTimeoutResolvesToDeadlineExceededOnTimeout) {
  // If a `void` future is set to time out with an error, and it times out, the
  // error is DEADLINE_EXCEEDED.
  BroadcastValueProvider<void> void_provider;
  SimulatedTimeProvider<SystemClock> time_provider;

  auto future = Timeout(void_provider.Get(), time_provider, 30s);

  const Result<ReadyType> result = DoDispatchCommon(
      std::move(future), [&] { time_provider.AdvanceTime(31s); });

  EXPECT_TRUE(result.status().IsDeadlineExceeded());
}

template <typename T>
void DrainChannelToAvoidAssertOnDestruction(Receiver<T>&& channel_receiver) {
  // Needed as the channel asserts if there is any data in it on destruction!
  DispatcherForTest dispatcher;
  ReceiveFuture<T> receive_future;
  auto drain_task =
      FuncTask([&receive_future,
                receiver = std::move(channel_receiver)](Context& cx) -> Poll<> {
        while (true) {
          if (!receive_future.is_pendable()) {
            receive_future = receiver.Receive();
          }

          PW_AWAIT([[maybe_unused]] const auto result, receive_future, cx);
          if (!result) {
            return Ready();
          }
        }
      });

  dispatcher.Post(drain_task);
  dispatcher.RunUntilStalled();
}

TEST(FutureTimeout, SendFutureTimeoutOrClosedResolvesToClosedOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  SendFutureWithTimeoutOrClosed<int> send_future;
  static_assert(
      std::is_same_v<typename decltype(send_future)::value_type, bool>);
  int send_count = 0;
  FuncTask send_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!send_future.is_pendable()) {
        send_future =
            TimeoutOrClosed(sender.Send(send_count), time_provider, 30s);
      }

      PW_AWAIT(const bool sent, send_future, cx);
      if (!sent) {
        return Ready();
      }

      send_count += 1;
      send_future = SendFutureWithTimeoutOrClosed<int>();
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(send_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  time_provider.AdvanceTime(31s);

  // Ends due to timeout.
  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, SendFutureTimeoutResolvesToDeadlineExceededOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  SendFutureWithTimeout<int> send_future;
  int send_count = 0;
  Status send_status = {};
  FuncTask send_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!send_future.is_pendable()) {
        send_future = Timeout(sender.Send(send_count), time_provider, 30s);
      }

      PW_AWAIT(const Result<bool> result, send_future, cx);
      if (!result.ok()) {
        send_status = result.status();
        return Ready();
      }

      if (!*result) {
        send_status = Status{};
        return Ready();
      }

      send_count += 1;
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(send_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  EXPECT_TRUE(send_status.ok());

  time_provider.AdvanceTime(31s);
  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  EXPECT_TRUE(send_status.IsDeadlineExceeded());

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, ReserveSendFutureTimeoutOrClosedResolvesToClosedOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  ReserveSendFutureWithTimeoutOrClosed<int> send_reservation;
  int send_count = 0;
  FuncTask send_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!send_reservation.is_pendable()) {
        send_reservation =
            TimeoutOrClosed(sender.ReserveSend(), time_provider, 30s);
      }

      PW_AWAIT(
          std::optional<SendReservation<int>> result, send_reservation, cx);
      if (!result.has_value()) {
        return Ready();
      }

      result->Commit(send_count);
      send_count += 1;
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(send_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  time_provider.AdvanceTime(31s);

  // Ends due to timeout.
  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout,
     ReserveSendFutureTimeoutOrClosedResolvesToDeadlineExceededOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  ReserveSendFutureWithTimeout<int> send_reservation;
  int send_count = 0;
  Status send_status = {};
  FuncTask send_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!send_reservation.is_pendable()) {
        send_reservation = Timeout(sender.ReserveSend(), time_provider, 30s);
      }

      PW_AWAIT(Result<std::optional<SendReservation<int>>> result,
               send_reservation,
               cx);

      if (!result.ok()) {
        send_status = result.status();
        return Ready();
      }

      if (!*result) {
        send_status = Status{};
        return Ready();
      }

      (*result)->Commit(send_count);
      send_count += 1;
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(send_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  EXPECT_TRUE(send_status.ok());

  time_provider.AdvanceTime(31s);
  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(send_count, 2);
  EXPECT_TRUE(send_status.IsDeadlineExceeded());

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, ReceiveFutureTimeoutOrClosedResolvesToClosedOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  // Load up the queue
  ASSERT_TRUE(sender.TrySend(1).ok());
  ASSERT_TRUE(sender.TrySend(2).ok());

  ReceiveFutureWithTimeoutOrClosed<int> receive_future;
  int receive_count = 0;
  FuncTask receive_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!receive_future.is_pendable()) {
        receive_future =
            TimeoutOrClosed(receiver.Receive(), time_provider, 30s);
      }

      PW_AWAIT(const std::optional<int> result, receive_future, cx);
      if (!result) {
        return Ready();
      }

      receive_count += 1;
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(receive_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(receive_count, 2);

  time_provider.AdvanceTime(31s);

  // Ends due to timeout.
  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(receive_count, 2);

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, ReceiveFutureTimeoutResolvesToDeadlineExceededOnTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  // Load up the queue
  ASSERT_TRUE(sender.TrySend(1).ok());
  ASSERT_TRUE(sender.TrySend(2).ok());

  ReceiveFutureWithTimeout<int> receive_future;
  int receive_count = 0;
  Status receive_status = {};
  FuncTask receive_task([&](Context& cx) -> Poll<> {
    while (true) {
      if (!receive_future.is_pendable()) {
        receive_future = Timeout(receiver.Receive(), time_provider, 30s);
      }

      PW_AWAIT(const Result<std::optional<int>> result, receive_future, cx);

      if (!result.ok()) {
        receive_status = result.status();
        return Ready();
      }

      if (!*result) {
        receive_status = Status{};
        return Ready();
      }

      receive_count += 1;
    }
  });

  DispatcherForTest dispatcher;
  dispatcher.Post(receive_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_EQ(receive_count, 2);
  EXPECT_TRUE(receive_status.ok());

  time_provider.AdvanceTime(31s);

  EXPECT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(receive_count, 2);
  EXPECT_TRUE(receive_status.IsDeadlineExceeded());

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

using ::pw::async2::test::MoveCounters;
using ::pw::async2::test::MoveCountingFuture;

class CountingTimeProvider {
 public:
  explicit CountingTimeProvider(MoveCounters& counters, bool ready_immediately)
      : counters_(counters), ready_(ready_immediately) {}

  MoveCountingFuture<void> WaitFor(SystemClock::duration) {
    return MoveCountingFuture<void>(counters_, 0, ready_);
  }

 private:
  MoveCounters& counters_;
  bool ready_;
};

TEST(FutureTimeout, CreateFutureWithTimeoutInPlaceZeroMoves) {
  MoveCounters primary_counters;
  MoveCounters timeout_counters;
  {
    auto future = pw::async2::CreateFutureWithTimeout<int>(
        std::in_place,
        [&] { return MoveCountingFuture<int>(primary_counters, 55, true); },
        [&] { return MoveCountingFuture<void>(timeout_counters, 0, false); },
        [] { return pw::async2::ReadyConstantValueResolution<int, int>(-1); });
    EXPECT_EQ(primary_counters.constructed, 1);
    EXPECT_EQ(primary_counters.moved, 0);
    EXPECT_EQ(timeout_counters.constructed, 1);
    EXPECT_EQ(timeout_counters.moved, 0);

    DispatcherForTest dispatcher;
    int out = 0;
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(out, future, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(out, 55);
    EXPECT_EQ(primary_counters.moved, 0);
    EXPECT_EQ(timeout_counters.moved, 0);
  }
  EXPECT_EQ(primary_counters.destroyed, 1);
  EXPECT_EQ(timeout_counters.destroyed, 1);
}

TEST(FutureTimeout, TimeoutInPlaceZeroMovesForPrimaryAndTimeout) {
  MoveCounters primary_counters;
  MoveCounters timeout_counters;
  CountingTimeProvider fake_tp(timeout_counters, false);

  {
    auto future = Timeout(
        std::in_place,
        [&] { return MoveCountingFuture<int>(primary_counters, 77, true); },
        fake_tp,
        10s);
    EXPECT_EQ(primary_counters.constructed, 1);
    EXPECT_EQ(primary_counters.moved, 0);
    EXPECT_EQ(timeout_counters.constructed, 1);
    EXPECT_EQ(timeout_counters.moved, 0);

    DispatcherForTest dispatcher;
    Result<int> result = Status::Unknown();
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, future, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    PW_TEST_ASSERT_OK(result);
    EXPECT_EQ(*result, 77);
    EXPECT_EQ(primary_counters.moved, 0);
    EXPECT_EQ(timeout_counters.moved, 0);
  }
  EXPECT_EQ(primary_counters.destroyed, 1);
  EXPECT_EQ(timeout_counters.destroyed, 1);
}

TEST(FutureTimeout, TimeoutInPlaceSystemClockZeroMoves) {
  MoveCounters primary_counters;
  {
    auto sys_future = Timeout(
        std::in_place,
        [&] { return MoveCountingFuture<int>(primary_counters, 88, true); },
        100h);
    EXPECT_EQ(primary_counters.constructed, 1);
    EXPECT_EQ(primary_counters.moved, 0);
    DispatcherForTest dispatcher;
    Result<int> result = Status::Unknown();
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, sys_future, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    PW_TEST_ASSERT_OK(result);
    EXPECT_EQ(*result, 88);
    EXPECT_EQ(primary_counters.moved, 0);
  }
  EXPECT_EQ(primary_counters.destroyed, 1);
}

TEST(FutureTimeout, OptionalEmplaceTimeoutOrConstantSentinelZeroMoves) {
  SimulatedTimeProvider<SystemClock> time_provider;
  MoveCounters counters;
  {
    std::optional<
        pw::async2::CustomFutureWithTimeoutOr<MoveCountingFuture<int>, int>>
        opt_or;
    opt_or.emplace(
        std::in_place,
        [&] { return MoveCountingFuture<int>(counters, 12, false); },
        time_provider,
        30s,
        -1);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);

    DispatcherForTest dispatcher;
    int result = 0;
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, *opt_or, cx);
      return Ready();
    });
    dispatcher.Post(task);
    EXPECT_TRUE(dispatcher.RunUntilStalled());
    time_provider.AdvanceTime(31s);
    dispatcher.RunToCompletion();
    EXPECT_EQ(result, -1);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTimeout, TimeoutOrInPlaceCallbackSentinelZeroMoves) {
  SimulatedTimeProvider<SystemClock> time_provider;
  MoveCounters counters;
  {
    auto future = TimeoutOr(
        std::in_place,
        [&] { return MoveCountingFuture<int>(counters, 33, false); },
        time_provider,
        10s,
        [] { return 999; });
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);

    DispatcherForTest dispatcher;
    int result = 0;
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, future, cx);
      return Ready();
    });
    dispatcher.Post(task);
    EXPECT_TRUE(dispatcher.RunUntilStalled());
    time_provider.AdvanceTime(11s);
    dispatcher.RunToCompletion();
    EXPECT_EQ(result, 999);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTimeout, TimeoutOrInPlaceSystemClockZeroMoves) {
  MoveCounters counters;
  {
    auto sys_future = TimeoutOr(
        std::in_place,
        [&] { return MoveCountingFuture<int>(counters, 44, true); },
        100h,
        -2);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    DispatcherForTest dispatcher;
    int result = 0;
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, sys_future, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(result, 44);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTimeout, OptionalEmplaceTimeoutTimeProviderZeroMoves) {
  SimulatedTimeProvider<SystemClock> time_provider;
  MoveCounters counters;
  {
    std::optional<pw::async2::CustomFutureWithTimeout<MoveCountingFuture<int>>>
        opt_timeout;
    opt_timeout.emplace(
        std::in_place,
        [&] { return MoveCountingFuture<int>(counters, 65, true); },
        time_provider,
        30s);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);

    DispatcherForTest dispatcher;
    Result<int> result = Status::Unknown();
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, *opt_timeout, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    PW_TEST_ASSERT_OK(result);
    EXPECT_EQ(*result, 65);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTimeout, OptionalEmplaceTimeoutSystemClockZeroMoves) {
  MoveCounters counters;
  {
    std::optional<pw::async2::CustomFutureWithTimeout<MoveCountingFuture<int>>>
        sys_opt_timeout;
    sys_opt_timeout.emplace(
        std::in_place,
        [&] { return MoveCountingFuture<int>(counters, 66, true); },
        100h);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);

    DispatcherForTest dispatcher;
    Result<int> result = Status::Unknown();
    FuncTask task([&](Context& cx) -> Poll<> {
      PW_AWAIT(result, *sys_opt_timeout, cx);
      return Ready();
    });
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    PW_TEST_ASSERT_OK(result);
    EXPECT_EQ(*result, 66);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTimeout, TimeoutOrClosedInPlaceSendAndReceive) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  std::optional<ReceiveFutureWithTimeoutOrClosed<int>> rx_future;
  rx_future.emplace(
      std::in_place, [&] { return receiver.Receive(); }, time_provider, 30s);
  auto tx_future =
      TimeoutOrClosed(std::in_place, [&] { return sender.Send(123); }, 100h);

  DispatcherForTest dispatcher;
  bool sent = false;
  std::optional<int> received;
  FuncTask tx_task([&](Context& cx) -> Poll<> {
    PW_AWAIT(sent, tx_future, cx);
    return Ready();
  });
  FuncTask rx_task([&](Context& cx) -> Poll<> {
    PW_AWAIT(received, *rx_future, cx);
    return Ready();
  });
  dispatcher.Post(tx_task);
  dispatcher.Post(rx_task);
  dispatcher.RunToCompletion();

  EXPECT_TRUE(sent);
  ASSERT_TRUE(received.has_value());
  EXPECT_EQ(*received, 123);

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, TimeoutOrClosedInPlaceReserveSend) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  DispatcherForTest dispatcher;
  auto reserve_tx = TimeoutOrClosed(
      std::in_place, [&] { return sender.ReserveSend(); }, time_provider, 10s);
  std::optional<SendReservation<int>> reservation;
  FuncTask reserve_task([&](Context& cx) -> Poll<> {
    PW_AWAIT(reservation, reserve_tx, cx);
    return Ready();
  });
  dispatcher.Post(reserve_task);
  dispatcher.RunToCompletion();
  ASSERT_TRUE(reservation.has_value());
  reservation->Commit(456);

  auto rx_reserved =
      TimeoutOrClosed(std::in_place, [&] { return receiver.Receive(); }, 100h);
  std::optional<int> reserved_received;
  FuncTask rx_reserved_task([&](Context& cx) -> Poll<> {
    PW_AWAIT(reserved_received, rx_reserved, cx);
    return Ready();
  });
  dispatcher.Post(rx_reserved_task);
  dispatcher.RunToCompletion();
  ASSERT_TRUE(reserved_received.has_value());
  EXPECT_EQ(*reserved_received, 456);

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, TimeoutOrClosedInPlaceReceiveTimeout) {
  ChannelStorage<int, 2> storage;
  SimulatedTimeProvider<SystemClock> time_provider;
  auto channel_result = CreateSpscChannel(storage);
  auto handle = std::move(std::get<0>(channel_result));
  auto sender = std::move(std::get<1>(channel_result));
  auto receiver = std::move(std::get<2>(channel_result));
  handle.Release();

  DispatcherForTest dispatcher;
  auto timeout_rx = TimeoutOrClosed(
      std::in_place, [&] { return receiver.Receive(); }, time_provider, 10s);
  std::optional<int> timed_out_val = 42;
  FuncTask timeout_task([&](Context& cx) -> Poll<> {
    PW_AWAIT(timed_out_val, timeout_rx, cx);
    return Ready();
  });
  dispatcher.Post(timeout_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  time_provider.AdvanceTime(11s);
  dispatcher.RunToCompletion();
  EXPECT_FALSE(timed_out_val.has_value());

  DrainChannelToAvoidAssertOnDestruction(std::move(receiver));
}

TEST(FutureTimeout, OptionalValueFutureWithTimeoutOrNulloptEmplace) {
  SimulatedTimeProvider<SystemClock> time_provider;
  BroadcastValueProvider<std::optional<int>> provider;

  std::optional<
      pw::async2::OptionalValueFutureWithTimeoutOr<int, std::nullopt_t>>
      opt_timeout;
  opt_timeout.emplace(
      std::in_place,
      [&] { return provider.Get(); },
      time_provider,
      30s,
      std::nullopt);

  DispatcherForTest dispatcher;
  std::optional<int> result = 123;
  FuncTask task([&](Context& cx) -> Poll<> {
    PW_AWAIT(result, *opt_timeout, cx);
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  time_provider.AdvanceTime(31s);
  dispatcher.RunToCompletion();
  EXPECT_FALSE(result.has_value());
}

TEST(FutureTimeout, OptionalValueFutureWithTimeoutOrNulloptSystemClockEmplace) {
  BroadcastValueProvider<std::optional<int>> provider;

  std::optional<
      pw::async2::OptionalValueFutureWithTimeoutOr<int, std::nullopt_t>>
      sys_opt;
  sys_opt.emplace(
      std::in_place, [&] { return provider.Get(); }, 100h, std::nullopt);
  EXPECT_TRUE(sys_opt->is_pendable());
}

TEST(FutureTimeout, OptionalEmplaceTimeoutOrWithCallableSentinel) {
  SimulatedTimeProvider<SystemClock> time_provider;
  MoveCounters counters;
  std::optional<pw::async2::CustomFutureWithTimeoutOr<MoveCountingFuture<int>,
                                                      Function<int()>>>
      opt_fn;
  opt_fn.emplace(
      std::in_place,
      [&] { return MoveCountingFuture<int>(counters, 12, false); },
      time_provider,
      30s,
      [] { return 999; });
  EXPECT_EQ(counters.constructed, 1);
  EXPECT_EQ(counters.moved, 0);

  DispatcherForTest dispatcher;
  int result = 0;
  FuncTask task([&](Context& cx) -> Poll<> {
    PW_AWAIT(result, *opt_fn, cx);
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  time_provider.AdvanceTime(31s);
  dispatcher.RunToCompletion();
  EXPECT_EQ(result, 999);
  EXPECT_EQ(counters.moved, 0);
}

[[maybe_unused]] void InPlaceTimeoutNegativeTests() {
#if PW_NC_TEST(TestCannotConstructInPlaceTimeoutOrWithVoidValueFuture)
  PW_NC_EXPECT("ValueFuture<void> cannot be used with TimeoutOr");
  BroadcastValueProvider<void> void_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  TimeoutOr(
      std::in_place, [&] { return void_provider.Get(); }, time_provider, 30s);
#elif PW_NC_TEST(TestCannotConstructInPlaceTimeoutOrWithVoidFutureAndSentinel)
  PW_NC_EXPECT("Void futures cannot be used with TimeoutOr");
  BroadcastValueProvider<void> void_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  [[maybe_unused]] auto f = TimeoutOr(
      std::in_place,
      [&] { return void_provider.Get(); },
      time_provider,
      30s,
      0);
#elif PW_NC_TEST(TestCannotConstructInPlaceTimeoutOrMissingSentinel)
  PW_NC_EXPECT("no matching function for call to .*TimeoutOr");
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  TimeoutOr(
      std::in_place, [&] { return value_provider.Get(); }, time_provider, 30s);
#elif PW_NC_TEST(TestCannotConstructInPlaceTimeoutOrClosedWithNonChannelFuture)
  PW_NC_EXPECT(
      "TimeoutOrClosed only supports ReceiveFuture, SendFuture, or "
      "ReserveSendFuture");
  BroadcastValueProvider<int> value_provider;
  SimulatedTimeProvider<SystemClock> time_provider;
  [[maybe_unused]] auto f = TimeoutOrClosed(
      std::in_place, [&] { return value_provider.Get(); }, time_provider, 30s);
#elif PW_NC_TEST(TestCannotConstructInPlaceTimeoutWithNonFutureFactory)
  PW_NC_EXPECT("make_primary must return a Future type");
  SimulatedTimeProvider<SystemClock> time_provider;
  [[maybe_unused]] auto f =
      Timeout(std::in_place, [] { return 42; }, time_provider, 30s);
#endif  // PW_NC_TEST
}

}  // namespace

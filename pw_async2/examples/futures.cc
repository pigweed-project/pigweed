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

#include <optional>
#include <tuple>
#include <utility>

#include "pw_allocator/testing.h"
#include "pw_assert/assert.h"
#include "pw_async2/await.h"
#include "pw_async2/coro.h"
#include "pw_async2/dispatcher.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future.h"
#include "pw_async2/future_or_value.h"
#include "pw_async2/future_task.h"
#include "pw_async2/future_timeout.h"
#include "pw_async2/join.h"
#include "pw_async2/poll.h"
#include "pw_async2/simulated_time_provider.h"
#include "pw_async2/task.h"
#include "pw_async2/time_provider.h"
#include "pw_async2/try.h"
#include "pw_async2/value_future.h"
#include "pw_chrono/system_clock.h"
#include "pw_log/log.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

using ::pw::async2::JoinFuture;
using ::pw::async2::Timeout;
using ::pw::async2::TimeoutOr;
using ::pw::async2::ValueFuture;
using ::std::chrono_literals::operator""ms;

namespace {

// DOCSTAG: [pw_async2-examples-futures-number-generator]
class NumberGenerator {
 public:
  ValueFuture<int> GetNextNumber();
};
// DOCSTAG: [pw_async2-examples-futures-number-generator]

// DOCSTAG: [pw_async2-examples-futures-my-task]
class MyTask : public pw::async2::Task {
 private:
  pw::async2::Poll<> DoPend(pw::async2::Context& cx) override {
    // The future begins in a default-constructed state, which is not
    // pendable. Initialize it on the task's first run.
    if (!future_.is_pendable()) {
      future_ = generator_.GetNextNumber();
    }

    PW_AWAIT(int number, future_, cx);
    PW_LOG_INFO("Received number: %d", number);

    return pw::async2::Ready();
  }

  NumberGenerator generator_;
  ValueFuture<int> future_;
};
// DOCSTAG: [pw_async2-examples-futures-my-task]

// DOCSTAG: [pw_async2-examples-futures-my-coro]
pw::async2::Coro<void> MyCoroutineFunction(pw::async2::CoroContext,
                                           NumberGenerator& generator) {
  // Pigweed's coroutine integration allows futures to be awaited directly.
  int number = co_await generator.GetNextNumber();
  PW_LOG_INFO("Received number: %d", number);
}
// DOCSTAG: [pw_async2-examples-futures-my-coro]

}  // namespace

// DOCSTAG: [pw_async2-examples-futures-join-function]
ValueFuture<pw::Status> DoWork(int id);
// DOCSTAG: [pw_async2-examples-futures-join-function]

namespace {

// DOCSTAG: [pw_async2-examples-futures-join-task]
class JoinTask : public pw::async2::Task {
 private:
  pw::async2::Poll<> DoPend(pw::async2::Context& cx) override {
    if (!future_.is_pendable()) {
      // Start three futures concurrently and wait for all of them
      // to complete.
      future_ = pw::async2::Join(DoWork(1), DoWork(2), DoWork(3));
    }

    PW_AWAIT(auto results, future_, cx);
    auto [status1, status2, status3] = std::move(results);

    if (!status1.ok() || !status2.ok() || !status3.ok()) {
      PW_LOG_ERROR("Operation failed");
    } else {
      PW_LOG_INFO("All operations succeeded");
    }

    return pw::async2::Ready();
  }

  JoinFuture<ValueFuture<pw::Status>,
             ValueFuture<pw::Status>,
             ValueFuture<pw::Status>>
      future_;
};
// DOCSTAG: [pw_async2-examples-futures-join-task]

// DOCSTAG: [pw_async2-examples-futures-join-coro]
pw::async2::Coro<pw::Status> JoinExample(pw::async2::CoroContext) {
  // Start three futures concurrently and wait for all of them to complete.
  auto [status1, status2, status3] =
      co_await pw::async2::Join(DoWork(1), DoWork(2), DoWork(3));

  if (!status1.ok() || !status2.ok() || !status3.ok()) {
    PW_LOG_ERROR("Operation failed");
    co_return pw::Status::Internal();
  }
  PW_LOG_INFO("All operations succeeded");
  co_return pw::OkStatus();
}
// DOCSTAG: [pw_async2-examples-futures-join-coro]

// DOCSTAG: [pw_async2-examples-futures-future-or-value]
class ConcurrentOperationsTask : public pw::async2::Task {
 private:
  pw::async2::Poll<> DoPend(pw::async2::Context& cx) override {
    // Start operations if they haven't been started yet.
    if (op_a_.empty()) {
      op_a_ = DoWork(1);
    }
    if (op_b_.empty()) {
      op_b_ = DoWork(2);
    }

    // Advance both slots without short-circuiting.
    PW_FOV_TRY_ADVANCE(cx, op_a_, op_b_);

    // Both values are now available.
    pw::Status status_a = op_a_.Take();
    pw::Status status_b = op_b_.Take();

    if (status_a.ok() && status_b.ok()) {
      PW_LOG_INFO("Both operations completed successfully");
    }

    return pw::async2::Ready();
  }

  pw::async2::FutureOrValue<ValueFuture<pw::Status>> op_a_;
  pw::async2::FutureOrValue<ValueFuture<pw::Status>> op_b_;
};
// DOCSTAG: [pw_async2-examples-futures-future-or-value]

}  // namespace

// DOCSTAG: [pw_async2-examples-futures-select-functions]
#include "pw_async2/select.h"

ValueFuture<int> DoWork();
ValueFuture<int> DoOtherWork();
// DOCSTAG: [pw_async2-examples-futures-select-functions]

namespace {

// DOCSTAG: [pw_async2-examples-futures-select-task]
class SelectTask : public pw::async2::Task {
 private:
  pw::async2::Poll<> DoPend(pw::async2::Context& cx) override {
    if (!future_.is_pendable()) {
      // Race two futures and wait for the first one to complete.
      future_ = pw::async2::Select(DoWork(), DoOtherWork());
    }

    PW_AWAIT(auto results, future_, cx);

    // Check which future(s) completed.
    // In this example, we check all of them, but it's common to return
    // after the first result.
    if (results.has_value<0>()) {
      PW_LOG_INFO("DoWork completed with: %d", results.value<0>());
    }
    if (results.has_value<1>()) {
      PW_LOG_INFO("DoOtherWork completed with: %d", results.value<1>());
    }

    return pw::async2::Ready();
  }

  pw::async2::SelectFuture<ValueFuture<int>, ValueFuture<int>> future_;
};
// DOCSTAG: [pw_async2-examples-futures-select-task]

// DOCSTAG: [pw_async2-examples-futures-select-coro]
pw::async2::Coro<void> SelectExample(pw::async2::CoroContext) {
  // Race two futures and wait for the first one to complete.
  auto results = co_await pw::async2::Select(DoWork(), DoOtherWork());

  // Check which future(s) completed.
  // In this example, we check all of them, but it's common to return
  // after the first result.
  if (results.has_value<0>()) {
    int result = results.value<0>();
    PW_LOG_INFO("DoWork completed with: %d", result);
  }

  if (results.has_value<1>()) {
    int result = results.value<1>();
    PW_LOG_INFO("DoOtherWork completed with: %d", result);
  }
}
// DOCSTAG: [pw_async2-examples-futures-select-coro]

// DOCSTAG: [pw_async2-examples-futures-pw-select-functions]
ValueFuture<int> ReceiveMessage();
// DOCSTAG: [pw_async2-examples-futures-pw-select-functions]

// DOCSTAG: [pw_async2-examples-futures-pw-select-task]
class MessageCounterTask : public pw::async2::Task {
 public:
  explicit MessageCounterTask(
      pw::async2::TimeProvider<pw::chrono::SystemClock>& time)
      : time_(time) {}

 private:
  pw::async2::Poll<> DoPend(pw::async2::Context& cx) override {
    // Create the deadline once, so that receiving a message doesn't reset it.
    if (!deadline_.is_pendable()) {
      deadline_ = time_.WaitFor(100ms);
    }

    while (true) {
      // Re-arm only the futures that completed. The others are still pending.
      if (!message_.is_pendable()) {
        message_ = ReceiveMessage();
      }

      PW_SELECT(auto results, cx, message_, deadline_);

      // More than one future may have completed, so check each result.
      if (results.has_value<0>()) {
        count_ += 1;
      }
      if (results.has_value<1>()) {
        PW_LOG_INFO("Received %d messages before the deadline", count_);
        return pw::async2::Ready();
      }
    }
  }

  pw::async2::TimeProvider<pw::chrono::SystemClock>& time_;
  pw::async2::TimeFuture<pw::chrono::SystemClock> deadline_;
  ValueFuture<int> message_;
  int count_ = 0;
};
// DOCSTAG: [pw_async2-examples-futures-pw-select-task]

// DOCSTAG: [pw_async2-examples-futures-pw-select-coro]
pw::async2::Coro<int> CountMessages(
    pw::async2::CoroContext,
    pw::async2::TimeProvider<pw::chrono::SystemClock>& time) {
  // Create the deadline once, so that receiving a message doesn't reset it.
  auto deadline = time.WaitFor(100ms);
  ValueFuture<int> message = ReceiveMessage();
  int count = 0;

  while (true) {
    PW_CO_SELECT(auto results, message, deadline);

    // More than one future may have completed, so check each result.
    if (results.has_value<0>()) {
      count += 1;
      message = ReceiveMessage();  // Re-arm only the future that completed.
    }
    if (results.has_value<1>()) {
      PW_LOG_INFO("Received %d messages before the deadline", count);
      co_return count;
    }
  }
}
// DOCSTAG: [pw_async2-examples-futures-pw-select-coro]

class IntValueProvider {
 public:
  ValueFuture<int> Get();
};

class ValueProvider {
 public:
  ValueFuture<int> Get();
};

void TimeoutExamples(ValueProvider& value_provider,
                     IntValueProvider& int_value_provider) {
  // DOCSTAG: [pw_async2-examples-futures-timeout]
  // Obtain a basic ValueFuture<T> or similar from some provider.
  auto value_future = value_provider.Get();
  // Construct the composite future, which will either resolve
  // to a `T`, or timeout after 15ms using the system clock.
  auto future_with_timeout_ex1 = Timeout(std::move(value_future), 15ms);

  // You can also construct one this way.
  auto future_with_timeout_ex2 = Timeout(value_provider.Get(), 15ms);

  // For a sentinel with a simple constant:
  auto future_with_timeout_ex3 = TimeoutOr(int_value_provider.Get(), 15ms, -1);

  // To use a function to obtain a sentinel value:
  auto future_with_timeout_ex4 =
      TimeoutOr(int_value_provider.Get(), 15ms, []() { return -1; });
  // DOCSTAG: [pw_async2-examples-futures-timeout]
}

ValueFuture<int> NumberGenerator::GetNextNumber() {
  return ValueFuture<int>::Resolved(42);
}

}  // namespace

ValueFuture<pw::Status> DoWork(int id) {
  if (id == 2) {
    return ValueFuture<pw::Status>::Resolved(pw::Status::Unknown());
  }
  return ValueFuture<pw::Status>::Resolved(pw::OkStatus());
}
ValueFuture<int> DoOtherWork() {
  static pw::async2::ValueProvider<int> _provider;
  if (!_provider.has_future()) {
    return _provider.Get();
  }
  return _provider.TryGet().value_or(ValueFuture<int>());
}
ValueFuture<int> DoWork() { return ValueFuture<int>::Resolved(100); }

namespace {

ValueFuture<int> IntValueProvider::Get() {
  return ValueFuture<int>::Resolved(0);
}
ValueFuture<int> ValueProvider::Get() { return ValueFuture<int>::Resolved(0); }
ValueFuture<int> ReceiveMessage() {
  // No messages arrive in these examples, so the deadline always expires.
  static pw::async2::ValueProvider<int> provider;
  return provider.Get();
}

TEST(Futures, MyTask) {
  pw::async2::DispatcherForTest dispatcher;
  MyTask task;
  dispatcher.Post(task);
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, MyCoroutineFunction) {
  pw::allocator::test::AllocatorForTest<512> allocator;
  pw::async2::DispatcherForTest dispatcher;
  NumberGenerator generator;
  auto task =
      dispatcher.Post(allocator, MyCoroutineFunction(allocator, generator));
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, JoinTask) {
  pw::async2::DispatcherForTest dispatcher;
  JoinTask task;
  dispatcher.Post(task);
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, JoinExample) {
  pw::allocator::test::AllocatorForTest<1024> allocator;
  pw::async2::DispatcherForTest dispatcher;
  auto task = dispatcher.Post(allocator, JoinExample(allocator));
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, SelectTask) {
  pw::async2::DispatcherForTest dispatcher;
  SelectTask task;
  dispatcher.Post(task);
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, SelectExample) {
  pw::allocator::test::AllocatorForTest<1024> allocator;
  pw::async2::DispatcherForTest dispatcher;
  auto task = dispatcher.Post(allocator, SelectExample(allocator));
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, MessageCounterTask) {
  pw::async2::SimulatedTimeProvider<pw::chrono::SystemClock> time;
  pw::async2::DispatcherForTest dispatcher;
  MessageCounterTask task(time);
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_TRUE(time.AdvanceUntilNextExpiration());
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, CountMessages) {
  pw::allocator::test::AllocatorForTest<1024> allocator;
  pw::async2::SimulatedTimeProvider<pw::chrono::SystemClock> time;
  pw::async2::DispatcherForTest dispatcher;
  auto task = dispatcher.Post(allocator, CountMessages(allocator, time));
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_TRUE(time.AdvanceUntilNextExpiration());
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

TEST(Futures, TimeoutExamples) {
  ValueProvider value_provider;
  IntValueProvider int_value_provider;
  TimeoutExamples(value_provider, int_value_provider);
}

TEST(Futures, ConcurrentOperationsTask) {
  pw::async2::DispatcherForTest dispatcher;
  ConcurrentOperationsTask task;
  dispatcher.Post(task);
  EXPECT_FALSE(dispatcher.RunUntilStalled());
}

// DOCSTAG: [pw_async2-value-future-button]
class Button {
 public:
  // Returns a future that resolves when the button is next pressed or released.
  pw::async2::VoidFuture WaitForPress() { return pressed_.Get(); }
  pw::async2::VoidFuture WaitForRelease() { return released_.Get(); }

  // Called from the button's interrupt handler.
  void HandlePressInterrupt() { pressed_.Resolve(); }
  void HandleReleaseInterrupt() { released_.Resolve(); }

 private:
  pw::async2::BroadcastValueProvider<void> pressed_;
  pw::async2::BroadcastValueProvider<void> released_;
};
// DOCSTAG: [pw_async2-value-future-button]

// DOCSTAG: [pw_async2-future-click]
// Waits for a button to be pressed, then released. Call WaitForClick() to
// create one.
//
// This future can miss a release that quickly follows a press. Button does not
// remember releases, so a future from WaitForRelease() only resolves for a
// release that happens after the call. This future makes that call when its
// task runs after a press. If the button is released before the task runs,
// this future waits for the next release.
class ClickFuture {
 public:
  using value_type = void;

  // Futures must be default constructible. This future is empty.
  ClickFuture() = default;

  // Moving a future must leave the moved-from future empty. The default move
  // operations do that here, because a moved-from FutureState is empty.
  ClickFuture(ClickFuture&&) = default;
  ClickFuture& operator=(ClickFuture&&) = default;

  bool is_pendable() const { return state_.is_pendable(); }
  bool is_complete() const { return state_.is_complete(); }

  pw::async2::Poll<> Pend(pw::async2::Context& cx) {
    PW_ASSERT(is_pendable());
    if (!pressed_) {
      if (!future_.is_pendable()) {
        future_ = button_->WaitForPress();
      }
      PW_AWAIT(future_, cx);
      pressed_ = true;
    }
    // Continue to the next step without returning Pending(), so that the next
    // future is pended and can wake the task.
    if (!future_.is_pendable()) {
      future_ = button_->WaitForRelease();
    }
    PW_AWAIT(future_, cx);
    state_.MarkComplete();
    return pw::async2::Ready();
  }

 private:
  friend ClickFuture WaitForClick(Button& button);

  // Creates a pendable future. This does not start any work. The work happens
  // in Pend().
  explicit ClickFuture(Button& button)
      : button_(&button), state_(pw::async2::FutureState::kPending) {}

  Button* button_ = nullptr;
  bool pressed_ = false;
  pw::async2::VoidFuture future_;
  pw::async2::FutureState state_;
};

static_assert(pw::async2::Future<ClickFuture>);

// Returns a future that completes when the button is pressed, then released.
ClickFuture WaitForClick(Button& button) { return ClickFuture(button); }
// DOCSTAG: [pw_async2-future-click]

// DOCSTAG: [pw_async2-coro-generator]
pw::async2::Generator<int> Counter(pw::async2::CoroContext, int count) {
  for (int i = 0; i < count; ++i) {
    co_yield i;
  }
}

pw::async2::Coro<pw::Result<int>> SumCounter(pw::async2::CoroContext cx,
                                             int count) {
  pw::async2::Generator<int> counter = Counter(cx, count);
  // A generator is not ok() if allocating its coroutine frame failed. Without
  // this check, Next() would return std::nullopt and the sum would be 0.
  if (!counter.ok()) {
    co_return pw::Status::ResourceExhausted();
  }
  int sum = 0;
  while (std::optional<int> value = co_await counter.Next()) {
    sum += *value;
  }
  co_return sum;
}
// DOCSTAG: [pw_async2-coro-generator]

TEST(Futures, ClickFuture) {
  Button button;
  ClickFuture click = WaitForClick(button);
  pw::async2::DispatcherForTest dispatcher;

  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(click), pw::async2::Pending());
  button.HandlePressInterrupt();
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(click), pw::async2::Pending());
  button.HandleReleaseInterrupt();
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(click), pw::async2::Ready());
  EXPECT_TRUE(click.is_complete());
}

TEST(Futures, ClickFutureMoveLeavesSourceEmpty) {
  Button button;
  ClickFuture click = WaitForClick(button);

  ClickFuture moved(std::move(click));
  EXPECT_TRUE(moved.is_pendable());
  EXPECT_FALSE(click.is_pendable());  // NOLINT(bugprone-use-after-move)
  EXPECT_FALSE(click.is_complete());  // NOLINT(bugprone-use-after-move)
}

TEST(Futures, SumCounterAddsGeneratedValues) {
  pw::allocator::test::AllocatorForTest<1024> allocator;
  pw::async2::DispatcherForTest dispatcher;
  pw::async2::FutureTask task(SumCounter(allocator, 4));
  dispatcher.Post(task);
  ASSERT_FALSE(dispatcher.RunUntilStalled());

  ASSERT_EQ(task.value().status(), pw::OkStatus());
  EXPECT_EQ(*task.value(), 6);
}

TEST(Futures, SumCounterReportsGeneratorAllocationFailure) {
  pw::allocator::test::AllocatorForTest<1024> allocator;
  pw::async2::DispatcherForTest dispatcher;
  pw::async2::FutureTask task(SumCounter(allocator, 4));
  allocator.Exhaust();  // SumCounter cannot allocate the Counter generator.
  dispatcher.Post(task);
  ASSERT_FALSE(dispatcher.RunUntilStalled());

  EXPECT_EQ(task.value().status(), pw::Status::ResourceExhausted());
}

}  // namespace

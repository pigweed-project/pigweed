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

#include "pw_async2/future_task.h"

#include <optional>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_async2/value_future.h"
#include "pw_async2_private/in_place_test_util.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::async2::DispatcherForTest;
using pw::async2::FutureTask;
using pw::async2::Pending;
using pw::async2::Poll;
using pw::async2::Ready;
using pw::async2::ReturnValuePolicy;
using pw::async2::ValueFuture;
using pw::async2::ValueProvider;
using pw::async2::VoidFuture;
using pw::async2::test::InnerInPlaceFuture;
using pw::async2::test::MoveCounters;
using pw::async2::test::MoveCountingFuture;

TEST(FutureTask, ReadyFuture) {
  DispatcherForTest dispatcher;

  FutureTask<ValueFuture<bool>> task(ValueFuture<bool>::Resolved(true));
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.IsRegistered());
  EXPECT_TRUE(task.Wait());
}

TEST(FutureTask, PendingFuture) {
  DispatcherForTest dispatcher;

  ValueProvider<const char*> provider;
  FutureTask<ValueFuture<const char*>> task(provider.Get());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(task.IsRegistered());

  provider.Resolve("O_o");
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.IsRegistered());
  EXPECT_STREQ(task.Wait(), "O_o");
}

class MoveOnlyInt {
 public:
  MoveOnlyInt(int value) : value_(value) {}

  MoveOnlyInt(const MoveOnlyInt&) = delete;
  MoveOnlyInt& operator=(const MoveOnlyInt&) = delete;

  MoveOnlyInt(MoveOnlyInt&&) = default;
  MoveOnlyInt& operator=(MoveOnlyInt&&) = default;

  operator int() const { return value_; }

 private:
  int value_;
};

TEST(FutureTask, Wait) {
  DispatcherForTest dispatcher;

  ValueProvider<MoveOnlyInt> provider;

  FutureTask task(provider.Get());
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  provider.Resolve(456);
  dispatcher.RunUntilStalled();

  EXPECT_EQ(task.TakePoll().value(), 456);

  EXPECT_EQ(task.Wait(), 456);
}

TEST(FutureTask, MoveFuture) {
  DispatcherForTest dispatcher;

  ValueProvider<int> provider;

  ValueFuture<int> future = provider.Get();

  FutureTask task(std::move(future));
  dispatcher.Post(task);
  provider.Resolve(-100);
  dispatcher.RunUntilStalled();
  EXPECT_EQ(task.TakePoll().value(), -100);
}

TEST(FutureTask, VoidFuture) {
  DispatcherForTest dispatcher;

  ValueProvider<void> provider;

  FutureTask<VoidFuture> task(provider.Get());
  dispatcher.Post(task);

  provider.Resolve();
  dispatcher.RunUntilStalled();

  task.BlockingJoin();
}

TEST(FutureTask, Reference) {
  DispatcherForTest dispatcher;

  ValueProvider<int> provider;
  ValueFuture<int> future(provider.Get());

  FutureTask task(future);
  static_assert(std::is_same_v<FutureTask<ValueFuture<int>&>, decltype(task)>,
                "Deduces a reference to a future");

  dispatcher.Post(task);

  provider.Resolve(404);
  dispatcher.RunUntilStalled();

  EXPECT_EQ(task.Wait(), 404);
}

TEST(FutureTask, ReferenceTakePoll) {
  DispatcherForTest dispatcher;

  ValueProvider<int> provider;
  ValueFuture<int> future(provider.Get());

  FutureTask<ValueFuture<int>&> task(future);

  EXPECT_EQ(task.TakePoll(), Pending());

  dispatcher.Post(task);

  provider.Resolve(500);
  dispatcher.RunUntilStalled();

  EXPECT_EQ(task.TakePoll(), Ready(500));
}

TEST(FutureTask, DiscardReturnValue) {
  DispatcherForTest dispatcher;

  ValueProvider<int> provider;
  FutureTask<ValueFuture<int>, ReturnValuePolicy::kDiscard> task(
      provider.Get());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(task.IsRegistered());

  provider.Resolve(123);
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.IsRegistered());
}

TEST(FutureTask, HasValue) {
  DispatcherForTest dispatcher;

  ValueProvider<int> provider;
  FutureTask task(provider.Get());

  EXPECT_FALSE(task.has_value());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.has_value());

  provider.Resolve(42);
  dispatcher.RunUntilStalled();

  EXPECT_TRUE(task.has_value());
  EXPECT_EQ(task.value(), 42);
}

TEST(FutureTask, VoidFutureKeepPolicy) {
  DispatcherForTest dispatcher;

  ValueProvider<void> provider;
  FutureTask<VoidFuture, ReturnValuePolicy::kKeep> task(provider.Get());

  EXPECT_EQ(task.TakePoll(), Pending());

  dispatcher.Post(task);
  provider.Resolve();
  dispatcher.RunUntilStalled();

  EXPECT_EQ(task.TakePoll(), Ready());
}

TEST(FutureTask, TypeTraits) {
  static_assert(std::is_default_constructible_v<FutureTask<ValueFuture<int>>>);
  static_assert(std::is_default_constructible_v<FutureTask<VoidFuture>>);
  static_assert(
      !std::is_default_constructible_v<FutureTask<ValueFuture<int>&>>);
  static_assert(!std::is_default_constructible_v<FutureTask<VoidFuture&>>);

  static_assert(!std::is_copy_constructible_v<FutureTask<ValueFuture<int>>>);
  static_assert(!std::is_copy_assignable_v<FutureTask<ValueFuture<int>>>);
  static_assert(!std::is_move_constructible_v<FutureTask<ValueFuture<int>>>);
  static_assert(!std::is_move_assignable_v<FutureTask<ValueFuture<int>>>);

  static_assert(
      std::is_assignable_v<FutureTask<ValueFuture<int>>&, ValueFuture<int>>);
  static_assert(std::is_assignable_v<FutureTask<VoidFuture>&, VoidFuture>);
  static_assert(
      !std::is_assignable_v<FutureTask<ValueFuture<int>&>&, ValueFuture<int>>);
  static_assert(!std::is_assignable_v<FutureTask<VoidFuture&>&, VoidFuture>);
}

TEST(FutureTask, DefaultConstructedStateAndCrash) {
  FutureTask<ValueFuture<int>> task;
  EXPECT_FALSE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
  EXPECT_FALSE(task.has_value());

  FutureTask<VoidFuture> void_task;
  EXPECT_FALSE(void_task.is_pendable());
  EXPECT_FALSE(void_task.is_complete());

  DispatcherForTest dispatcher;
  dispatcher.Post(task);
  EXPECT_DEATH_IF_SUPPORTED(dispatcher.RunUntilStalled(), "");
  task.Deregister();
}

TEST(FutureTask, IsPendableAndIsComplete) {
  DispatcherForTest dispatcher;
  ValueProvider<int> provider;

  FutureTask<ValueFuture<int>> task(provider.Get());
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());

  provider.Resolve(77);
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(task.is_pendable());
  EXPECT_TRUE(task.is_complete());
  EXPECT_EQ(task.value(), 77);
}

TEST(FutureTask, IsPendableAndIsCompleteDiscard) {
  DispatcherForTest dispatcher;
  ValueProvider<void> provider;

  FutureTask<VoidFuture> task(provider.Get());
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());

  provider.Resolve();
  dispatcher.RunUntilStalled();
  EXPECT_FALSE(task.is_pendable());
  EXPECT_TRUE(task.is_complete());
}

TEST(FutureTask, AssignFutureAndReuse) {
  DispatcherForTest dispatcher;
  ValueProvider<int> provider;

  FutureTask<ValueFuture<int>> task;
  EXPECT_FALSE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
  EXPECT_FALSE(task.has_value());

  task = provider.Get();
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
  EXPECT_FALSE(task.has_value());

  dispatcher.Post(task);
  provider.Resolve(10);
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.is_pendable());
  EXPECT_TRUE(task.is_complete());
  EXPECT_TRUE(task.has_value());
  EXPECT_EQ(task.value(), 10);

  // Assign a new future after completion and run again.
  task = provider.Get();
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
  EXPECT_FALSE(task.has_value());

  dispatcher.Post(task);
  provider.Resolve(20);
  dispatcher.RunUntilStalled();

  EXPECT_FALSE(task.is_pendable());
  EXPECT_TRUE(task.is_complete());
  EXPECT_TRUE(task.has_value());
  EXPECT_EQ(task.value(), 20);

  // Reset to a default-constructed future.
  task.reset();
  EXPECT_FALSE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
  EXPECT_FALSE(task.has_value());
}

TEST(FutureTask, AssignFutureAfterDeregister) {
  DispatcherForTest dispatcher;
  ValueProvider<int> provider1;
  ValueProvider<int> provider2;

  FutureTask<ValueFuture<int>> task(provider1.Get());
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(task.IsRegistered());
  EXPECT_TRUE(provider1.has_future());

  task.Deregister();
  EXPECT_FALSE(task.IsRegistered());

  task = provider2.Get();
  EXPECT_FALSE(provider1.has_future());
  EXPECT_TRUE(provider2.has_future());

  dispatcher.Post(task);
  provider2.Resolve(99);
  dispatcher.RunUntilStalled();

  EXPECT_EQ(task.Wait(), 99);
}

TEST(FutureTask, ResetCancelsPendingFuture) {
  DispatcherForTest dispatcher;
  ValueProvider<int> provider;

  FutureTask<ValueFuture<int>> task(provider.Get());
  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(provider.has_future());

  task.Deregister();
  task.reset();
  EXPECT_FALSE(provider.has_future());
  EXPECT_FALSE(task.is_pendable());

  task = provider.Get();
  dispatcher.Post(task);
  provider.Resolve(55);
  dispatcher.RunUntilStalled();
  EXPECT_EQ(task.Wait(), 55);
}

TEST(FutureTask, AssignFutureDiscardPolicy) {
  DispatcherForTest dispatcher;
  ValueProvider<void> provider;

  FutureTask<VoidFuture> task;
  EXPECT_FALSE(task.is_pendable());

  task = provider.Get();
  EXPECT_TRUE(task.is_pendable());

  dispatcher.Post(task);
  provider.Resolve();
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(task.is_complete());

  task.emplace_future(provider.Get());
  EXPECT_TRUE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());

  dispatcher.Post(task);
  provider.Resolve();
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(task.is_complete());

  task.reset();
  EXPECT_FALSE(task.is_pendable());
  EXPECT_FALSE(task.is_complete());
}

class CustomSumFuture {
 public:
  using value_type = int;

  constexpr CustomSumFuture() = default;
  constexpr CustomSumFuture(int a, int b)
      : sum_(a + b), state_(pw::async2::FutureState::kReadyForCompletion) {}

  CustomSumFuture(CustomSumFuture&&) = default;
  CustomSumFuture& operator=(CustomSumFuture&&) = default;

  bool is_pendable() const { return state_.is_pendable(); }
  bool is_complete() const { return state_.is_complete(); }

  Poll<int> Pend(pw::async2::Context&) {
    PW_ASSERT(is_pendable());
    state_.MarkComplete();
    return Ready(sum_);
  }

 private:
  int sum_ = 0;
  pw::async2::FutureState state_;
};

static_assert(pw::async2::Future<CustomSumFuture>);

TEST(FutureTask, EmplaceFutureInPlaceKeep) {
  DispatcherForTest dispatcher;

  FutureTask<CustomSumFuture> task;
  EXPECT_FALSE(task.is_pendable());

  task.emplace_future(15, 27);
  EXPECT_TRUE(task.is_pendable());

  dispatcher.Post(task);
  dispatcher.RunUntilStalled();
  EXPECT_EQ(task.Wait(), 42);

  task.reset();
  EXPECT_FALSE(task.is_pendable());
  EXPECT_FALSE(task.has_value());
}

TEST(FutureTask, EmplaceFutureInPlaceDiscard) {
  DispatcherForTest dispatcher;

  FutureTask<CustomSumFuture, ReturnValuePolicy::kDiscard> discard_task;
  discard_task.emplace_future(3, 4);
  EXPECT_TRUE(discard_task.is_pendable());
  dispatcher.Post(discard_task);
  dispatcher.RunUntilStalled();
  EXPECT_TRUE(discard_task.is_complete());
}

TEST(FutureTask, InPlaceFactoryKeepExplicitTypeZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<MoveCountingFuture<int>> task(
        std::in_place, [&] { return MoveCountingFuture<int>(counters, 42); });
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 42);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, InPlaceFactoryKeepCtadZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask task(std::in_place,
                    [&] { return MoveCountingFuture<int>(counters, 99); });
    static_assert(
        std::is_same_v<decltype(task), FutureTask<MoveCountingFuture<int>>>);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 99);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, InPlaceFactoryKeepCtadPrvalueTagZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask task(std::in_place_t{},
                    [&] { return MoveCountingFuture<int>(counters, 101); });
    static_assert(
        std::is_same_v<decltype(task), FutureTask<MoveCountingFuture<int>>>);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 101);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, InPlaceFactoryVoidCtadZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask task(std::in_place,
                    [&] { return MoveCountingFuture<void>(counters, 0); });
    static_assert(
        std::is_same_v<
            decltype(task),
            FutureTask<MoveCountingFuture<void>, ReturnValuePolicy::kDiscard>>);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, InPlaceFactoryDiscardExplicitTypeZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<MoveCountingFuture<int>, ReturnValuePolicy::kDiscard> task(
        std::in_place, [&] { return MoveCountingFuture<int>(counters, 7); });
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, EmplaceFutureKeepZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<MoveCountingFuture<int>> task;
    task.emplace_future(counters, 10);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 10);
    EXPECT_EQ(counters.moved, 0);

    task.emplace_future(std::in_place,
                        [&] { return MoveCountingFuture<int>(counters, 20); });
    EXPECT_EQ(counters.constructed, 2);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
    EXPECT_FALSE(task.has_value());
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 20);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 2);
}

TEST(FutureTask, EmplaceFutureDiscardZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<MoveCountingFuture<void>> task;
    task.emplace_future(counters, 0);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(counters.moved, 0);

    task.emplace_future(std::in_place,
                        [&] { return MoveCountingFuture<void>(counters, 0); });
    EXPECT_EQ(counters.constructed, 2);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(counters.moved, 0);

    task.reset();
    EXPECT_FALSE(task.is_pendable());
    EXPECT_EQ(counters.destroyed, 2);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 2);
}

TEST(FutureTask, ConstructForwardsInnerInPlaceArgsZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<InnerInPlaceFuture> task(std::in_place, counters, 12);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 12);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, EmplaceFutureForwardsInnerInPlaceArgsZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<InnerInPlaceFuture> task;
    task.emplace_future(std::in_place, counters, 34);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 34);
    EXPECT_EQ(counters.moved, 0);

    task.reset();
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

TEST(FutureTask, EmplaceFutureForwardsInnerInPlaceFactoryZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  {
    FutureTask<InnerInPlaceFuture> task;
    task.emplace_future(std::in_place, [&] {
      return InnerInPlaceFuture(std::in_place, counters, 56);
    });
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 56);
    EXPECT_EQ(counters.moved, 0);

    task.reset();
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 1);
}

#if PW_NC_TEST(FutureTaskRejectsNonFuture)
PW_NC_EXPECT("FutureTask requires a Future type");
void ShouldRejectNonFuture() { [[maybe_unused]] FutureTask<int> task; }
#elif PW_NC_TEST(FutureTaskInPlaceRejectsNonCallable)
PW_NC_EXPECT("zero-argument factory callable");
void ShouldRejectNonCallable() {
  [[maybe_unused]] FutureTask task(std::in_place, 42);
}
#elif PW_NC_TEST(FutureTaskInPlaceRejectsNonFutureReturn)
PW_NC_EXPECT("FutureTask requires a Future type");
void ShouldRejectNonFutureReturn() {
  [[maybe_unused]] FutureTask task(std::in_place, [] { return 42; });
}
#elif PW_NC_TEST(FutureTaskInPlaceRejectsReferenceReturn)
PW_NC_EXPECT("factories must return a Future by value");
void ShouldRejectReferenceReturn(ValueFuture<int>& future) {
  [[maybe_unused]] FutureTask task(
      std::in_place, [&]() -> ValueFuture<int>& { return future; });
}
#elif PW_NC_TEST(FutureTaskInPlaceRejectsConstFutureReturn)
PW_NC_EXPECT("Futures in FutureTask must not be const");
void ShouldRejectConstFutureReturn() {
  [[maybe_unused]] FutureTask task(
      std::in_place, []() -> const ValueFuture<int> { return {}; });
}
#elif PW_NC_TEST(FutureTaskRejectsVoid)
PW_NC_EXPECT("FutureTask requires a Future type");
void ShouldRejectVoid() { [[maybe_unused]] FutureTask<void> task; }
#elif PW_NC_TEST(FutureTaskRejectsVoidDiscard)
PW_NC_EXPECT("FutureTask requires a Future type");
void ShouldRejectVoidDiscard() {
  [[maybe_unused]] FutureTask<void, ReturnValuePolicy::kDiscard> task;
}
#elif PW_NC_TEST(FutureTaskRejectsFunctionType)
PW_NC_EXPECT("FutureTask requires a Future type");
void ShouldRejectFunctionType() { [[maybe_unused]] FutureTask<int()> task; }
#elif PW_NC_TEST(FutureTaskRejectsRvalueReferenceKeep)
PW_NC_EXPECT("Futures in FutureTask must not be rvalue references");
void ShouldRejectRvalueReferenceKeep() {
  [[maybe_unused]] FutureTask<ValueFuture<int>&&> task(ValueFuture<int>{});
}
#elif PW_NC_TEST(FutureTaskRejectsRvalueReferenceDiscard)
PW_NC_EXPECT("Futures in FutureTask must not be rvalue references");
void ShouldRejectRvalueReferenceDiscard() {
  [[maybe_unused]] FutureTask<VoidFuture&&> task(VoidFuture{});
}
#elif PW_NC_TEST(FutureTaskInPlaceRejectsRvalueReference)
PW_NC_EXPECT("Futures in FutureTask must not be rvalue references");
void ShouldRejectInPlaceRvalueReference() {
  [[maybe_unused]] FutureTask<ValueFuture<int>&&> task(
      std::in_place, [] { return ValueFuture<int>{}; });
}
#endif  // PW_NC_TEST

template <typename T>
class ExpectedFutureTaskKeepLayout : public pw::async2::Task {
 public:
  explicit ExpectedFutureTaskKeepLayout(T future)
      : future_(std::forward<T>(future)), output_(Pending()) {}

 private:
  Poll<> DoPend(pw::async2::Context&) override { return Pending(); }
  T future_;
  Poll<typename std::remove_reference_t<T>::value_type> output_;
};

template <typename T>
class ExpectedFutureTaskDiscardLayout : public pw::async2::Task {
 public:
  explicit ExpectedFutureTaskDiscardLayout(T future)
      : future_(std::forward<T>(future)) {}

 private:
  Poll<> DoPend(pw::async2::Context&) override { return Pending(); }
  T future_;
};

static_assert(sizeof(FutureTask<ValueFuture<int>>) ==
              sizeof(ExpectedFutureTaskKeepLayout<ValueFuture<int>>));
static_assert(alignof(FutureTask<ValueFuture<int>>) ==
              alignof(ExpectedFutureTaskKeepLayout<ValueFuture<int>>));
static_assert(
    sizeof(FutureTask<ValueFuture<int>, ReturnValuePolicy::kDiscard>) ==
    sizeof(ExpectedFutureTaskDiscardLayout<ValueFuture<int>>));
static_assert(
    alignof(FutureTask<ValueFuture<int>, ReturnValuePolicy::kDiscard>) ==
    alignof(ExpectedFutureTaskDiscardLayout<ValueFuture<int>>));
static_assert(sizeof(FutureTask<ValueFuture<int>&>) ==
              sizeof(ExpectedFutureTaskKeepLayout<ValueFuture<int>&>));
static_assert(alignof(FutureTask<ValueFuture<int>&>) ==
              alignof(ExpectedFutureTaskKeepLayout<ValueFuture<int>&>));

class ConstAndRefMemberFuture {
 public:
  using value_type = int;

  ConstAndRefMemberFuture() = default;

  ConstAndRefMemberFuture(int constant,
                          int& target,
                          MoveCounters* counters = nullptr)
      : constant_(constant),
        target_(target),
        counters_(counters),
        state_(pw::async2::FutureState::kReadyForCompletion) {
    if (counters_ != nullptr) {
      ++counters_->constructed;
    }
  }

  ConstAndRefMemberFuture(const ConstAndRefMemberFuture&) = delete;
  ConstAndRefMemberFuture& operator=(const ConstAndRefMemberFuture&) = delete;

  ConstAndRefMemberFuture(ConstAndRefMemberFuture&& other) noexcept
      : constant_(other.constant_),
        target_(other.target_),
        counters_(std::exchange(other.counters_, nullptr)),
        state_(std::move(other.state_)) {
    if (counters_ != nullptr) {
      ++counters_->moved;
    }
  }

  ConstAndRefMemberFuture& operator=(ConstAndRefMemberFuture&& other) noexcept {
    // Defined solely to satisfy `pw::async2::Future` movability; tests replace
    // instances in place without rebinding `constant_` or `target_`.
    if (this != &other) {
      Destroy();
      counters_ = std::exchange(other.counters_, nullptr);
      state_ = std::move(other.state_);
      if (counters_ != nullptr) {
        ++counters_->moved;
      }
    }
    return *this;
  }

  ~ConstAndRefMemberFuture() { Destroy(); }

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }
  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  Poll<int> Pend(pw::async2::Context&) {
    PW_ASSERT(is_pendable());
    target_ += constant_;
    state_.MarkComplete();
    return Ready(constant_ * 100 + target_);
  }

 private:
  void Destroy() {
    if (counters_ != nullptr) {
      ++counters_->destroyed;
      counters_ = nullptr;
    }
  }

  inline static int kEmptyTarget = 0;

  const int constant_ = 0;
  int& target_ = kEmptyTarget;
  MoveCounters* counters_ = nullptr;
  pw::async2::FutureState state_;
};

static_assert(pw::async2::Future<ConstAndRefMemberFuture>);

TEST(FutureTask, EmplaceAndResetConstAndRefMemberFutureKeep) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  int first = 10;
  int second = 20;
  int third = 30;
  {
    FutureTask<ConstAndRefMemberFuture> task(1, first, &counters);
    EXPECT_EQ(counters.constructed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 111);
    EXPECT_EQ(first, 11);

    task.emplace_future(2, second, &counters);
    EXPECT_EQ(counters.constructed, 2);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 222);
    EXPECT_EQ(first, 11);
    EXPECT_EQ(second, 22);

    task.emplace_future(std::in_place, [&] {
      return ConstAndRefMemberFuture(3, third, &counters);
    });
    EXPECT_EQ(counters.constructed, 3);
    EXPECT_EQ(counters.destroyed, 2);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_EQ(task.Wait(), 333);
    EXPECT_EQ(first, 11);
    EXPECT_EQ(second, 22);
    EXPECT_EQ(third, 33);

    task.reset();
    EXPECT_FALSE(task.is_pendable());
    EXPECT_FALSE(task.is_complete());
    EXPECT_FALSE(task.has_value());
    EXPECT_EQ(counters.destroyed, 3);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 3);
}

TEST(FutureTask, EmplaceAndResetConstAndRefMemberFutureDiscard) {
  DispatcherForTest dispatcher;
  MoveCounters counters;
  int first = 10;
  int second = 20;
  int third = 30;
  {
    FutureTask<ConstAndRefMemberFuture, ReturnValuePolicy::kDiscard> task(
        1, first, &counters);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(first, 11);

    task.emplace_future(2, second, &counters);
    EXPECT_EQ(counters.constructed, 2);
    EXPECT_EQ(counters.destroyed, 1);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(second, 22);

    task.emplace_future(std::in_place, [&] {
      return ConstAndRefMemberFuture(3, third, &counters);
    });
    EXPECT_EQ(counters.constructed, 3);
    EXPECT_EQ(counters.destroyed, 2);
    EXPECT_EQ(counters.moved, 0);
    dispatcher.Post(task);
    dispatcher.RunToCompletion();
    EXPECT_TRUE(task.is_complete());
    EXPECT_EQ(third, 33);

    task.reset();
    EXPECT_FALSE(task.is_pendable());
    EXPECT_FALSE(task.is_complete());
    EXPECT_EQ(counters.destroyed, 3);
    EXPECT_EQ(counters.moved, 0);
  }
  EXPECT_EQ(counters.destroyed, 3);
}

}  // namespace

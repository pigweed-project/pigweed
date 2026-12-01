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

#include "pw_async2/join.h"

#include <optional>
#include <type_traits>
#include <utility>

#include "pw_async2/context.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/value_future.h"
#include "pw_async2_private/in_place_test_util.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_unit_test/constexpr.h"
#include "pw_unit_test/framework.h"

namespace {

using ::pw::async2::BroadcastValueProvider;
using ::pw::async2::DispatcherForTest;
using ::pw::async2::Join;
using ::pw::async2::JoinFuture;
using ::pw::async2::Pending;
using ::pw::async2::Poll;
using ::pw::async2::test::MoveCounters;
using ::pw::async2::test::MoveCountingFuture;

static_assert(
    pw::async2::Future<pw::async2::JoinFuture<pw::async2::VoidFuture,
                                              pw::async2::ValueFuture<int>>>);

TEST(JoinFuture, DefaultConstructible) {
  pw::async2::JoinFuture<pw::async2::VoidFuture, pw::async2::ValueFuture<int>>
      default_constructed;
  EXPECT_FALSE(default_constructed.is_pendable());
  EXPECT_FALSE(default_constructed.is_complete());
}

TEST(JoinFuture, ReturnsReadyWhenAllFuturesAreReady) {
  DispatcherForTest dispatcher;

  BroadcastValueProvider<int> int_provider;
  BroadcastValueProvider<char> char_provider;

  auto future = Join(int_provider.Get(), char_provider.Get());
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(future), Pending());
  int_provider.Resolve(43);
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(future), Pending());
  char_provider.Resolve('d');
  auto&& result = dispatcher.RunInTaskUntilStalled(future);
  ASSERT_TRUE(result.IsReady());
  auto&& [i, c] = *result;
  EXPECT_EQ(i, 43);
  EXPECT_EQ(c, 'd');
  EXPECT_TRUE(future.is_complete());
}

struct LiteralFuture {
  using value_type = int;
  constexpr LiteralFuture() = default;
  [[nodiscard]] constexpr bool is_pendable() const { return !complete; }
  [[nodiscard]] constexpr bool is_complete() const { return complete; }
  constexpr Poll<int> Pend(pw::async2::Context&) {
    complete = true;
    return pw::async2::Ready(1);
  }
  bool complete = false;
};

PW_CONSTEXPR_TEST(JoinFuture, InPlaceFactoryJoinConstexpr, {
  auto joined = Join(
      std::in_place,
      [] { return LiteralFuture{}; },
      [] { return LiteralFuture{}; });
  PW_TEST_EXPECT_TRUE(joined.is_pendable());
  PW_TEST_EXPECT_FALSE(joined.is_complete());
});

PW_CONSTEXPR_TEST(JoinFuture, InPlaceFactoryCtadConstexpr, {
  pw::async2::JoinFuture ctad(
      std::in_place,
      [] { return LiteralFuture{}; },
      [] { return LiteralFuture{}; });
  PW_TEST_EXPECT_TRUE(ctad.is_pendable());
  PW_TEST_EXPECT_FALSE(ctad.is_complete());
});

PW_CONSTEXPR_TEST(JoinFuture, InPlaceFactoryCtadPrvalueTagConstexpr, {
  pw::async2::JoinFuture prvalue_ctad(
      std::in_place_t{},
      [] { return LiteralFuture{}; },
      [] { return LiteralFuture{}; });
  PW_TEST_EXPECT_TRUE(prvalue_ctad.is_pendable());
  PW_TEST_EXPECT_FALSE(prvalue_ctad.is_complete());
});

PW_CONSTEXPR_TEST(JoinFuture, InPlaceFactorySingleElementConstexpr, {
  auto single = Join(std::in_place, [] { return LiteralFuture{}; });
  PW_TEST_EXPECT_TRUE(single.is_pendable());
  PW_TEST_EXPECT_FALSE(single.is_complete());
});

TEST(JoinFuture, InPlaceFactoryJoinZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters c1;
  MoveCounters c2;
  {
    auto future = Join(
        std::in_place,
        [&] { return MoveCountingFuture<int>(c1, 10, true); },
        [&] { return MoveCountingFuture<void>(c2, 0, true); });
    EXPECT_EQ(c1.constructed, 1);
    EXPECT_EQ(c1.moved, 0);
    EXPECT_EQ(c2.constructed, 1);
    EXPECT_EQ(c2.moved, 0);

    auto&& result = dispatcher.RunInTaskUntilStalled(future);
    ASSERT_TRUE(result.IsReady());
    EXPECT_EQ(std::get<0>(*result), 10);
    EXPECT_TRUE(future.is_complete());
    EXPECT_EQ(c1.moved, 0);
    EXPECT_EQ(c2.moved, 0);
  }
  EXPECT_EQ(c1.destroyed, 1);
  EXPECT_EQ(c2.destroyed, 1);
}

TEST(JoinFuture, InPlaceFactoryOptionalEmplaceZeroMoves) {
  DispatcherForTest dispatcher;
  MoveCounters c1;
  MoveCounters c2;
  {
    std::optional<pw::async2::JoinFuture<MoveCountingFuture<int>,
                                         MoveCountingFuture<int>>>
        opt;
    opt.emplace(
        std::in_place,
        [&] { return MoveCountingFuture<int>(c1, 21, true); },
        [&] { return MoveCountingFuture<int>(c2, 21, true); });
    EXPECT_EQ(c1.constructed, 1);
    EXPECT_EQ(c1.moved, 0);
    EXPECT_EQ(c2.constructed, 1);
    EXPECT_EQ(c2.moved, 0);

    auto&& result = dispatcher.RunInTaskUntilStalled(*opt);
    ASSERT_TRUE(result.IsReady());
    EXPECT_EQ(std::get<0>(*result) + std::get<1>(*result), 42);
    EXPECT_EQ(c1.moved, 0);
    EXPECT_EQ(c2.moved, 0);
  }
  EXPECT_EQ(c1.destroyed, 1);
  EXPECT_EQ(c2.destroyed, 1);
}

TEST(JoinFuture, InPlaceFactorySingleElementZeroMoves) {
  DispatcherForTest dispatcher;
  // Single-element Join(std::in_place, fn) exercises 1-arg std::tuple<T>
  // forwarding with InvokeConstruct.
  MoveCounters c1;
  {
    auto single =
        Join(std::in_place, [&] { return MoveCountingFuture<int>(c1, 73); });
    EXPECT_EQ(c1.constructed, 1);
    EXPECT_EQ(c1.moved, 0);

    auto&& result = dispatcher.RunInTaskUntilStalled(single);
    ASSERT_TRUE(result.IsReady());
    EXPECT_EQ(std::get<0>(*result), 73);
    EXPECT_TRUE(single.is_complete());
    EXPECT_EQ(c1.moved, 0);
  }
  EXPECT_EQ(c1.destroyed, 1);
}

#if PW_NC_TEST(ArgumentsToJoinMustBeFutures)
PW_NC_EXPECT("All arguments to Join must be Future types");
void ShouldAssert() {
  auto not_a_future = []() -> int { return 42; };
  auto future = ::pw::async2::Join(not_a_future());
}
#elif PW_NC_TEST(JoinInPlaceRejectsEmpty)
PW_NC_EXPECT("Cannot join an empty set of futures");
void ShouldAssertEmpty() {
  [[maybe_unused]] auto future = ::pw::async2::Join(std::in_place);
}
#elif PW_NC_TEST(JoinInPlaceRejectsNonCallable)
PW_NC_EXPECT("zero-argument factory callables");
void ShouldAssertNonCallable() {
  [[maybe_unused]] auto future = ::pw::async2::Join(std::in_place, 42);
}
#elif PW_NC_TEST(JoinInPlaceRejectsNonFutureReturn)
PW_NC_EXPECT("All factories passed to Join must return Future types");
void ShouldAssertNonFutureReturn() {
  [[maybe_unused]] auto future =
      ::pw::async2::Join(std::in_place, [] { return 42; });
}
#elif PW_NC_TEST(JoinRejectsLvalues)
PW_NC_EXPECT("Join takes ownership of its futures");
void ShouldAssertLvalue(pw::async2::ValueFuture<int>& lvalue_future) {
  [[maybe_unused]] auto future = ::pw::async2::Join(lvalue_future);
}
#elif PW_NC_TEST(JoinRejectsConstFutures)
PW_NC_EXPECT("Futures passed to Join must not be const");
void ShouldAssertConstFuture(
    const pw::async2::ValueFuture<int>&& const_future) {
  [[maybe_unused]] auto future = ::pw::async2::Join(std::move(const_future));
}
#elif PW_NC_TEST(JoinFutureRejectsNonFuture)
PW_NC_EXPECT("All types in JoinFuture must be Future types");
void ShouldAssertJoinFutureNonFuture() {
  [[maybe_unused]] JoinFuture<int> future;
}
#elif PW_NC_TEST(JoinInPlaceRejectsReferenceReturn)
PW_NC_EXPECT("factories must return futures by value");
void ShouldAssertReferenceReturn(pw::async2::ValueFuture<int>& lvalue_future) {
  [[maybe_unused]] auto future = ::pw::async2::Join(
      std::in_place,
      [&]() -> pw::async2::ValueFuture<int>& { return lvalue_future; });
}
#elif PW_NC_TEST(JoinInPlaceRejectsConstReturn)
PW_NC_EXPECT("Futures returned by Join factories must not be const");
void ShouldAssertConstReturn() {
  [[maybe_unused]] auto future = ::pw::async2::Join(
      std::in_place, []() -> const pw::async2::ValueFuture<int> { return {}; });
}
#endif  // PW_NC_TEST

}  // namespace

// Copyright 2023 The Pigweed Authors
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

#include "pw_async2/poll.h"

#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_async2/try.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_unit_test/framework.h"

namespace pw::async2 {
namespace {

static_assert(std::is_void_v<Poll<>::value_type>,
              "Default Poll<> type is void");

static_assert(std::is_same_v<Poll<Result<int>>, PollResult<int>>);
static_assert(std::is_same_v<Poll<std::optional<int>>, PollOptional<int>>);

class MoveOnly {
 public:
  MoveOnly() = delete;
  MoveOnly(int value) : value_(value) {}
  MoveOnly(const MoveOnly&) = delete;
  MoveOnly& operator=(const MoveOnly&) = delete;
  MoveOnly(MoveOnly&&) = default;
  MoveOnly& operator=(MoveOnly&&) = default;
  int value() const { return value_; }

 private:
  int value_;
};

struct Immovable {
 public:
  Immovable() = delete;
  Immovable(MoveOnly&& value) : value_(std::move(value)) {}
  Immovable(const Immovable&) = delete;
  Immovable& operator=(const Immovable&) = delete;
  Immovable(Immovable&&) = delete;
  Immovable& operator=(Immovable&&) = delete;
  int value() const { return value_.value(); }

 private:
  MoveOnly value_;
};

class Copyable {
 public:
  explicit Copyable(int value) : value_(value) {}

  Copyable(const Copyable& other)
      : value_(other.value_), moved_from_(other.moved_from_) {}

  Copyable& operator=(const Copyable& other) {
    value_ = other.value_;
    moved_from_ = other.moved_from_;
    constructed_by_move_ = false;
    return *this;
  }

  Copyable(Copyable&& other) noexcept
      : value_(other.value_),
        moved_from_(other.moved_from_),
        constructed_by_move_(true) {
    other.value_ = -1;
    other.moved_from_ = true;
  }

  Copyable& operator=(Copyable&& other) noexcept {
    value_ = other.value_;
    moved_from_ = other.moved_from_;
    constructed_by_move_ = true;
    other.value_ = -1;
    other.moved_from_ = true;
    return *this;
  }

  int value() const { return value_; }
  bool moved_from() const { return moved_from_; }
  bool constructed_by_move() const { return constructed_by_move_; }

 private:
  int value_;
  bool moved_from_ = false;
  bool constructed_by_move_ = false;
};

TEST(Poll, ConstructsReadyInPlace) {
  Poll<Immovable> mr(std::in_place, MoveOnly(5));
  EXPECT_TRUE(mr.IsReady());
  EXPECT_EQ(mr->value(), 5);
}

TEST(Poll, ConstructsReadyFromValueType) {
  Poll<MoveOnly> mr = MoveOnly(5);
  EXPECT_TRUE(mr.IsReady());
  EXPECT_EQ(mr->value(), 5);
}

TEST(Poll, ConstructsFromValueConvertibleToValueType) {
  Poll<Immovable> mr(MoveOnly(5));
  EXPECT_TRUE(mr.IsReady());
  EXPECT_EQ(mr->value(), 5);
}

TEST(Poll, ConstructsFromPollWithValueConvertibleToValueType) {
  Poll<MoveOnly> move_poll(MoveOnly(5));
  Poll<Immovable> no_move_poll(std::move(move_poll));
  EXPECT_TRUE(no_move_poll.IsReady());
  EXPECT_EQ(no_move_poll->value(), 5);
}

TEST(Poll, ConstructsPendingFromPendingType) {
  Poll<MoveOnly> mr(Pending());
  EXPECT_FALSE(mr.IsReady());
}

TEST(Poll, ConstructorInfersValueType) {
  auto res = Poll("hello");
  static_assert(std::is_same_v<decltype(res)::value_type, const char*>);
  static_assert(std::is_same_v<decltype(res), Poll<const char*>>);
  EXPECT_TRUE(res.IsReady());
  EXPECT_STREQ(res.value(), "hello");
}

TEST(Poll, ReadinessOnReadyValueReturnsReadyWithoutValue) {
  Poll<int> v = Ready(5);
  Poll<> readiness = v.Readiness();
  EXPECT_TRUE(readiness.IsReady());
}

TEST(Poll, ReadinessOnPendingValueReturnsPendingWithoutValue) {
  Poll<int> v = Pending();
  Poll<> readiness = v.Readiness();
  EXPECT_TRUE(readiness.IsPending());
}

TEST(Poll, ReadyToString) {
  char buffer[128] = {};
  Poll<> v = Ready();
  EXPECT_EQ(5u, ToString(v, buffer).size());
  EXPECT_STREQ("Ready", buffer);
}

TEST(Poll, ReadyValueToString) {
  char buffer[128] = {};
  Poll<uint16_t> v = 5;
  EXPECT_EQ(8u, ToString(v, buffer).size());
  EXPECT_STREQ("Ready(5)", buffer);
}

TEST(Poll, PendingToString) {
  char buffer[128] = {};
  Poll<uint16_t> v = Pending();
  EXPECT_EQ(7u, ToString(v, buffer).size());
  EXPECT_STREQ("Pending", buffer);
}

TEST(PendingFunction, ReturnsValueConvertibleToPendingPoll) {
  Poll<MoveOnly> mr = Pending();
  EXPECT_FALSE(mr.IsReady());
}

TEST(ReadyFunction, CalledWithNoArgumentsReturnsPollWithReadyType) {
  Poll<> mr = Ready();
  EXPECT_TRUE(mr.IsReady());
  [[maybe_unused]] ReadyType& ready_value = mr.value();
}

TEST(ReadyFunction, ConstructsReadyInPlace) {
  Poll<Immovable> mr = Ready<Immovable>(std::in_place, MoveOnly(5));
  EXPECT_TRUE(mr.IsReady());
  EXPECT_EQ(mr->value(), 5);
}

TEST(ReadyFunction, ConstructsReadyFromValueType) {
  Poll<MoveOnly> mr = Ready(MoveOnly(5));
  EXPECT_TRUE(mr.IsReady());
  EXPECT_EQ(mr->value(), 5);
}

TEST(Poll, CopiesNonConstLvalueOnConversion) {
  Copyable original(42);
  Poll<Copyable> poll = original;
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(original.moved_from());
  EXPECT_EQ(original.value(), 42);
}

TEST(Poll, CopiesConstLvalueOnConversion) {
  const Copyable original(42);
  Poll<Copyable> poll = original;
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
}

TEST(Poll, CopiesNonConstLvalueInPlace) {
  Copyable original(42);
  Poll<Copyable> poll(std::in_place, original);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(original.moved_from());
  EXPECT_EQ(original.value(), 42);
}

TEST(Poll, CopiesNonConstLvalueOnReturn) {
  Copyable member(42);
  auto get_poll = [&member]() -> Poll<Copyable> { return member; };
  Poll<Copyable> poll = get_poll();
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(member.moved_from());
  EXPECT_EQ(member.value(), 42);
}

TEST(Poll, CopiesNonConstLvalueOnAssignment) {
  Copyable original(42);
  Poll<Copyable> poll = Pending();
  poll = original;
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(original.moved_from());
  EXPECT_EQ(original.value(), 42);
}

TEST(Poll, MovesRvalue) {
  Copyable original(42);
  Poll<Copyable> poll = std::move(original);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_TRUE(poll->constructed_by_move());
}

TEST(ReadyFunction, CopiesNonConstLvalue) {
  Copyable original(42);
  Poll<Copyable> poll = Ready(original);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(original.moved_from());
  EXPECT_EQ(original.value(), 42);
}

TEST(ReadyFunction, CopiesConstLvalue) {
  const Copyable original(42);
  Poll<Copyable> poll = Ready(original);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
}

TEST(ReadyFunction, CopiesNonConstLvalueInPlace) {
  Copyable original(42);
  Poll<Copyable> poll = Ready<Copyable>(std::in_place, original);
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_FALSE(original.moved_from());
  EXPECT_EQ(original.value(), 42);
}

TEST(ReadyFunction, MovesRvalue) {
  Copyable original(42);
  Poll<Copyable> poll = Ready(std::move(original));
  ASSERT_TRUE(poll.IsReady());
  EXPECT_EQ(poll->value(), 42);
  EXPECT_TRUE(poll->constructed_by_move());
}

PollResult<int> EndToEndTest(int input) {
  if (input == 0) {
    // Check that returning plain ``Status`` works.
    return Status::PermissionDenied();
  }
  if (input == 1) {
    // Check that returning ``Pending`` works.
    return Pending();
  }
  if (input == 2) {
    // Check that returning ``Result<int>`` works.
    Result<int> v = 2;
    return v;
  }
  if (input == 3) {
    // Check that returning plain ``int`` works.
    return 3;
  }
  if (input == 4) {
    // Check that returning ``Poll<int>`` works.
    return Ready(4);
  }
  if (input == 5) {
    // Check that returning ``Poll<Status>`` works.
    return Ready(Status::DataLoss());
  }
  return Status::Unknown();
}

TEST(EndToEndTest, ReturnsStatus) {
  PollResult<int> result = EndToEndTest(0);
  ASSERT_TRUE(result.IsReady());
  EXPECT_EQ(result->status(), Status::PermissionDenied());
}

TEST(EndToEndTest, ReturnsPending) {
  PollResult<int> result = EndToEndTest(1);
  EXPECT_FALSE(result.IsReady());
}

TEST(EndToEndTest, ReturnsValue) {
  PollResult<int> result = EndToEndTest(3);
  ASSERT_TRUE(result.IsReady());
  ASSERT_TRUE(result->ok());
  EXPECT_EQ(**result, 3);
}

TEST(EndToEndTest, ReturnsReady) {
  PollResult<int> result = EndToEndTest(4);
  ASSERT_TRUE(result.IsReady());
  ASSERT_TRUE(result->ok());
  EXPECT_EQ(**result, 4);
}

TEST(EndToEndTest, ReturnsPollStatus) {
  PollResult<int> result = EndToEndTest(5);
  ASSERT_TRUE(result.IsReady());
  EXPECT_EQ(result->status(), Status::DataLoss());
}

enum TryReadyAction {
  kDoPend,
  kDoReady,
};

Poll<Status> TestTryReady(TryReadyAction action) {
  Poll<Status> pending(Pending());
  Poll<Status> ready(Ready(OkStatus()));
  PW_TRY_READY(action == kDoPend ? pending : ready);
  return ready;
}

TEST(TryReady, PollPending) {
  ASSERT_TRUE(TestTryReady(kDoPend).IsPending());
  ASSERT_TRUE(TestTryReady(kDoReady).IsReady());
}

Poll<Status> TestTryReadyAssignSimple(TryReadyAction action) {
  Poll<Status> pending(Pending());
  Poll<Status> ready(Ready(OkStatus()));
  PW_TRY_READY_ASSIGN(auto poll, action == kDoPend ? pending : ready);
  return poll;
}

TEST(TryReadyAssign, PollPending) {
  ASSERT_TRUE(TestTryReadyAssignSimple(kDoPend).IsPending());
  ASSERT_TRUE(TestTryReadyAssignSimple(kDoReady).IsReady());
}

Poll<Immovable> MakeImmovable(TryReadyAction action) {
  return action == kDoReady ? Poll<Immovable>(5) : Pending();
}

Poll<int> TryReadyAssignImmovable(TryReadyAction action) {
  PW_TRY_READY_ASSIGN(auto&& x, MakeImmovable(action));
  return x.value();
}

TEST(TryReadyAssign, ImmovableIsReady) {
  auto poll = TryReadyAssignImmovable(kDoReady);
  ASSERT_TRUE(poll.IsReady());
  ASSERT_EQ(poll.value(), 5);
}

TEST(TryReadyAssign, ImmovableIsPending) {
  auto poll = TryReadyAssignImmovable(kDoPend);
  ASSERT_TRUE(poll.IsPending());
}

Poll<int> TryReadyAssignMoveOnly(TryReadyAction action) {
  PW_TRY_READY_ASSIGN(auto&& x,
                      action == kDoReady ? Ready(MoveOnly(5)) : Pending());
  return x.value();
}

TEST(TryReadyAssign, MoveOnlyIsReady) {
  auto poll = TryReadyAssignMoveOnly(kDoReady);
  ASSERT_TRUE(poll.IsReady());
  ASSERT_EQ(poll.value(), 5);
}

TEST(TryReadyAssign, MoveOnlyIsPending) {
  auto poll = TryReadyAssignMoveOnly(kDoPend);
  ASSERT_TRUE(poll.IsPending());
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)
#if PW_NC_TEST(ReturnDanglingPollValue)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingPollValue() {
  Poll<int> p = Ready(42);
  return p.value();
}
#elif PW_NC_TEST(ReturnDanglingPollVoidValue)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ReadyType& ReturnDanglingPollVoidValue() {
  Poll<> p = Ready();
  return p.value();
}
#elif PW_NC_TEST(ReturnDanglingPollVoidArrow)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ReadyType* ReturnDanglingPollVoidArrow() {
  Poll<> p = Ready();
  return p.operator->();
}
#endif  // PW_NC_TEST

#if defined(__clang__) && defined(__has_warning)
#if __has_warning("-Wlifetime-safety")
PW_MODIFY_DIAGNOSTICS_PUSH();
PW_MODIFY_DIAGNOSTIC_CLANG(error, "-Wlifetime-safety");
#if PW_NC_TEST(UseAfterScopePollValue)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopePollValue() {
  const int* ptr = nullptr;
  {
    Poll<int> p = Ready(42);
    ptr = &p.value();
  }
  return *ptr;
}
#endif  // PW_NC_TEST
PW_MODIFY_DIAGNOSTICS_POP();
#endif  // __has_warning("-Wlifetime-safety")
#endif  // defined(__clang__) && defined(__has_warning)
#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

}  // namespace
}  // namespace pw::async2

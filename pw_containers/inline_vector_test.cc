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

#include "pw_containers/inline_vector.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <string_view>
#include <type_traits>
#include <utility>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_containers/internal/test_helpers.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_unit_test/framework.h"

namespace pw::containers {
namespace {

using namespace std::literals::string_view_literals;
using test::CopyOnly;
using test::Counter;
using test::MoveOnly;

class InputIt {
 public:
  using iterator_category = std::input_iterator_tag;
  using value_type = int;
  using difference_type = void;
  using pointer = const int*;
  using reference = const int&;

  explicit constexpr InputIt(value_type value) : value_(value) {}

  constexpr InputIt(const InputIt&) = default;
  constexpr InputIt& operator=(const InputIt&) = default;

  constexpr InputIt& operator++() {
    value_ += 1;
    return *this;
  }
  constexpr void operator++(int) { operator++(); }

  constexpr pointer operator->() const { return &value_; }
  constexpr reference operator*() const { return value_; }

  constexpr bool operator!=(const InputIt& other) const {
    return value_ != other.value_;
  }

 private:
  value_type value_;
};

static_assert(!std::is_constructible_v<pw::InlineVector<int>>,
              "Cannot construct generic capacity container");

// Since pw::InlineVector<T, N> downcasts to a pw::InlineVector<T, 0>, ensure
// that the alignment doesn't change.
static_assert(alignof(InlineVector<std::max_align_t, 0>) ==
              alignof(InlineVector<std::max_align_t, 1>));

PW_CONSTINIT pw::InlineVector<int, 3> kConstinitVector;
PW_CONSTINIT pw::InlineVector<Counter, 3> kConstinitNonTrivialVector;

TEST(InlineVector, ZeroCapacity) {
  Counter::Reset();
  {
    InlineVector<Counter, 0> container;
    EXPECT_EQ(container.size(), 0u);
    EXPECT_TRUE(container.empty());
    EXPECT_TRUE(container.full());
  }
  EXPECT_EQ(Counter::created, 0);
  EXPECT_EQ(Counter::destroyed, 0);
}

TEST(InlineVector, Construct_Sized) {
  InlineVector<int, 3> vector;
  EXPECT_TRUE(vector.empty());
  EXPECT_EQ(vector.size(), 0u);
  EXPECT_EQ(vector.capacity(), 3u);
  EXPECT_EQ(vector.max_size(), 3u);
}

TEST(InlineVector, Construct_GenericSized) {
  InlineVector<int, 3> sized_vector;
  InlineVector<int>& vector(sized_vector);
  EXPECT_TRUE(vector.empty());
  EXPECT_EQ(vector.size(), 0u);
  EXPECT_EQ(vector.capacity(), 3u);
  EXPECT_EQ(vector.max_size(), 3u);
}

TEST(InlineVector, Construct_ConstexprSized) {
  constexpr InlineVector<int, 3> vector;
  EXPECT_TRUE(vector.empty());
  EXPECT_EQ(vector.size(), 0u);
  EXPECT_EQ(vector.capacity(), 3u);
  EXPECT_EQ(vector.max_size(), 3u);

  EXPECT_TRUE(kConstinitVector.empty());
  EXPECT_EQ(kConstinitVector.capacity(), 3u);
  EXPECT_TRUE(kConstinitNonTrivialVector.empty());
  EXPECT_EQ(kConstinitNonTrivialVector.capacity(), 3u);
}

TEST(InlineVector, Construct_MultipleCopies) {
  InlineVector<int, 3> vector(3, 123);
  EXPECT_EQ(vector.size(), 3u);
  EXPECT_EQ(vector[0], 123);
  EXPECT_EQ(vector[1], 123);
  EXPECT_EQ(vector[2], 123);
}

TEST(InlineVector, Construct_DefaultSize) {
  InlineVector<int, 3> vector(3);
  EXPECT_EQ(vector.size(), 3u);
  EXPECT_EQ(vector[0], 0);
  EXPECT_EQ(vector[1], 0);
  EXPECT_EQ(vector[2], 0);
}

TEST(InlineVector, Construct_Iterators) {
  std::array<int, 5> array{1, 2, 3, 4, 5};
  InlineVector<int, 64> vector(array.begin(), array.end());
  EXPECT_EQ(vector.size(), array.size());
  for (uint16_t i = 0; i < array.size(); ++i) {
    EXPECT_EQ(vector[i], array[i]);
  }
}

TEST(InlineVector, Construct_CopySameCapacity) {
  InlineVector<CopyOnly, 4> vector(4, CopyOnly(123));
  const auto& vector_ref = vector;
  InlineVector<CopyOnly, 4> copied(vector_ref);

  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(123, vector[3].value);

  ASSERT_EQ(4u, copied.size());
  EXPECT_EQ(123, copied[3].value);
}

TEST(InlineVector, Construct_MoveSameCapacity) {
  InlineVector<MoveOnly, 4> vector;
  vector.emplace_back(MoveOnly(1));
  vector.emplace_back(MoveOnly(2));
  vector.emplace_back(MoveOnly(3));
  vector.emplace_back(MoveOnly(4));
  InlineVector<MoveOnly, 4> moved_into(std::move(vector));

  EXPECT_EQ(0u, vector.size());  // NOLINT(bugprone-use-after-move)

  ASSERT_EQ(4u, moved_into.size());
  EXPECT_EQ(1, moved_into[0].value);
  EXPECT_EQ(2, moved_into[1].value);
  EXPECT_EQ(3, moved_into[2].value);
  EXPECT_EQ(4, moved_into[3].value);
}

TEST(InlineVector, Construct_CopyLargerCapacity) {
  InlineVector<CopyOnly, 4> vector(4, CopyOnly(123));
  InlineVector<CopyOnly, 5> copied(vector);

  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(123, vector[3].value);

  ASSERT_EQ(4u, copied.size());
  EXPECT_EQ(123, copied[3].value);
}

TEST(InlineVector, Construct_MoveLargerCapacity) {
  InlineVector<MoveOnly, 4> vector;
  vector.emplace_back(MoveOnly(1));
  vector.emplace_back(MoveOnly(2));
  vector.emplace_back(MoveOnly(3));
  vector.emplace_back(MoveOnly(4));
  InlineVector<MoveOnly, 5> moved(std::move(vector));

  // NOLINTNEXTLINE(bugprone-use-after-move)
  EXPECT_EQ(0u, vector.size());

  ASSERT_EQ(4u, moved.size());
  EXPECT_EQ(4, moved[3].value);
}

TEST(InlineVector, Construct_CopySmallerCapacity) {
  InlineVector<CopyOnly, 4> vector(3, CopyOnly(123));
  InlineVector<CopyOnly, 3> copied(vector);

  ASSERT_EQ(3u, vector.size());
  EXPECT_EQ(123, vector[2].value);

  ASSERT_EQ(3u, copied.size());
  EXPECT_EQ(123, copied[2].value);
}

TEST(InlineVector, Construct_StringView) {
  const auto vector = InlineVector<char, 8>{"Hello"sv};
  EXPECT_EQ(5u, vector.size());
  EXPECT_EQ("Hello"sv, std::string_view(vector.data(), vector.size()));
}

TEST(InlineVector, Destruct_MultipleEntries) {
  Counter value;
  Counter::Reset();
  {
    InlineVector<Counter, 128> destroyed(100, value);
  }
  EXPECT_EQ(Counter::created, 100);
  EXPECT_EQ(Counter::destroyed, 100);
}

TEST(InlineVector, AssignOperator_InitializerList) {
  InlineVector<int, 4> vector = {1, 3, 5, 7};
  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(1, vector[0]);
  EXPECT_EQ(3, vector[1]);
  EXPECT_EQ(5, vector[2]);
  EXPECT_EQ(7, vector[3]);
}

TEST(InlineVector, AssignOperator_CopySameCapacity) {
  InlineVector<CopyOnly, 4> vector(4, CopyOnly(123));
  InlineVector<CopyOnly, 4> copied = vector;

  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(123, vector[3].value);

  ASSERT_EQ(4u, copied.size());
  EXPECT_EQ(123, copied[3].value);
}

TEST(InlineVector, AssignOperator_CopyLargerCapacity) {
  InlineVector<CopyOnly, 4> vector(4, CopyOnly(123));
  InlineVector<CopyOnly, 5> copied = vector;

  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(123, vector[3].value);

  ASSERT_EQ(4u, copied.size());
  EXPECT_EQ(123, copied[3].value);
}

TEST(InlineVector, AssignOperator_CopySmallerCapacity) {
  InlineVector<CopyOnly, 4> vector(3, CopyOnly(123));
  InlineVector<CopyOnly, 3> copied = vector;

  ASSERT_EQ(3u, vector.size());
  EXPECT_EQ(123, vector[2].value);

  ASSERT_EQ(3u, copied.size());
  EXPECT_EQ(123, copied[2].value);
}

TEST(InlineVector, AssignOperator_MoveSameCapacity) {
  InlineVector<MoveOnly, 4> vector;
  vector.emplace_back(MoveOnly(1));
  vector.emplace_back(MoveOnly(2));
  vector.emplace_back(MoveOnly(3));
  vector.emplace_back(MoveOnly(4));
  InlineVector<MoveOnly, 4> moved;
  moved = std::move(vector);

  // NOLINTNEXTLINE(bugprone-use-after-move)
  EXPECT_EQ(0u, vector.size());

  ASSERT_EQ(4u, moved.size());
  EXPECT_EQ(4, moved[3].value);
}

TEST(InlineVector, AssignOperator_MoveLargerCapacity) {
  InlineVector<MoveOnly, 4> vector;
  vector.emplace_back(MoveOnly(1));
  vector.emplace_back(MoveOnly(2));
  vector.emplace_back(MoveOnly(3));
  vector.emplace_back(MoveOnly(4));
  InlineVector<MoveOnly, 5> moved;
  moved = std::move(vector);

  // NOLINTNEXTLINE(bugprone-use-after-move)
  EXPECT_EQ(0u, vector.size());

  ASSERT_EQ(4u, moved.size());
  EXPECT_EQ(4, moved[3].value);
}

TEST(InlineVector, AssignOperator_MoveSmallerCapacity) {
  InlineVector<MoveOnly, 4> vector;
  vector.emplace_back(MoveOnly(1));
  vector.emplace_back(MoveOnly(2));
  vector.emplace_back(MoveOnly(3));
  InlineVector<MoveOnly, 3> moved;
  moved = std::move(vector);

  // NOLINTNEXTLINE(bugprone-use-after-move)
  EXPECT_EQ(0u, vector.size());

  ASSERT_EQ(3u, moved.size());
  EXPECT_EQ(3, moved[2].value);
}

TEST(InlineVector, AssignOperator_GenericSizedMoveAndCopy) {
  InlineVector<MoveOnly, 4> src;
  src.emplace_back(MoveOnly(1));
  src.emplace_back(MoveOnly(2));

  InlineVector<MoveOnly, 4> dst;
  dst.emplace_back(MoveOnly(99));
  InlineVector<MoveOnly>& dst_ref = dst;
  dst_ref = std::move(src);

  // NOLINTNEXTLINE(bugprone-use-after-move)
  EXPECT_TRUE(src.empty());
  ASSERT_EQ(2u, dst.size());
  EXPECT_EQ(1, dst[0].value);
  EXPECT_EQ(2, dst[1].value);

  InlineVector<CopyOnly, 3> copy_src;
  copy_src.emplace_back(10);
  copy_src.emplace_back(20);
  InlineVector<CopyOnly, 4> copy_dst;
  InlineVector<CopyOnly>& copy_dst_ref = copy_dst;
  copy_dst_ref = copy_src;

  ASSERT_EQ(2u, copy_dst.size());
  EXPECT_EQ(10, copy_dst[0].value);
  EXPECT_EQ(20, copy_dst[1].value);
}

TEST(InlineVector, AssignOperator_GenericSizedSelfAssign) {
  InlineVector<Counter, 4> vec;
  vec.emplace_back(1);
  vec.emplace_back(2);
  InlineVector<Counter>& ref = vec;

  Counter::Reset();
  ref = vec;
  ASSERT_EQ(2u, vec.size());
  EXPECT_EQ(1, vec[0].value);
  EXPECT_EQ(2, vec[1].value);
  EXPECT_EQ(0, Counter::destroyed);

  Counter::Reset();
  InlineVector<Counter, 4>* vec_ptr = &vec;  // Avoid self-move warnings.
  ref = std::move(*vec_ptr);
  ASSERT_EQ(2u, vec.size());
  EXPECT_EQ(1, vec[0].value);
  EXPECT_EQ(2, vec[1].value);
  EXPECT_EQ(0, Counter::destroyed);
}

TEST(InlineVector, Assign) {
  InlineVector<int, 4> vector;
  vector.assign(3, 42);
  EXPECT_EQ(vector.size(), 3u);
  EXPECT_EQ(vector[0], 42);
  EXPECT_EQ(vector[1], 42);
  EXPECT_EQ(vector[2], 42);

  vector.assign({1, 2, 3, 4});
  EXPECT_EQ(vector.size(), 4u);

  std::array<CopyOnly, 2> copy_only = {CopyOnly(11), CopyOnly(22)};
  InlineVector<CopyOnly, 4> copy_vec;
  copy_vec.assign(copy_only.begin(), copy_only.end());
  ASSERT_EQ(copy_vec.size(), 2u);
  EXPECT_EQ(copy_vec[0].value, 11);
  EXPECT_EQ(copy_vec[1].value, 22);
}

TEST(InlineVector, Assign_InputIterator) {
  InlineVector<int, 6> vector;
  vector.assign(InputIt(5), InputIt(9));

  ASSERT_EQ(4u, vector.size());
  EXPECT_EQ(5, vector[0]);
  EXPECT_EQ(6, vector[1]);
  EXPECT_EQ(7, vector[2]);
  EXPECT_EQ(8, vector[3]);
}

TEST(InlineVector, Access_Data_ArrayLocationIsIndependentOfMaxSize) {
  InlineVector<int, 10> vector;
  InlineVector<int>& base = static_cast<InlineVector<int>&>(vector);

  EXPECT_EQ(vector.data(), base.data());
  EXPECT_EQ(vector.data(), (static_cast<InlineVector<int, 0>&>(base).data()));
  EXPECT_EQ(vector.data(), (static_cast<InlineVector<int, 1>&>(base).data()));
}

TEST(InlineVector, Modify_PushBack) {
  InlineVector<Counter, 2> vector;
  vector.push_back(Counter(10));
  vector.push_back(Counter(20));
  EXPECT_TRUE(vector.full());
  EXPECT_EQ(vector.size(), 2u);
  EXPECT_EQ(vector[0].value, 10);
  EXPECT_EQ(vector[1].value, 20);
}

TEST(InlineVector, Modify_Emplace) {
  InlineVector<Counter, 4> vector = {1, 3, 4};
  auto it = vector.emplace(vector.cbegin() + 1, 2);
  EXPECT_EQ(it, vector.begin() + 1);
  EXPECT_EQ(it->value, 2);
  EXPECT_EQ(vector.size(), 4u);
}

TEST(InlineVector, Modify_Insert) {
  InlineVector<Counter, 6> vector = {1, 5};
  auto it = vector.insert(vector.cbegin() + 1, {2, 3, 4});
  EXPECT_EQ(it, vector.begin() + 1);
  ASSERT_EQ(vector.size(), 5u);
  for (uint16_t i = 0; i < 5u; ++i) {
    EXPECT_EQ(vector[i].value, static_cast<int>(i + 1));
  }

  auto it2 = vector.insert(vector.cbegin(), 1, Counter(0));
  EXPECT_EQ(it2, vector.begin());
  EXPECT_EQ(vector.size(), 6u);
  EXPECT_EQ(vector[0].value, 0);

  std::array<Counter, 2> source = {Counter(10), Counter(20)};
  InlineVector<Counter, 4> copy_vec = {Counter(1), Counter(30)};
  auto it3 =
      copy_vec.insert(copy_vec.cbegin() + 1, source.begin(), source.end());
  EXPECT_EQ(it3, copy_vec.begin() + 1);
  ASSERT_EQ(copy_vec.size(), 4u);
  EXPECT_EQ(copy_vec[1].value, 10);
  EXPECT_EQ(copy_vec[2].value, 20);
  // Ensure source elements were copied, not moved-from.
  EXPECT_EQ(source[0].value, 10);
  EXPECT_EQ(source[1].value, 20);
}

TEST(InlineVector, Modify_Insert_InputIterator) {
  InlineVector<int, 6> vector = {1, 5};
  auto it = vector.insert(vector.cbegin() + 1, InputIt(2), InputIt(5));
  EXPECT_EQ(it, vector.begin() + 1);
  ASSERT_EQ(vector.size(), 5u);
  for (uint16_t i = 0; i < 5u; ++i) {
    EXPECT_EQ(vector[i], static_cast<int>(i + 1));
  }
}

TEST(InlineVector, Modify_Erase) {
  InlineVector<Counter, 5> vector = {1, 2, 3, 4, 5};
  Counter::Reset();

  auto it = vector.erase(vector.cbegin() + 1, vector.cbegin() + 4);
  EXPECT_EQ(it, vector.begin() + 1);
  ASSERT_EQ(vector.size(), 2u);
  EXPECT_EQ(vector[0].value, 1);
  EXPECT_EQ(vector[1].value, 5);
  EXPECT_EQ(Counter::destroyed, 3);
}

TEST(InlineVector, Modify_Resize) {
  InlineVector<Counter, 4> vector = {1, 2};
  vector.resize(4, Counter(9));
  ASSERT_EQ(vector.size(), 4u);
  EXPECT_EQ(vector[2].value, 9);
  EXPECT_EQ(vector[3].value, 9);

  vector.resize(1);
  EXPECT_EQ(vector.size(), 1u);
  EXPECT_EQ(vector[0].value, 1);
}

TEST(InlineVector, Compare) {
  InlineVector<int, 4> v1 = {1, 2, 3};
  InlineVector<int, 8> v2 = {1, 2, 3};
  InlineVector<int, 4> v3 = {1, 2, 4};

  EXPECT_EQ(v1, v2);
  EXPECT_NE(v1, v3);
  EXPECT_LT(v1, v3);
  EXPECT_LE(v1, v2);
  EXPECT_LE(v1, v3);
  EXPECT_GT(v3, v1);
  EXPECT_GE(v2, v1);
  EXPECT_GE(v3, v1);
}

TEST(InlineVector, SelfAssign) {
  InlineVector<Counter, 4> vec = {1, 2, 3};
  Counter::Reset();

  vec = *&vec;
  EXPECT_EQ(vec.size(), 3u);
  EXPECT_EQ(vec[0], 1);
  EXPECT_EQ(vec[1], 2);
  EXPECT_EQ(vec[2], 3);
  EXPECT_EQ(Counter::destroyed, 0);

  InlineVector<Counter, 4>* vec_ptr = &vec;  // Avoid self-move warnings.
  vec = std::move(*vec_ptr);
  EXPECT_EQ(vec.size(), 3u);
  EXPECT_EQ(vec[0], 1);
  EXPECT_EQ(vec[1], 2);
  EXPECT_EQ(vec[2], 3);
  EXPECT_EQ(Counter::destroyed, 0);
}

TEST(InlineVector, InsertShiftRightBranchesWithCounterAndMoveOnly) {
  {
    // new_items < items_after (insert 1 item with 3 items after)
    InlineVector<Counter, 8> vec = {1, 3, 4, 5};
    Counter::Reset();
    auto it = vec.insert(vec.begin() + 1, 2);
    EXPECT_EQ(*it, 2);
    EXPECT_EQ(vec.size(), 5u);
    EXPECT_EQ(vec[0], 1);
    EXPECT_EQ(vec[1], 2);
    EXPECT_EQ(vec[2], 3);
    EXPECT_EQ(vec[3], 4);
    EXPECT_EQ(vec[4], 5);
    EXPECT_EQ(Counter::destroyed, 2);  // 1 temporary + 1 shifted slot
  }
  EXPECT_EQ(Counter::destroyed, 7);  // + 5 elements in vec

  {
    // new_items > items_after (insert 3 items with 1 item after)
    InlineVector<Counter, 8> vec = {1, 5};
    Counter::Reset();
    auto it = vec.insert(vec.begin() + 1, {2, 3, 4});
    EXPECT_EQ(*it, 2);
    EXPECT_EQ(vec.size(), 5u);
    EXPECT_EQ(vec[0], 1);
    EXPECT_EQ(vec[1], 2);
    EXPECT_EQ(vec[2], 3);
    EXPECT_EQ(vec[3], 4);
    EXPECT_EQ(vec[4], 5);
    EXPECT_EQ(Counter::destroyed, 4);  // 3 ilist temps + 1 shifted slot
  }
  EXPECT_EQ(Counter::destroyed, 9);  // + 5 elements in vec

  {
    // MoveOnly emplace and erase in the middle
    InlineVector<MoveOnly, 8> vec;
    vec.emplace_back(1);
    vec.emplace_back(3);
    vec.emplace_back(4);
    vec.emplace(vec.begin() + 1, 2);
    ASSERT_EQ(vec.size(), 4u);
    EXPECT_EQ(vec[0].value, 1);
    EXPECT_EQ(vec[1].value, 2);
    EXPECT_EQ(vec[2].value, 3);
    EXPECT_EQ(vec[3].value, 4);

    vec.erase(vec.begin() + 1);
    ASSERT_EQ(vec.size(), 3u);
    EXPECT_EQ(vec[0].value, 1);
    EXPECT_EQ(vec[1].value, 3);
    EXPECT_EQ(vec[2].value, 4);
  }

  {
    // CopyOnly insert and erase in the middle
    InlineVector<CopyOnly, 8> vec;
    vec.emplace_back(1);
    vec.emplace_back(3);
    const CopyOnly two(2);
    vec.insert(vec.begin() + 1, two);
    ASSERT_EQ(vec.size(), 3u);
    EXPECT_EQ(vec[0].value, 1);
    EXPECT_EQ(vec[1].value, 2);
    EXPECT_EQ(vec[2].value, 3);

    vec.erase(vec.begin() + 1);
    ASSERT_EQ(vec.size(), 2u);
    EXPECT_EQ(vec[0].value, 1);
    EXPECT_EQ(vec[1].value, 3);
  }
}

TEST(InlineVector, CustomSizeTypeUint8) {
  BasicInlineVector<int, uint8_t, 4> vec = {10, 20};
  EXPECT_EQ(vec.size(), 2u);
  EXPECT_EQ(vec.max_size(), 4u);
  vec.insert(vec.begin() + 1, 15);
  EXPECT_EQ(vec.size(), 3u);
  EXPECT_EQ(vec[1], 15);
}

TEST(InlineVector, Generic) {
  InlineVector<int, 10> vector;
  InlineVector<int>& generic_vector(vector);
  generic_vector = {1, 2, 3, 4, 5};

  EXPECT_EQ(generic_vector.size(), vector.size());
  EXPECT_EQ(generic_vector.max_size(), vector.max_size());

  uint16_t i = 0;
  for (int value : vector) {
    EXPECT_EQ(value, generic_vector[i]);
    i += 1;
  }

  i = 0;
  for (int value : generic_vector) {
    EXPECT_EQ(vector[i], value);
    i += 1;
  }
}

TEST(InlineVector, MaxSizeConstexpr) {
  InlineVector<int, 10> vector;
  constexpr size_t kMaxSize = vector.max_size();
  EXPECT_EQ(vector.max_size(), kMaxSize);

  // Ensure the generic sized container does not have a constexpr max_size().
  [[maybe_unused]] InlineVector<int>& generic_vector(vector);
#if PW_NC_TEST(InlineVector_GenericMaxSize_NotConstexpr)
  PW_NC_EXPECT_CLANG(
      "kGenericMaxSize.* must be initialized by a constant expression");
  PW_NC_EXPECT_GCC("call to non-'constexpr' function .*InlineVector.*max_size");
  [[maybe_unused]] constexpr size_t kGenericMaxSize = generic_vector.max_size();
#endif  // PW_NC_TEST
}

// max_size() and capacity()
static_assert(InlineVector<int, 0>::max_size() == 0);
static_assert(InlineVector<int, 0>::capacity() == 0);
static_assert(InlineVector<int, 1234>::max_size() == 1234);
static_assert(InlineVector<int, 1234>::capacity() == 1234);
static_assert(InlineVector<int, 65535>::max_size() == 65535);

// Iterator property assertions.
static_assert(std::is_copy_constructible_v<InlineVector<int, 4>::iterator>);
static_assert(
    std::is_copy_constructible_v<InlineVector<int, 4>::const_iterator>);
static_assert(std::is_copy_assignable_v<InlineVector<int, 4>::iterator>);
static_assert(std::is_copy_assignable_v<InlineVector<int, 4>::const_iterator>);
static_assert(std::is_convertible_v<InlineVector<int, 4>::iterator,
                                    InlineVector<int, 4>::const_iterator>);
static_assert(!std::is_convertible_v<InlineVector<int, 4>::const_iterator,
                                     InlineVector<int, 4>::iterator>);

// Test that InlineVector<T> is trivially destructible when its type is.
static_assert(std::is_trivially_destructible_v<InlineVector<int, 4>>);

static_assert(std::is_trivially_destructible_v<CopyOnly>);
static_assert(std::is_trivially_destructible_v<InlineVector<CopyOnly, 99>>);

static_assert(!std::is_trivially_destructible_v<Counter>);
static_assert(!std::is_trivially_destructible_v<InlineVector<Counter, 99>>);

// Generic-capacity vectors cannot be constructed or destructed.
static_assert(!std::is_constructible_v<InlineVector<int>>);
static_assert(!std::is_destructible_v<InlineVector<int>>);

// Tests that InlineVector<T> only has 2 * sizeof(size_type) header overhead
// (4 bytes for uint16_t) and no extra padding beyond element alignment.
static_assert(sizeof(InlineVector<uint8_t, 1>) ==
              sizeof(InlineVector<uint8_t>::size_type) * 2 +
                  std::max(sizeof(InlineVector<uint8_t>::size_type),
                           sizeof(uint8_t)));
static_assert(sizeof(InlineVector<uint8_t, 2>) ==
              sizeof(InlineVector<uint8_t>::size_type) * 2 +
                  2 * sizeof(uint8_t));
static_assert(sizeof(InlineVector<uint16_t, 1>) ==
              sizeof(InlineVector<uint16_t>::size_type) * 2 + sizeof(uint16_t));
static_assert(sizeof(InlineVector<uint32_t, 1>) ==
              sizeof(InlineVector<uint32_t>::size_type) * 2 + sizeof(uint32_t));
static_assert(sizeof(InlineVector<uint64_t, 1>) ==
              alignof(uint64_t) + sizeof(uint64_t));

static_assert(std::is_copy_constructible_v<InlineVector<int, 4>>);
static_assert(std::is_move_constructible_v<InlineVector<MoveOnly, 4>>);
static_assert(std::is_copy_assignable_v<InlineVector<CopyOnly>>);
static_assert(std::is_copy_assignable_v<InlineVector<CopyOnly, 4>>);
static_assert(std::is_move_assignable_v<InlineVector<MoveOnly>>);
static_assert(std::is_move_assignable_v<InlineVector<MoveOnly, 4>>);

#if PW_NC_TEST(InlineVector_CapacityExceedsSizeType)
PW_NC_EXPECT("Capacity exceeds size_type maximum");
pw::BasicInlineVector<int, uint8_t, 256> vector;
#endif

}  // namespace
}  // namespace pw::containers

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
#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_containers/internal/maybe.h"
#include "pw_containers/internal/pack_indexing.h"
#include "pw_containers/internal/special_members.h"
#include "pw_containers/internal/tag.h"
#include "pw_containers/internal/test_helpers.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_unit_test/constexpr.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::containers::internal::ConstructAt;
using pw::containers::internal::ConstructFromFactoryTag;
using pw::containers::internal::ConstructFromTag;
using pw::containers::internal::Empty;
using pw::containers::internal::InvalidTypeIndex;
using pw::containers::internal::kAllTriviallyDestructible;
using pw::containers::internal::kCopyAssignTrait;
using pw::containers::internal::kCopyCtorTrait;
using pw::containers::internal::kInvalidTypeIndex;
using pw::containers::internal::kIsInPlaceTag;
using pw::containers::internal::kMoveAssignTrait;
using pw::containers::internal::kMoveCtorTrait;
using pw::containers::internal::kUniqueTypeIndex;
using pw::containers::internal::Maybe;
using pw::containers::internal::NthType;
using pw::containers::internal::NullPlaceholder;
using pw::containers::internal::SafeNthType;
using pw::containers::internal::SelectConstexprSpecialMembers;
using pw::containers::internal::SelectSpecialMembers;
using pw::containers::internal::SpecialMemberTrait;
using pw::containers::internal::UninitializedTag;
using pw::containers::internal::ValueInitTag;
using pw::containers::test::CopyOnly;
using pw::containers::test::Counter;
using pw::containers::test::MoveOnly;
using pw::containers::test::TrivialMoveOnly;

// ============================================================================
// tag.h tests
// ============================================================================

static_assert(std::is_empty_v<Empty>);
static_assert(std::is_trivially_default_constructible_v<Empty>);
static_assert(std::is_trivially_copyable_v<Empty>);

static_assert(std::is_empty_v<UninitializedTag>);
static_assert(std::is_trivially_default_constructible_v<UninitializedTag>);

static_assert(std::is_empty_v<ConstructFromTag>);
static_assert(std::is_trivially_default_constructible_v<ConstructFromTag>);

static_assert(std::is_empty_v<ValueInitTag>);
static_assert(std::is_trivially_default_constructible_v<ValueInitTag>);

static_assert(std::is_empty_v<ConstructFromFactoryTag>);
static_assert(
    std::is_trivially_default_constructible_v<ConstructFromFactoryTag>);

constexpr auto kNullPlaceholder = NullPlaceholder::InternalUseOnly();
static_assert(
    std::is_same_v<decltype(kNullPlaceholder), const NullPlaceholder>);

static_assert(kIsInPlaceTag<std::in_place_t>);
static_assert(kIsInPlaceTag<std::in_place_type_t<int>>);
static_assert(kIsInPlaceTag<std::in_place_index_t<0>>);
static_assert(!kIsInPlaceTag<int>);
static_assert(!kIsInPlaceTag<Empty>);
static_assert(!kIsInPlaceTag<const std::in_place_t>);
static_assert(!kIsInPlaceTag<const std::in_place_t&>);

// ============================================================================
// pack_indexing.h tests
// ============================================================================

template <size_t I>
struct IndexedTag {};

static_assert(std::is_same_v<NthType<0, int>, int>);
static_assert(std::is_same_v<NthType<0, int, char, float>, int>);
static_assert(std::is_same_v<NthType<2, int, char, float>, float>);

// Test across 8-element chunk boundaries (indices 7, 8, 15, 16, 17).
#define _PW_TEST_PACK_18                                                     \
  IndexedTag<0>, IndexedTag<1>, IndexedTag<2>, IndexedTag<3>, IndexedTag<4>, \
      IndexedTag<5>, IndexedTag<6>, IndexedTag<7>, IndexedTag<8>,            \
      IndexedTag<9>, IndexedTag<10>, IndexedTag<11>, IndexedTag<12>,         \
      IndexedTag<13>, IndexedTag<14>, IndexedTag<15>, IndexedTag<16>,        \
      IndexedTag<17>

static_assert(std::is_same_v<NthType<7, _PW_TEST_PACK_18>, IndexedTag<7>>);
static_assert(std::is_same_v<NthType<8, _PW_TEST_PACK_18>, IndexedTag<8>>);
static_assert(std::is_same_v<NthType<15, _PW_TEST_PACK_18>, IndexedTag<15>>);
static_assert(std::is_same_v<NthType<16, _PW_TEST_PACK_18>, IndexedTag<16>>);
static_assert(std::is_same_v<NthType<17, _PW_TEST_PACK_18>, IndexedTag<17>>);
static_assert(
    std::is_same_v<SafeNthType<18, _PW_TEST_PACK_18>, InvalidTypeIndex>);
static_assert(std::is_same_v<SafeNthType<0>, InvalidTypeIndex>);
#undef _PW_TEST_PACK_18

static_assert(kUniqueTypeIndex<int> == kInvalidTypeIndex);
static_assert(kUniqueTypeIndex<int, int> == 0);
static_assert(kUniqueTypeIndex<char, int, char, float> == 1);
static_assert(kUniqueTypeIndex<double, int, char, float> == kInvalidTypeIndex);
static_assert(kUniqueTypeIndex<int, int, char, int> == kInvalidTypeIndex);
static_assert(kUniqueTypeIndex<float, int, char, float> == 2);

// ============================================================================
// maybe.h tests
// ============================================================================

struct NonDefaultTrivial {
  constexpr explicit NonDefaultTrivial(int v) : value(v) {}
  int value;
};

struct NonTrivialDtor {
  constexpr explicit NonTrivialDtor(int v) : value(v) {}
  PW_CONSTEXPR_CPP20 ~NonTrivialDtor() {}
  int value;
};

struct EvilAddressOf {
  int value;
  constexpr explicit EvilAddressOf(int v) : value(v) {}
  constexpr void operator&() const = delete;  // NOLINT(google-runtime-operator)
};

struct Immovable {
  int value = 7;

  constexpr Immovable() = default;
  constexpr explicit Immovable(int v) : value(v) {}
  Immovable(const Immovable&) = delete;
  Immovable& operator=(const Immovable&) = delete;
  Immovable(Immovable&&) = delete;
  Immovable& operator=(Immovable&&) = delete;
  ~Immovable() = default;
};

struct NonTrivialImmovable {
  int value = 7;
  int* destroyed = nullptr;

  constexpr NonTrivialImmovable() = default;
  constexpr explicit NonTrivialImmovable(int v, int* d = nullptr)
      : value(v), destroyed(d) {}
  NonTrivialImmovable(const NonTrivialImmovable&) = delete;
  NonTrivialImmovable& operator=(const NonTrivialImmovable&) = delete;
  NonTrivialImmovable(NonTrivialImmovable&&) = delete;
  NonTrivialImmovable& operator=(NonTrivialImmovable&&) = delete;
  ~NonTrivialImmovable() {
    if (destroyed != nullptr) {
      ++(*destroyed);
    }
  }
};

struct TrackedDefaultNonTrivial {
  inline static int destroyed = 0;
  int value;

  TrackedDefaultNonTrivial() = default;
  explicit constexpr TrackedDefaultNonTrivial(int v) : value(v) {}
  ~TrackedDefaultNonTrivial() { ++destroyed; }
};

struct GreedyCtor {
  int value = 0;

  constexpr GreedyCtor() : value(11) {}
  template <typename... Args>
  constexpr explicit GreedyCtor(Args&&...) : value(99) {}
  ~GreedyCtor() = default;
};

struct ConstAndRefMembers {
  const int constant;
  int& ref;

  constexpr ConstAndRefMembers(int c, int& r) : constant(c), ref(r) {}
  ~ConstAndRefMembers() = default;
};

struct DefaultCtorNonTrivialDtor {
  int x;
  PW_CONSTEXPR_CPP20 ~DefaultCtorNonTrivialDtor() {}
};

static_assert(!std::is_trivially_destructible_v<DefaultCtorNonTrivialDtor>);

inline int ReturnInt() { return 1; }
static_assert(!std::is_constructible_v<Maybe<NonDefaultTrivial>, ValueInitTag>);
static_assert(
    !std::is_constructible_v<Maybe<GreedyCtor>, ConstructFromFactoryTag>);
static_assert(
    !std::is_constructible_v<Maybe<GreedyCtor>, ConstructFromFactoryTag, int>);
static_assert(!std::is_constructible_v<Maybe<GreedyCtor>,
                                       ConstructFromFactoryTag,
                                       int,
                                       int>);
static_assert(!std::is_constructible_v<Maybe<GreedyCtor>,
                                       ConstructFromFactoryTag,
                                       decltype(&ReturnInt)>);

static_assert(sizeof(Maybe<int>) == sizeof(int));
static_assert(alignof(Maybe<int>) == alignof(int));
static_assert(sizeof(Maybe<NonDefaultTrivial>) == sizeof(NonDefaultTrivial));
static_assert(alignof(Maybe<NonDefaultTrivial>) == alignof(NonDefaultTrivial));
static_assert(sizeof(Maybe<NonTrivialDtor>) == sizeof(NonTrivialDtor));
static_assert(alignof(Maybe<NonTrivialDtor>) == alignof(NonTrivialDtor));
static_assert(sizeof(Maybe<ConstAndRefMembers>) == sizeof(ConstAndRefMembers));
static_assert(alignof(Maybe<ConstAndRefMembers>) ==
              alignof(ConstAndRefMembers));

static_assert(std::is_trivially_destructible_v<Maybe<int>>);
static_assert(std::is_trivially_copy_constructible_v<Maybe<int>>);
static_assert(std::is_trivially_move_constructible_v<Maybe<int>>);
static_assert(std::is_trivially_copy_assignable_v<Maybe<int>>);
static_assert(std::is_trivially_move_assignable_v<Maybe<int>>);
static_assert(std::is_trivially_copyable_v<Maybe<int>>);

static_assert(std::is_trivially_destructible_v<Maybe<NonDefaultTrivial>>);
static_assert(std::is_trivially_copyable_v<Maybe<NonDefaultTrivial>>);

static_assert(!std::is_trivially_destructible_v<Maybe<NonTrivialDtor>>);

PW_CONSTEXPR_TEST(MaybeTest, ConstructionAndCopyMove, {
  Maybe<int> m1(42);
  PW_TEST_EXPECT_EQ(m1.value, 42);

  Maybe<int> m2(m1);
  PW_TEST_EXPECT_EQ(m2.value, 42);

  Maybe<NonDefaultTrivial> m3(NullPlaceholder::InternalUseOnly());
  Maybe<NonDefaultTrivial> m4(77);
  PW_TEST_EXPECT_EQ(m4.value.value, 77);
  std::ignore = m3;
});

PW_CONSTEXPR_TEST(MaybeTest, ForwardsInPlaceToValue, {
  // Verify `std::in_place` is forwarded to `T` rather than swallowed by
  // `MaybeImpl`.
  Maybe<std::optional<int>> m_default(std::in_place);
  PW_TEST_EXPECT_TRUE(m_default.value.has_value());
  PW_TEST_EXPECT_EQ(*m_default.value, 0);

  Maybe<std::optional<int>> m_arg(std::in_place, 123);
  PW_TEST_EXPECT_TRUE(m_arg.value.has_value());
  PW_TEST_EXPECT_EQ(*m_arg.value, 123);
});

TEST(MaybeTest, ConstructAtAndInPlaceSwitch) {
  Maybe<NonDefaultTrivial> m(NullPlaceholder::InternalUseOnly());
  m.Construct(99);
  EXPECT_EQ(m.value.value, 99);

  EvilAddressOf obj(1);
  ConstructAt(obj, 42);
  EXPECT_EQ(obj.value, 42);

#if PW_NC_TEST(NullPlaceholderPrivateCtor)
  PW_NC_EXPECT_CLANG("calling a private constructor");
  PW_NC_EXPECT_GCC("is private within this context");
  NullPlaceholder tag{};
  std::ignore = tag;
#elif PW_NC_TEST(MaybeConstructWithRejectsWrongReturnType)
  PW_NC_EXPECT_CLANG("no matching member function for call to 'ConstructWith'");
  PW_NC_EXPECT_GCC("no matching function for call to");
  Maybe<NonDefaultTrivial> bad_maybe(NullPlaceholder::InternalUseOnly());
  bad_maybe.ConstructWith([] { return 42; });
#endif  // PW_NC_TEST
}

PW_CONSTEXPR_TEST_IF_CPP20(MaybeTest, ConstexprConstructInPlaceSwitch, {
  Maybe<NonDefaultTrivial> m1(NullPlaceholder::InternalUseOnly());
  m1.Construct(99);
  PW_TEST_EXPECT_EQ(m1.value.value, 99);

  Maybe<NonTrivialDtor> m2(NullPlaceholder::InternalUseOnly());
  m2.Construct(77);
  PW_TEST_EXPECT_EQ(m2.value.value, 77);
  m2.value.~NonTrivialDtor();
});

PW_CONSTEXPR_TEST(MaybeTest, ValueInitAndFactoryConstexpr, {
  Maybe<int> m_int(ValueInitTag{});
  PW_TEST_EXPECT_EQ(m_int.get(), 0);

  Maybe<Immovable> m_default(ValueInitTag{});
  PW_TEST_EXPECT_EQ(m_default.get().value, 7);

  Maybe<Immovable> m_factory(ConstructFromFactoryTag{},
                             [] { return Immovable(55); });
  PW_TEST_EXPECT_EQ(m_factory.get().value, 55);

  Maybe<GreedyCtor> m_greedy_default(ValueInitTag{});
  PW_TEST_EXPECT_EQ(m_greedy_default.get().value, 11);

  Maybe<GreedyCtor> m_greedy_factory(ConstructFromFactoryTag{},
                                     [] { return GreedyCtor(); });
  PW_TEST_EXPECT_EQ(m_greedy_factory.get().value, 11);
});

PW_CONSTEXPR_TEST_IF_CPP20(MaybeTest, NullPlaceholderSkipsNonTrivialDtor, {
  Maybe<DefaultCtorNonTrivialDtor> m(NullPlaceholder::InternalUseOnly());
  // `none` is the active union member when `T` is not trivially destructible.
  Empty active_empty = m.none;
  std::ignore = active_empty;
  m.Construct(DefaultCtorNonTrivialDtor{123});
  PW_TEST_EXPECT_EQ(m.get().x, 123);
  m.Destroy();
});

TEST(MaybeTest, NullPlaceholderRuntimeSkipsDestructor) {
  TrackedDefaultNonTrivial::destroyed = 0;
  {
    Maybe<TrackedDefaultNonTrivial> m(NullPlaceholder::InternalUseOnly());
    std::ignore = m;
  }
  EXPECT_EQ(TrackedDefaultNonTrivial::destroyed, 0);

  {
    Maybe<TrackedDefaultNonTrivial> m(NullPlaceholder::InternalUseOnly());
    m.Construct(7);
    EXPECT_EQ(m.get().value, 7);
    EXPECT_EQ(TrackedDefaultNonTrivial::destroyed, 0);
    m.Destroy();
    EXPECT_EQ(TrackedDefaultNonTrivial::destroyed, 1);
  }
  EXPECT_EQ(TrackedDefaultNonTrivial::destroyed, 1);
}

TEST(MaybeTest, ConstructWithImmovableZeroMoves) {
  int destroyed = 0;
  Maybe<NonTrivialImmovable> m(NullPlaceholder::InternalUseOnly());
  m.ConstructWith([&] { return NonTrivialImmovable(42, &destroyed); });
  const auto& cm = m;
  EXPECT_EQ(m.get().value, 42);
  EXPECT_EQ(cm.get().value, 42);
  EXPECT_EQ(m.ptr(), std::addressof(m.get()));
  EXPECT_EQ(cm.ptr(), std::addressof(cm.get()));
  EXPECT_EQ(destroyed, 0);
  m.Destroy();
  EXPECT_EQ(destroyed, 1);

  m.ConstructWith([&] { return NonTrivialImmovable(84, &destroyed); });
  EXPECT_EQ(m.get().value, 84);
  m.Destroy();
  EXPECT_EQ(destroyed, 2);
}

TEST(MaybeTest, EvilAddressOfSupport) {
  Maybe<EvilAddressOf> m(NullPlaceholder::InternalUseOnly());
  m.Construct(10);
  const auto& cm = m;
  EXPECT_EQ(m.get().value, 10);
  EXPECT_EQ(cm.get().value, 10);
  EXPECT_EQ(m.ptr(), std::addressof(m.get()));
  EXPECT_EQ(cm.ptr(), std::addressof(cm.get()));
  m.Destroy();

  m.ConstructWith([] { return EvilAddressOf(20); });
  EXPECT_EQ(m.get().value, 20);
  m.Destroy();
}

TEST(MaybeTest, DestroyAndReconstructConstAndRefMembers) {
  int a = 10;
  int b = 20;
  Maybe<ConstAndRefMembers> m(1, a);
  EXPECT_EQ(m.get().constant, 1);
  EXPECT_EQ(&m.get().ref, &a);
  EXPECT_EQ(m.get().ref, 10);

  m.Destroy();
  m.Construct(2, b);
  EXPECT_EQ(m.get().constant, 2);
  EXPECT_EQ(&m.get().ref, &b);
  EXPECT_EQ(m.get().ref, 20);

  m.Destroy();
  m.ConstructWith([&] { return ConstAndRefMembers(3, a); });
  EXPECT_EQ(m.get().constant, 3);
  EXPECT_EQ(&m.get().ref, &a);
  m.Destroy();
}

// ============================================================================
// special_members.h tests
// ============================================================================

struct NonConstDeletedCopy {
  int value = 0;
  NonConstDeletedCopy(NonConstDeletedCopy&) = delete;
  NonConstDeletedCopy& operator=(NonConstDeletedCopy&) = delete;
  NonConstDeletedCopy(NonConstDeletedCopy&&) = default;
  NonConstDeletedCopy& operator=(NonConstDeletedCopy&&) = default;
};

static_assert(kAllTriviallyDestructible<int, float>);
static_assert(!kAllTriviallyDestructible<int, Counter>);

static_assert(kMoveCtorTrait<int, float> == SpecialMemberTrait::kTrivial);
static_assert(kMoveCtorTrait<int, Counter> == SpecialMemberTrait::kNonTrivial);
static_assert(kMoveCtorTrait<int, CopyOnly> == SpecialMemberTrait::kDeleted);

static_assert(kCopyCtorTrait<int, float> == SpecialMemberTrait::kTrivial);
static_assert(kCopyCtorTrait<int, Counter> == SpecialMemberTrait::kNonTrivial);
static_assert(kCopyCtorTrait<int, MoveOnly> == SpecialMemberTrait::kDeleted);

static_assert(kMoveAssignTrait<int, float> == SpecialMemberTrait::kTrivial);
static_assert(kMoveAssignTrait<int, Counter> ==
              SpecialMemberTrait::kNonTrivial);
static_assert(kMoveAssignTrait<int, CopyOnly> == SpecialMemberTrait::kDeleted);

static_assert(kCopyAssignTrait<int, float> == SpecialMemberTrait::kTrivial);
static_assert(kCopyAssignTrait<int, Counter> ==
              SpecialMemberTrait::kNonTrivial);
static_assert(kCopyAssignTrait<int, MoveOnly> == SpecialMemberTrait::kDeleted);

template <typename T>
struct TestStorageBase {
  int value = 0;
  int copy_ctors = 0;
  int move_ctors = 0;
  int copy_assigns = 0;
  int move_assigns = 0;

  constexpr TestStorageBase() = default;
  constexpr explicit TestStorageBase(ConstructFromTag,
                                     const TestStorageBase& other) noexcept
      : value(other.value), copy_ctors(other.copy_ctors + 1) {}
  constexpr explicit TestStorageBase(ConstructFromTag,
                                     TestStorageBase&& other) noexcept
      : value(other.value), move_ctors(other.move_ctors + 1) {}
  constexpr explicit TestStorageBase(int v) : value(v) {}

  PW_CONSTEXPR_CPP20 void Destroy() noexcept {}

  constexpr void AssignFrom(const TestStorageBase& other) noexcept {
    value = other.value;
    ++copy_assigns;
  }

  constexpr void AssignFrom(TestStorageBase&& other) noexcept {
    value = other.value;
    ++move_assigns;
  }
};

template <typename... Ts>
using TestContainer = SelectSpecialMembers<TestStorageBase<void>, Ts...>;

static_assert(std::is_trivially_destructible_v<TestContainer<int>>);
static_assert(std::is_trivially_copy_constructible_v<TestContainer<int>>);
static_assert(std::is_trivially_move_constructible_v<TestContainer<int>>);
static_assert(std::is_trivially_copy_assignable_v<TestContainer<int>>);
static_assert(std::is_trivially_move_assignable_v<TestContainer<int>>);
static_assert(std::is_trivially_copyable_v<TestContainer<int>>);

static_assert(!std::is_trivially_destructible_v<TestContainer<Counter>>);
static_assert(!std::is_trivially_copy_constructible_v<TestContainer<Counter>>);
static_assert(std::is_copy_constructible_v<TestContainer<Counter>>);
static_assert(std::is_move_constructible_v<TestContainer<Counter>>);
static_assert(std::is_copy_assignable_v<TestContainer<Counter>>);
static_assert(std::is_move_assignable_v<TestContainer<Counter>>);

static_assert(!std::is_copy_constructible_v<TestContainer<MoveOnly>>);
static_assert(!std::is_copy_assignable_v<TestContainer<MoveOnly>>);
static_assert(std::is_move_constructible_v<TestContainer<MoveOnly>>);
static_assert(std::is_move_assignable_v<TestContainer<MoveOnly>>);

static_assert(std::is_copy_constructible_v<TestContainer<CopyOnly>>);
static_assert(std::is_copy_assignable_v<TestContainer<CopyOnly>>);
// Move construction falls back to copy when copy is enabled and move is
// deleted, while MoveAssignLayer explicitly deletes move assignment at the
// outer layer unless wrapped by a derived class with `= default`.
static_assert(std::is_move_constructible_v<TestContainer<CopyOnly>>);
static_assert(!std::is_move_assignable_v<TestContainer<CopyOnly>>);

static_assert(!std::is_copy_constructible_v<TestContainer<CopyOnly, MoveOnly>>);
static_assert(!std::is_move_constructible_v<TestContainer<CopyOnly, MoveOnly>>);
static_assert(!std::is_copy_assignable_v<TestContainer<CopyOnly, MoveOnly>>);
static_assert(!std::is_move_assignable_v<TestContainer<CopyOnly, MoveOnly>>);

static_assert(
    !std::is_copy_constructible_v<TestContainer<NonConstDeletedCopy>>);
static_assert(
    std::is_trivially_move_constructible_v<TestContainer<NonConstDeletedCopy>>);
static_assert(!std::is_copy_assignable_v<TestContainer<NonConstDeletedCopy>>);
static_assert(
    std::is_trivially_move_assignable_v<TestContainer<NonConstDeletedCopy>>);

PW_CONSTEXPR_TEST_IF_CPP20(SpecialMembersTest, NonTrivialHooks, {
  using Box = TestContainer<Counter>;
  Box a(10);
  Box b(a);
  PW_TEST_EXPECT_EQ(b.value, 10);
  PW_TEST_EXPECT_EQ(b.copy_ctors, 1);

  Box c(std::move(b));
  PW_TEST_EXPECT_EQ(c.value, 10);
  PW_TEST_EXPECT_EQ(c.move_ctors, 1);

  Box d(20);
  d = a;
  PW_TEST_EXPECT_EQ(d.value, 10);
  PW_TEST_EXPECT_EQ(d.copy_assigns, 1);

  // Self-copy assignment is guarded by CopyAssignLayer.
  const Box& d_ref = d;
  d = d_ref;
  PW_TEST_EXPECT_EQ(d.copy_assigns, 1);

  // Self-move assignment is guarded by MoveAssignLayer.
  Box& d_mut_ref = d;
  d = std::move(d_mut_ref);
  PW_TEST_EXPECT_EQ(d.move_assigns, 0);
});

PW_CONSTEXPR_TEST(SpecialMembersTest, ConstexprCpp17NonTrivialHooks, {
  using ConstexprBox =
      SelectConstexprSpecialMembers<TestStorageBase<void>, CopyOnly>;
  ConstexprBox a(10);
  ConstexprBox b(a);
  PW_TEST_EXPECT_EQ(b.value, 10);
  PW_TEST_EXPECT_EQ(b.copy_ctors, 1);

  ConstexprBox c(20);
  c = a;
  PW_TEST_EXPECT_EQ(c.value, 10);
  PW_TEST_EXPECT_EQ(c.copy_assigns, 1);

  using ConstexprMoveBox =
      SelectConstexprSpecialMembers<TestStorageBase<void>, TrivialMoveOnly>;
  ConstexprMoveBox m1(10);
  ConstexprMoveBox m2(std::move(m1));
  PW_TEST_EXPECT_EQ(m2.value, 10);
  PW_TEST_EXPECT_EQ(m2.move_ctors, 1);

  ConstexprMoveBox m3(20);
  m3 = std::move(m2);
  PW_TEST_EXPECT_EQ(m3.value, 10);
  PW_TEST_EXPECT_EQ(m3.move_assigns, 1);
});

}  // namespace

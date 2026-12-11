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

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "pw_allocator/allocator.h"
#include "pw_allocator/deallocator.h"
#include "pw_allocator/testing.h"
#include "pw_bytes/span.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_containers/deque.h"
#include "pw_containers/dynamic_deque.h"
#include "pw_containers/dynamic_hash_map.h"
#include "pw_containers/dynamic_map.h"
#include "pw_containers/dynamic_ptr_vector.h"
#include "pw_containers/dynamic_vector.h"
#include "pw_containers/filtered_view.h"
#include "pw_containers/flat_map.h"
#include "pw_containers/forward_list.h"
#include "pw_containers/inline_deque.h"
#include "pw_containers/inline_var_len_entry_queue.h"
#include "pw_containers/inline_vector.h"
#include "pw_containers/internal/pod_deque_internal.h"
#include "pw_containers/intrusive_forward_list.h"
#include "pw_containers/intrusive_list.h"
#include "pw_containers/intrusive_map.h"
#include "pw_containers/lock_free_spsc_queue.h"
#include "pw_containers/optional_tuple.h"
#include "pw_containers/queue.h"
#include "pw_containers/var_len_entry_queue.h"
#include "pw_preprocessor/compiler.h"
#include "pw_span/span.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::Allocator;
using pw::Deallocator;
using pw::DynamicDeque;
using pw::DynamicHashMap;
using pw::DynamicMap;
using pw::DynamicPtrVector;
using pw::DynamicVector;
using pw::FixedDeque;
using pw::FixedLockFreeSpscQueue;
using pw::ForwardList;
using pw::InlineVarLenEntryQueue;
using pw::InlineVector;
using pw::IntrusiveList;
using pw::IntrusiveMap;
using pw::allocator::test::AllocatorForTest;
using pw::containers::FilteredView;

struct NonPod {
  explicit NonPod(int v) : value(v) {}
  ~NonPod() {}
  int value;
};

struct ListItem : public IntrusiveList<ListItem>::Item {
  explicit ListItem(int v) : value(v) {}
  int value;
};

struct MapItem : public IntrusiveMap<int, MapItem>::Pair {
  explicit MapItem(int k, int v)
      : IntrusiveMap<int, MapItem>::Pair(k), value(v) {}
  int value;
};

#if defined(__clang__) && defined(__has_warning)
#if __has_warning("-Wlifetime-safety")
#define _PW_HAS_LIFETIME_SAFETY 1
PW_MODIFY_DIAGNOSTICS_PUSH();
PW_MODIFY_DIAGNOSTIC_CLANG(error, "-Wlifetime-safety");
#else
#define _PW_HAS_LIFETIME_SAFETY 0
#endif
#else
#define _PW_HAS_LIFETIME_SAFETY 0
#endif

// Positive tests: valid patterns must compile with 0 lifetime diagnostics.
Allocator& GetAllocatorFromLocalDynamicVector(Allocator& alloc) {
  DynamicVector<int> vec(alloc);
  return vec.get_allocator();
}

Allocator& GetAllocatorFromLocalDynamicHashMap(Allocator& alloc) {
  DynamicHashMap<int, int> map(alloc);
  return map.get_allocator();
}

Allocator& GetAllocatorFromLocalDynamicMap(Allocator& alloc) {
  DynamicMap<int, int> map(alloc);
  return map.get_allocator();
}

Allocator& GetAllocatorFromLocalDynamicPtrVector(Allocator& alloc) {
  DynamicPtrVector<int> vec(alloc);
  return vec.get_allocator();
}

Allocator& GetAllocatorFromLocalDynamicDeque(Allocator& alloc) {
  DynamicDeque<int> deque(alloc);
  return deque.get_allocator();
}

Allocator& GetAllocatorFromLocalForwardList(Allocator& alloc) {
  ForwardList<int> list(alloc);
  return list.get_allocator();
}

Deallocator* GetDeallocatorFromLocalSpscQueue(Allocator& alloc) {
  auto queue = FixedLockFreeSpscQueue<int>::Allocate(alloc, 4);
  return queue.deallocator();
}

TEST(ContainersLifetimeTest, ValidDynamicContainerAllocatorsAndDeallocator) {
  AllocatorForTest<1024> alloc;
  EXPECT_EQ(&GetAllocatorFromLocalDynamicVector(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalDynamicHashMap(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalDynamicMap(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalDynamicPtrVector(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalDynamicDeque(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalForwardList(alloc), &alloc);
  EXPECT_EQ(GetDeallocatorFromLocalSpscQueue(alloc), &alloc);
}

TEST(ContainersLifetimeTest, ValidVarLenEntryQueueIteration) {
  InlineVarLenEntryQueue<16> queue;
  const std::array<std::byte, 3> entry_bytes = {
      std::byte{1}, std::byte{2}, std::byte{3}};
  queue.push(entry_bytes);
  size_t total = 0;
  for (auto entry : queue) {
    for (std::byte b : entry) {
      total += std::to_integer<size_t>(b);
    }
  }
  EXPECT_EQ(total, 6u);
}

TEST(ContainersLifetimeTest, ValidIteratorArithmeticAndConstConversions) {
  InlineVector<int, 4> vec = {10, 20, 30};
  auto vec_it = vec.begin();
  InlineVector<int, 4>::const_iterator vec_cit = vec_it + 1;
  EXPECT_EQ(*vec_cit, 20);
  EXPECT_EQ(*(1 + vec_it), 20);
  EXPECT_EQ(*(vec_cit - 1), 10);

  FixedDeque<int, 4> deque;
  deque.assign({10, 20, 30});
  auto dq_it = deque.begin();
  FixedDeque<int, 4>::const_iterator dq_cit = dq_it + 1;
  EXPECT_EQ(*dq_cit, 20);
  EXPECT_EQ(*(1 + dq_it), 20);
  EXPECT_EQ(*(dq_cit - 1), 10);

  AllocatorForTest<512> alloc;
  DynamicPtrVector<int> ptr_vec(alloc);
  ptr_vec.push_back(10);
  ptr_vec.push_back(20);
  ptr_vec.push_back(30);
  auto pv_it = ptr_vec.begin();
  DynamicPtrVector<int>::const_iterator pv_cit = pv_it + 1;
  EXPECT_EQ(*pv_cit, 20);
  EXPECT_EQ(*(1 + pv_it), 20);
  EXPECT_EQ(*(pv_cit - 1), 10);
}

TEST(ContainersLifetimeTest, ValidFilteredViewRangeFor) {
  InlineVector<int, 4> vec = {1, 2, 3, 4};
  auto is_even = [](int x) { return x % 2 == 0; };
  int sum = 0;
  for (int v :
       FilteredView<InlineVector<int, 4>, decltype(is_even)>(vec, is_even)) {
    sum += v;
  }
  EXPECT_EQ(sum, 6);

  auto gt_two = [](int x) { return x > 2; };
  FilteredView<InlineVector<int, 4>, decltype(gt_two)> view(vec, gt_two);
  int sum2 = 0;
  for (int v : view) {
    sum2 += v;
  }
  EXPECT_EQ(sum2, 7);
}

struct FlatMapStringViewMember {
  FlatMapStringViewMember() {}
  pw::containers::FlatMap<std::string_view, std::string_view, 1> map{
      {{{"foo", "bar"}}}};
};

TEST(ContainersLifetimeTest, ValidFlatMapStringViewMember) {
  FlatMapStringViewMember holder;
  EXPECT_EQ(holder.map.at("foo"), "bar");
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingPodDequeFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingPodDequeFront() {
  FixedDeque<int, 4> d;
  d.assign({1, 2});
  return d.front();
}
#elif PW_NC_TEST(ReturnDanglingPodDequeBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] FixedDeque<int, 4>::iterator ReturnDanglingPodDequeBegin() {
  FixedDeque<int, 4> d;
  d.assign({1, 2});
  return d.begin();
}
#elif PW_NC_TEST(ReturnDanglingPodDequeContiguousData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::pair<pw::span<int>, pw::span<int> >
ReturnDanglingPodDequeContiguousData() {
  FixedDeque<int, 4> d;
  d.assign({1, 2});
  return d.contiguous_data();
}
#elif PW_NC_TEST(ReturnDanglingPodDequeInsert)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] FixedDeque<int, 4>::iterator ReturnDanglingPodDequeInsert() {
  FixedDeque<int, 4> d;
  return d.insert(d.begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingPodDequeLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::containers::internal::PodDeque<int>
ReturnDanglingPodDequeLocalBuffer() {
  std::array<std::byte, 64> buf;
  return pw::containers::internal::PodDeque<int>(pw::ByteSpan(buf));
}
#elif PW_NC_TEST(ReturnDanglingNonPodDequeFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] NonPod& ReturnDanglingNonPodDequeFront() {
  FixedDeque<NonPod, 4> d;
  d.emplace_back(1);
  return d.front();
}
#elif PW_NC_TEST(ReturnDanglingInlineVectorData)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int* ReturnDanglingInlineVectorData() {
  InlineVector<int, 4> v = {1, 2};
  return v.data();
}
#elif PW_NC_TEST(ReturnDanglingInlineVectorEmplace)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineVector<int, 4>::iterator
ReturnDanglingInlineVectorEmplace() {
  InlineVector<int, 4> v;
  return v.emplace(v.begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingDynamicVectorInsert)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] DynamicVector<int>::iterator ReturnDanglingDynamicVectorInsert(
    Allocator& alloc) {
  DynamicVector<int> v(alloc);
  return v.insert(v.begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingDynamicVectorEmplace)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] DynamicVector<int>::iterator
ReturnDanglingDynamicVectorEmplace(Allocator& alloc) {
  DynamicVector<int> v(alloc);
  return v.emplace(v.begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingOptionalTupleEmplace)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingOptionalTupleEmplace() {
  pw::OptionalTuple<int> t;
  return t.emplace<0>(1);
}
#elif PW_NC_TEST(ReturnDanglingInlineDequeErase)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::InlineDeque<int, 4>::iterator
ReturnDanglingInlineDequeErase() {
  pw::InlineDeque<int, 4> d = {1, 2};
  return d.erase(d.begin());
}
#elif PW_NC_TEST(ReturnDanglingDynamicDequeInsert)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] DynamicDeque<int>::iterator ReturnDanglingDynamicDequeInsert(
    Allocator& alloc) {
  DynamicDeque<int> d(alloc);
  return d.insert(d.begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingFlatMapEqualRange)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::pair<pw::containers::FlatMap<int, int, 1>::const_iterator,
                           pw::containers::FlatMap<int, int, 1>::const_iterator>
ReturnDanglingFlatMapEqualRange() {
  pw::containers::FlatMap<int, int, 1> m(pw::containers::Pair{1, 2});
  return m.equal_range(1);
}
#elif PW_NC_TEST(ReturnDanglingDynamicMapEqualRange)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::pair<DynamicMap<int, int>::iterator,
                           DynamicMap<int, int>::iterator>
ReturnDanglingDynamicMapEqualRange(Allocator& alloc) {
  DynamicMap<int, int> m(alloc);
  return m.equal_range(1);
}
#elif PW_NC_TEST(ReturnDanglingDynamicHashMapEqualRange)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::pair<DynamicHashMap<int, int>::iterator,
                           DynamicHashMap<int, int>::iterator>
ReturnDanglingDynamicHashMapEqualRange(Allocator& alloc) {
  DynamicHashMap<int, int> m(alloc);
  return m.equal_range(1);
}
#elif PW_NC_TEST(ReturnDanglingDynamicMapNodeKey)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const int& ReturnDanglingDynamicMapNodeKey() {
  DynamicMap<int, int>::Node node(1, 2);
  return node.key();
}
#elif PW_NC_TEST(ReturnDanglingDynamicMapNodeMapped)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingDynamicMapNodeMapped() {
  DynamicMap<int, int>::Node node(1, 2);
  return node.mapped();
}
#elif PW_NC_TEST(ReturnDanglingIntrusiveForwardListItem)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingIntrusiveForwardListItem() {
  pw::IntrusiveForwardListItem<int> item(1);
  return item.item();
}
#elif PW_NC_TEST(ReturnDanglingVarLenQueueFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineVarLenEntryQueue<8>::value_type
ReturnDanglingVarLenQueueFront() {
  InlineVarLenEntryQueue<8> q;
  return q.front();
}
#elif PW_NC_TEST(ReturnDanglingVarLenQueueContiguousRawStorage)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] std::pair<pw::ConstByteSpan, pw::ConstByteSpan>
ReturnDanglingVarLenQueueContiguousRawStorage() {
  InlineVarLenEntryQueue<8> q;
  return q.contiguous_raw_storage();
}
#elif PW_NC_TEST(ReturnDanglingVarLenQueueDering)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::ConstByteSpan ReturnDanglingVarLenQueueDering() {
  InlineVarLenEntryQueue<8> q;
  return q.dering();
}
#elif PW_NC_TEST(ReturnDanglingVarLenEntryBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineVarLenEntryQueue<8>::value_type::iterator
ReturnDanglingVarLenEntryBegin(InlineVarLenEntryQueue<8>& q) {
  auto entry = q.front();
  return entry.begin();
}
#elif PW_NC_TEST(ReturnDanglingVarLenQueueIteratorDeref)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const InlineVarLenEntryQueue<8>::value_type&
ReturnDanglingVarLenQueueIteratorDeref(InlineVarLenEntryQueue<8>& q) {
  auto it = q.begin();
  return *it;
}
#elif PW_NC_TEST(ReturnDanglingVarLenQueueIteratorArrow)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const InlineVarLenEntryQueue<8>::value_type*
ReturnDanglingVarLenQueueIteratorArrow(InlineVarLenEntryQueue<8>& q) {
  auto it = q.begin();
  return it.operator->();
}
#elif PW_NC_TEST(ReturnDanglingInlineVarLenQueueInitArray)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineVarLenEntryQueue<>&
ReturnDanglingInlineVarLenQueueInitArray() {
  uint32_t arr[8];
  return InlineVarLenEntryQueue<>::Init(arr);
}
#elif PW_NC_TEST(ReturnDanglingInlineVarLenQueueInitPtrSize)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] InlineVarLenEntryQueue<>&
ReturnDanglingInlineVarLenQueueInitPtrSize() {
  uint32_t arr[8];
  return InlineVarLenEntryQueue<>::Init(arr, 8);
}
#elif PW_NC_TEST(ReturnDanglingVarLenEntryQueueLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::VarLenEntryQueue
ReturnDanglingVarLenEntryQueueLocalBuffer() {
  std::array<std::byte, 32> buf;
  return pw::VarLenEntryQueue(buf);
}
#elif PW_NC_TEST(ReturnDanglingFilteredViewLocalContainer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] auto ReturnDanglingFilteredViewLocalContainer() {
  InlineVector<int, 4> v = {1, 2, 3};
  bool (*pred)(int) = [](int x) { return x > 0; };
  return FilteredView<InlineVector<int, 4>, bool (*)(int)>(v, pred).begin();
}
#elif PW_NC_TEST(ReturnDanglingFilteredViewTemporary)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] auto ReturnDanglingFilteredViewTemporary(
    const InlineVector<int, 4>& v) {
  bool (*pred)(int) = [](int x) { return x > 0; };
  return FilteredView<InlineVector<int, 4>, bool (*)(int)>(v, pred).begin();
}
#elif PW_NC_TEST(ReturnDanglingQueueLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::Queue<int> ReturnDanglingQueueLocalBuffer() {
  std::array<std::byte, 64> buf;
  return pw::Queue<int>(buf);
}
#elif PW_NC_TEST(ReturnDanglingFixedQueueLocalAllocator)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::FixedQueue<int> ReturnDanglingFixedQueueLocalAllocator() {
  AllocatorForTest<256> alloc;
  return pw::FixedQueue<int>::Allocate(alloc, 4);
}
#elif PW_NC_TEST(ReturnDanglingForwardListFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingForwardListFront(Allocator& alloc) {
  ForwardList<int> list(alloc);
  list.push_front(1);
  return list.front();
}
#elif PW_NC_TEST(ReturnDanglingForwardListBegin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ForwardList<int>::iterator ReturnDanglingForwardListBegin(
    Allocator& alloc) {
  ForwardList<int> list(alloc);
  return list.begin();
}
#elif PW_NC_TEST(ReturnDanglingForwardListInsertAfter)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ForwardList<int>::iterator
ReturnDanglingForwardListInsertAfter(Allocator& alloc) {
  ForwardList<int> list(alloc);
  return list.insert_after(list.before_begin(), 1);
}
#elif PW_NC_TEST(ReturnDanglingForwardListLocalAllocator)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] ForwardList<int> ReturnDanglingForwardListLocalAllocator() {
  AllocatorForTest<256> alloc;
  return ForwardList<int>(alloc);
}
#elif PW_NC_TEST(ReturnDanglingSpscQueueFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingSpscQueueFront() {
  FixedLockFreeSpscQueue<int, 4> q;
  q.push(1);
  return q.front();
}
#elif PW_NC_TEST(ReturnDanglingSpscQueueBeginWrite)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::LockFreeSpscQueue<int>::WriteTransaction
ReturnDanglingSpscQueueBeginWrite() {
  FixedLockFreeSpscQueue<int, 4> q;
  return q.BeginWrite();
}
#elif PW_NC_TEST(ReturnDanglingSpscWriteTxContiguousSpace)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::span<int> ReturnDanglingSpscWriteTxContiguousSpace(
    pw::LockFreeSpscQueue<int>& q) {
  auto tx = q.BeginWrite();
  return tx.contiguous_space();
}
#elif PW_NC_TEST(ReturnDanglingSpscReadTxFront)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingSpscReadTxFront(
    pw::LockFreeSpscQueue<int>& q) {
  auto tx = q.BeginRead();
  return tx.front();
}
#elif PW_NC_TEST(ReturnDanglingSpscQueueLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::LockFreeSpscQueue<int>
ReturnDanglingSpscQueueLocalBuffer() {
  std::array<std::byte, 64> buf;
  return pw::LockFreeSpscQueue<int>(buf);
}
#elif PW_NC_TEST(ReturnDanglingFixedSpscQueueLocalAllocator)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] FixedLockFreeSpscQueue<int>
ReturnDanglingFixedSpscQueueLocalAllocator() {
  AllocatorForTest<256> alloc;
  return FixedLockFreeSpscQueue<int>::Allocate(alloc, 4);
}
#endif  // PW_NC_TEST

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeIntrusiveListIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeIntrusiveListIterator(ListItem& item) {
  IntrusiveList<ListItem>::iterator it;
  {
    IntrusiveList<ListItem> list;
    list.push_front(item);
    it = list.begin();
  }
  return it->value;
}
#elif PW_NC_TEST(UseAfterScopeIntrusiveMapIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeIntrusiveMapIterator(MapItem& item) {
  IntrusiveMap<int, MapItem>::iterator it;
  {
    IntrusiveMap<int, MapItem> map;
    map.insert(item);
    it = map.begin();
  }
  return it->value;
}
#elif PW_NC_TEST(UseAfterScopeInlineVectorIterator)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeInlineVectorIterator() {
  InlineVector<int, 4>::iterator it;
  {
    InlineVector<int, 4> v = {1, 2};
    it = v.begin();
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeInlineVectorIteratorArithmetic)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeInlineVectorIteratorArithmetic() {
  InlineVector<int, 4>::iterator it;
  {
    InlineVector<int, 4> v = {1, 2};
    it = v.begin() + 1;
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeInlineVectorConstPtrIteratorConversion)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeInlineVectorConstPtrIteratorConversion() {
  InlineVector<int, 4>::const_iterator cit;
  {
    InlineVector<int, 4> v = {1, 2};
    InlineVector<int, 4>::iterator it = v.begin();
    cit = it;
  }
  return *cit;
}
#elif PW_NC_TEST(UseAfterScopeDynamicPtrVectorIteratorArithmetic)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeDynamicPtrVectorIteratorArithmetic(
    Allocator& alloc) {
  DynamicPtrVector<int>::iterator it;
  {
    DynamicPtrVector<int> v(alloc);
    v.push_back(1);
    v.push_back(2);
    it = v.begin() + 1;
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeFixedDequeIteratorArithmetic)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeFixedDequeIteratorArithmetic() {
  FixedDeque<int, 4>::iterator it;
  {
    FixedDeque<int, 4> d;
    d.assign({1, 2});
    it = d.begin() + 1;
  }
  return *it;
}
#elif PW_NC_TEST(UseAfterScopeVarLenEntryBegin)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] std::byte UseAfterScopeVarLenEntryBegin(
    InlineVarLenEntryQueue<8>& q) {
  InlineVarLenEntryQueue<8>::value_type::iterator it;
  {
    auto entry = q.front();
    it = entry.begin();
  }
  return *it;
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace

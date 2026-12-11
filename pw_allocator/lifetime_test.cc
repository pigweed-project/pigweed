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

#include "pw_allocator/allocator.h"
#include "pw_allocator/best_fit.h"
#include "pw_allocator/bump_allocator.h"
#include "pw_allocator/chunk_pool.h"
#include "pw_allocator/config.h"
#include "pw_allocator/origin_allocator.h"
#include "pw_allocator/pmr_allocator.h"
#include "pw_allocator/shared_ptr.h"
#include "pw_allocator/synchronized_allocator.h"
#include "pw_allocator/tagging_allocator.h"
#include "pw_allocator/testing.h"
#include "pw_allocator/tracking_allocator.h"
#include "pw_allocator/unique_ptr.h"
#include "pw_allocator/weak_ptr.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_preprocessor/compiler.h"
#include "pw_sync/borrow.h"
#include "pw_sync/no_lock.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::Allocator;
using pw::Deallocator;
using pw::UniquePtr;
using pw::allocator::Layout;
using pw::allocator::PmrAllocator;
using pw::allocator::SynchronizedAllocator;
using pw::allocator::test::AllocatorForTest;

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
void* AllocateThroughSynchronizedBorrow(
    SynchronizedAllocator<pw::sync::NoLock>& synced, Layout layout) {
  auto borrowed = synced.Borrow();
  return borrowed->Allocate(layout);
}

void* AllocateThroughBorrowable(
    pw::sync::Borrowable<Allocator, pw::sync::NoLock>& borrowable,
    Layout layout) {
  auto borrowed = borrowable.acquire();
  return borrowed->Allocate(layout);
}

Deallocator* GetDeallocatorFromLocalUniquePtr(Allocator& alloc) {
  UniquePtr<int> ptr = alloc.MakeUnique<int>(42);
  return ptr.deallocator();
}

Allocator& GetAllocatorFromLocalPmr(Allocator& alloc) {
  PmrAllocator pmr(alloc);
  return pmr.allocator();
}

#if PW_ALLOCATOR_HAS_ATOMICS
pw::WeakPtr<int> MakeWeakFromValueSharedPtr(pw::SharedPtr<int> sp) {
  return pw::WeakPtr<int>(sp);
}

// SharedPtr intentionally omits PW_ATTRIBUTE_OWNER and
// PW_ATTRIBUTE_LIFETIME_BOUND on dereference accessors (matching
// std::shared_ptr), since shared ownership or FFI refcount transfers may keep
// the pointee alive past a local SharedPtr's scope.
int* GetFromValueSharedPtr(pw::SharedPtr<int> sp) { return sp.get(); }
#endif  // PW_ALLOCATOR_HAS_ATOMICS

TEST(AllocatorLifetimeTest, ValidAllocatorAndSmartPointerPatterns) {
  AllocatorForTest<512> alloc;
  SynchronizedAllocator<pw::sync::NoLock> synced(alloc);
  void* ptr1 = AllocateThroughSynchronizedBorrow(synced, Layout::Of<int>());
  ASSERT_NE(ptr1, nullptr);
  synced.Deallocate(ptr1);

  pw::sync::NoLock lock;
  pw::sync::Borrowable<Allocator, pw::sync::NoLock> borrowable(alloc, lock);
  void* ptr2 = AllocateThroughBorrowable(borrowable, Layout::Of<int>());
  ASSERT_NE(ptr2, nullptr);
  alloc.Deallocate(ptr2);

  EXPECT_EQ(GetDeallocatorFromLocalUniquePtr(alloc), &alloc);
  EXPECT_EQ(&GetAllocatorFromLocalPmr(alloc), &alloc);

#if PW_ALLOCATOR_HAS_ATOMICS
  auto sp = alloc.MakeShared<int>(7);
  auto wp = MakeWeakFromValueSharedPtr(sp);
  EXPECT_FALSE(wp.expired());
  EXPECT_EQ(GetFromValueSharedPtr(sp), sp.get());
#endif  // PW_ALLOCATOR_HAS_ATOMICS
}

#if PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if PW_NC_TEST(ReturnDanglingUniquePtrGet)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int* ReturnDanglingUniquePtrGet(Allocator& alloc) {
  UniquePtr<int> ptr = alloc.MakeUnique<int>(1);
  return ptr.get();
}
#elif PW_NC_TEST(ReturnDanglingUniquePtrDeref)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingUniquePtrDeref(Allocator& alloc) {
  UniquePtr<int> ptr = alloc.MakeUnique<int>(1);
  return *ptr;
}
#elif PW_NC_TEST(ReturnDanglingUniquePtrArrow)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
struct Holder {
  int value;
};
[[maybe_unused]] int* ReturnDanglingUniquePtrArrow(Allocator& alloc) {
  UniquePtr<Holder> ptr = alloc.MakeUnique<Holder>(Holder{1});
  return &ptr->value;
}
#elif PW_NC_TEST(ReturnDanglingUniquePtrSubscript)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int& ReturnDanglingUniquePtrSubscript(Allocator& alloc) {
  UniquePtr<int[]> ptr = alloc.MakeUnique<int[]>(4);
  return ptr[0];
}
#elif PW_NC_TEST(ReturnDanglingPmrResource)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::pmr::memory_resource* ReturnDanglingPmrResource(
    Allocator& alloc) {
  PmrAllocator pmr(alloc);
  return pmr.resource();
}
#elif PW_NC_TEST(ReturnDanglingDeallocatorCapabilities)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const Deallocator::Capabilities&
ReturnDanglingDeallocatorCapabilities() {
  std::array<std::byte, 256> buf;
  pw::allocator::BestFitAllocator<> alloc(buf);
  return alloc.capabilities();
}
#elif PW_NC_TEST(ReturnDanglingPoolLayout)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const Layout& ReturnDanglingPoolLayout() {
  std::array<std::byte, 64> buf;
  pw::allocator::ChunkPool pool(buf, Layout::Of<int>());
  return pool.layout();
}
#elif PW_NC_TEST(ReturnDanglingBlockAllocatorBlocks)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::allocator::BestFitAllocator<>::Range
ReturnDanglingBlockAllocatorBlocks() {
  std::array<std::byte, 256> buf;
  pw::allocator::BestFitAllocator<> alloc(buf);
  return alloc.blocks();
}
#elif PW_NC_TEST(ReturnDanglingTrackingAllocatorMetrics)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] const pw::allocator::NoMetrics&
ReturnDanglingTrackingAllocatorMetrics(Allocator& alloc) {
  pw::allocator::TrackingAllocator<pw::allocator::NoMetrics> tracking(0, alloc);
  return tracking.metrics();
}
#elif PW_NC_TEST(ReturnDanglingTrackingAllocatorMetricGroup)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::metric::Group& ReturnDanglingTrackingAllocatorMetricGroup(
    Allocator& alloc) {
  pw::allocator::TrackingAllocator<pw::allocator::NoMetrics> tracking(0, alloc);
  return tracking.metric_group();
}
#elif PW_NC_TEST(ReturnDanglingBumpAllocatorLocalBuffer)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::allocator::BumpAllocator
ReturnDanglingBumpAllocatorLocalBuffer() {
  std::array<std::byte, 64> buf;
  return pw::allocator::BumpAllocator(buf);
}
#elif PW_NC_TEST(ReturnDanglingBumpAllocatorNewOwned)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int* ReturnDanglingBumpAllocatorNewOwned(pw::ByteSpan region) {
  pw::allocator::BumpAllocator alloc(region);
  return alloc.NewOwned<int>(42);
}
#elif PW_NC_TEST(ReturnDanglingOriginAllocator)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::allocator::OriginAllocator
ReturnDanglingOriginAllocator() {
  std::array<std::byte, 256> buf;
  pw::allocator::BestFitAllocator<> alloc(buf);
  return pw::allocator::OriginAllocator(alloc);
}
#elif PW_NC_TEST(ReturnDanglingOriginSetOrigin)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] int* ReturnDanglingOriginSetOrigin(
    pw::allocator::OriginAllocator& origin) {
  int local = 5;
  return origin.SetOrigin(PW_ALLOCATOR_ORIGIN(), &local);
}
#elif PW_NC_TEST(ReturnDanglingTaggingAllocator)
PW_NC_EXPECT_CLANG("Wreturn-stack-address|Wlifetime-safety");
[[maybe_unused]] pw::allocator::TaggingAllocator
ReturnDanglingTaggingAllocator() {
  std::array<std::byte, 256> buf;
  pw::allocator::BestFitAllocator<> alloc(buf);
  return pw::allocator::TaggingAllocator(0, alloc);
}
#endif  // PW_NC_TEST

#if _PW_HAS_LIFETIME_SAFETY
#if PW_NC_TEST(UseAfterScopeUniquePtr)
PW_NC_EXPECT_CLANG("Wlifetime-safety-use-after-scope");
[[maybe_unused]] int UseAfterScopeUniquePtr(Allocator& alloc) {
  int* raw = nullptr;
  {
    UniquePtr<int> ptr = alloc.MakeUnique<int>(42);
    raw = ptr.get();
  }
  return *raw;
}
#endif  // PW_NC_TEST
#endif  // _PW_HAS_LIFETIME_SAFETY

#endif  // PW_HAVE_CPP_ATTRIBUTE(clang::lifetimebound)

#if _PW_HAS_LIFETIME_SAFETY
PW_MODIFY_DIAGNOSTICS_POP();
#endif

}  // namespace

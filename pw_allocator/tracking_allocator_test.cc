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
#include "pw_allocator/tracking_allocator.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "pw_allocator/allocator.h"
#include "pw_allocator/capability.h"
#include "pw_allocator/fault_injecting_allocator.h"
#include "pw_allocator/first_fit.h"
#include "pw_allocator/forwarding_allocator.h"
#include "pw_allocator/fragmentation.h"
#include "pw_allocator/layout.h"
#include "pw_allocator/metrics.h"
#include "pw_allocator/testing.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_log/log.h"
#include "pw_metric/metric.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_result/result.h"
#include "pw_status/status_with_size.h"
#include "pw_unit_test/framework.h"

namespace {

// Test fixtures.

using ::pw::allocator::Fragmentation;
using ::pw::allocator::Layout;
using ::pw::allocator::TrackingAllocator;
using ::pw::allocator::test::AllocatorForTest;
using TestMetrics = ::pw::allocator::internal::AllMetrics;

class TrackingAllocatorForTest : public TrackingAllocator<TestMetrics> {
 public:
  TrackingAllocatorForTest(pw::metric::Token token, pw::Allocator& allocator)
      : TrackingAllocator<TestMetrics>(token, allocator) {}

  // Expose the protected allocated ``Layout`` method for test purposes.
  pw::Result<Layout> GetAllocatedLayout(const void* ptr) const {
    return TrackingAllocator<TestMetrics>::GetAllocatedLayout(ptr);
  }
};

class TrackingAllocatorTest : public ::testing::Test {
 protected:
  using BlockType = ::pw::allocator::FirstFitBlock<uint32_t>;
  using AllocatorType = ::pw::allocator::FirstFitAllocator<BlockType>;
  static_assert(sizeof(uintptr_t) >= BlockType::kAlignment);

  constexpr static size_t kCapacity = 256;
  constexpr static pw::metric::Token kToken = 1U;

  TrackingAllocatorTest()
      : ::testing::Test(), allocator_(buffer_), tracker_(kToken, allocator_) {}

  void TearDown() override {
    pw::allocator::test::FreeAll<BlockType>(allocator_.blocks());
  }

  alignas(BlockType::kAlignment) std::array<std::byte, kCapacity> buffer_{};
  AllocatorType allocator_;
  TrackingAllocatorForTest tracker_;
};

struct ExpectedValues {
#define INCLUDE_EXPECTED_METRIC(metric_name) uint32_t metric_name = 0

  PW_ALLOCATOR_METRICS_FOREACH(INCLUDE_EXPECTED_METRIC);

#undef INCLUDE_EXPECTED_METRIC

  void AddRequestedBytes(size_t requested_bytes_) {
    requested_bytes += static_cast<uint32_t>(requested_bytes_);
    peak_requested_bytes = std::max(requested_bytes, peak_requested_bytes);
    cumulative_requested_bytes += requested_bytes_;
  }

  void AddAllocatedBytes(size_t allocated_bytes_) {
    allocated_bytes += static_cast<uint32_t>(allocated_bytes_);
    peak_allocated_bytes = std::max(allocated_bytes, peak_allocated_bytes);
    cumulative_allocated_bytes += allocated_bytes_;
  }

  void Check(const TestMetrics& metrics, int line) {
#define EXPECT_METRIC_EQ(metric_name) \
  EXPECT_EQ(metrics.metric_name.value(), metric_name);

    PW_ALLOCATOR_METRICS_FOREACH(EXPECT_METRIC_EQ);
    if (testing::Test::HasFailure()) {
      PW_LOG_ERROR("Metrics comparison failed at line %d.", line);
    }

#undef EXPECT_METRIC_EQ
  }
};

#define EXPECT_METRICS_EQ(expected, metrics) expected.Check(metrics, __LINE__)

// Unit tests.

TEST_F(TrackingAllocatorTest, InitialValues) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;  // Initially all 0.
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, GetCapacity) {
  pw::StatusWithSize capacity = tracker_.GetCapacity();
  EXPECT_EQ(capacity.status(), pw::OkStatus());
  EXPECT_EQ(capacity.size(), kCapacity);
}

TEST_F(TrackingAllocatorTest, AddTrackingAllocatorAsChild) {
  constexpr static pw::metric::Token kChildToken = 2U;
  TrackingAllocator<::pw::allocator::NoMetrics> child(
      kChildToken, tracker_, pw::allocator::kAddTrackingAllocatorAsChild);
  auto& children = tracker_.metric_group().children();
  ASSERT_FALSE(children.empty());
  EXPECT_EQ(children.size(), 1U);
  int count = 0;
  children.for_each([&](const auto& group) {
    EXPECT_EQ(&group, &child.metric_group());
    count += 1;
  });
  EXPECT_EQ(count, 1);
}

TEST_F(TrackingAllocatorTest, ConstructWithGroupList) {
  constexpr static pw::metric::Token kListToken = 2U;
  constexpr static pw::metric::Token kParentToken = 3U;
  constexpr static pw::metric::Token kChildToken = 4U;

  pw::metric::GroupList groups;
  TrackingAllocator<::pw::allocator::NoMetrics> tracked(
      kListToken, allocator_, groups);
  EXPECT_EQ(groups.size(), 1U);
  EXPECT_EQ(groups.find(kListToken), &tracked.metric_group());

  pw::metric::Group parent(kParentToken);
  TrackingAllocator<::pw::allocator::NoMetrics> child(
      kChildToken, allocator_, parent.children());
  EXPECT_EQ(parent.children().size(), 1U);
  EXPECT_EQ(parent.children().find(kChildToken), &child.metric_group());
}

struct DeferredMetrics : public ::pw::allocator::NoMetrics {
  PW_ALLOCATOR_METRICS_INCLUDE(allocated_bytes);

  void UpdateDeferred(const pw::Allocator& allocator) {
    if (auto allocated = allocator.GetAllocatedBytes(); allocated.has_value()) {
      allocated_bytes.Set(static_cast<uint32_t>(*allocated));
    }
  }
};

TEST_F(TrackingAllocatorTest, UpdateDeferred) {
  TrackingAllocator<DeferredMetrics> tracker(kToken, allocator_);
  void* ptr = tracker.Allocate(Layout::Of<uint32_t[2]>());
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(tracker.metrics().allocated_bytes.value(), 0U);

  tracker.UpdateDeferred();
  EXPECT_GT(tracker.metrics().allocated_bytes.value(), 0U);

  tracker.Deallocate(ptr);
  tracker.UpdateDeferred();
  EXPECT_EQ(tracker.metrics().allocated_bytes.value(), 0U);
}

struct CounterMetrics : public ::pw::allocator::NoMetrics {
  PW_ALLOCATOR_METRICS_ENABLE(num_allocations);
  PW_ALLOCATOR_METRICS_ENABLE(num_deallocations);
  PW_ALLOCATOR_METRICS_ENABLE(num_failures);
};

using ConstinitBlockType = ::pw::allocator::FirstFitBlock<uint32_t>;
using ConstinitBaseAllocator =
    ::pw::allocator::FirstFitAllocator<ConstinitBlockType>;

constexpr pw::metric::Token kConstinitSinglePhaseToken =
    PW_METRIC_TOKEN("constinit_single_phase");
constexpr pw::metric::Token kConstinitSinglePhaseAllMetricsToken =
    PW_METRIC_TOKEN("constinit_single_phase_all_metrics");
constexpr pw::metric::Token kConstinitTwoPhaseToken =
    PW_METRIC_TOKEN("constinit_two_phase");
constexpr pw::metric::Token kConstinitParentToken =
    PW_METRIC_TOKEN("constinit_parent");
constexpr pw::metric::Token kConstinitCompositeToken =
    PW_METRIC_TOKEN("constinit_composite");

alignas(ConstinitBlockType::kAlignment)
    PW_CONSTINIT std::array<std::byte, 128> constinit_single_phase_buffer{};
PW_CONSTINIT ConstinitBaseAllocator constinit_single_phase_base;
PW_CONSTINIT TrackingAllocator<CounterMetrics> constinit_single_phase_tracker(
    kConstinitSinglePhaseToken,
    constinit_single_phase_base,
    ConstinitBaseAllocator::kCapabilities);

alignas(ConstinitBlockType::kAlignment) PW_CONSTINIT
    std::array<std::byte, 128> constinit_single_phase_all_metrics_buffer{};
PW_CONSTINIT ConstinitBaseAllocator constinit_single_phase_all_metrics_base;
PW_CONSTINIT TrackingAllocator<TestMetrics>
    constinit_single_phase_all_metrics_tracker(
        kConstinitSinglePhaseAllMetricsToken,
        constinit_single_phase_all_metrics_base,
        ConstinitBaseAllocator::kCapabilities);

alignas(ConstinitBlockType::kAlignment)
    PW_CONSTINIT std::array<std::byte, 128> constinit_two_phase_buffer{};
PW_CONSTINIT ConstinitBaseAllocator constinit_two_phase_base;
PW_CONSTINIT TrackingAllocator<TestMetrics> constinit_two_phase_tracker(
    kConstinitTwoPhaseToken, ConstinitBaseAllocator::kCapabilities);

alignas(ConstinitBlockType::kAlignment)
    PW_CONSTINIT std::array<std::byte, 128> constinit_external_buffer{};
PW_CONSTINIT ConstinitBaseAllocator constinit_external_base;

struct ConstinitAllocatorTree {
  alignas(ConstinitBlockType::kAlignment) std::array<std::byte, 128> buffer{};
  pw::metric::Group root{kConstinitParentToken};
  ConstinitBaseAllocator base;
  TrackingAllocator<TestMetrics> tracker{kConstinitCompositeToken,
                                         constinit_external_base,
                                         ConstinitBaseAllocator::kCapabilities,
                                         root.children()};
  TrackingAllocator<TestMetrics> two_phase_tracker{
      kConstinitTwoPhaseToken,
      ConstinitBaseAllocator::kCapabilities,
      root.children()};
};

PW_CONSTINIT ConstinitAllocatorTree constinit_tree;

TEST(TrackingAllocatorConstinitTest, SinglePhaseCounterMetrics) {
  EXPECT_EQ(constinit_single_phase_tracker.capabilities(),
            constinit_single_phase_base.capabilities());
  ASSERT_FALSE(constinit_single_phase_tracker.metric_group().metrics().empty());
  EXPECT_EQ(constinit_single_phase_tracker.metric_group().metrics().size(), 3U);

  static bool initialized = false;
  if (!initialized) {
    constinit_single_phase_base.Init(constinit_single_phase_buffer);
    initialized = true;
  }

  uint32_t prev_allocs =
      constinit_single_phase_tracker.metrics().num_allocations.value();
  uint32_t prev_deallocs =
      constinit_single_phase_tracker.metrics().num_deallocations.value();

  void* ptr =
      constinit_single_phase_tracker.Allocate(Layout::Of<uint32_t[4]>());
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(constinit_single_phase_tracker.metrics().num_allocations.value(),
            prev_allocs + 1U);

  constinit_single_phase_tracker.Deallocate(ptr);
  EXPECT_EQ(constinit_single_phase_tracker.metrics().num_deallocations.value(),
            prev_deallocs + 1U);
}

TEST(TrackingAllocatorConstinitTest, SinglePhaseAllMetrics) {
  EXPECT_EQ(constinit_single_phase_all_metrics_tracker.capabilities(),
            constinit_single_phase_all_metrics_base.capabilities());

  static bool initialized = false;
  if (!initialized) {
    constinit_single_phase_all_metrics_base.Init(
        constinit_single_phase_all_metrics_buffer);
    initialized = true;
  }

  constexpr Layout layout = Layout::Of<uint32_t[2]>();
  void* ptr = constinit_single_phase_all_metrics_tracker.Allocate(layout);
  ASSERT_NE(ptr, nullptr);
  EXPECT_EQ(constinit_single_phase_all_metrics_tracker.metrics()
                .requested_bytes.value(),
            layout.size());
  EXPECT_GT(constinit_single_phase_all_metrics_tracker.metrics()
                .allocated_bytes.value(),
            0U);
  EXPECT_GE(constinit_single_phase_all_metrics_tracker.metrics()
                .peak_allocated_bytes.value(),
            constinit_single_phase_all_metrics_tracker.metrics()
                .allocated_bytes.value());

  constinit_single_phase_all_metrics_tracker.Deallocate(ptr);
  EXPECT_EQ(constinit_single_phase_all_metrics_tracker.metrics()
                .requested_bytes.value(),
            0U);
  EXPECT_EQ(constinit_single_phase_all_metrics_tracker.metrics()
                .allocated_bytes.value(),
            0U);
}

TEST(TrackingAllocatorConstinitTest, TwoPhaseAllMetrics) {
  static bool initialized = false;
  if (!initialized) {
    constinit_two_phase_base.Init(constinit_two_phase_buffer);
    constinit_two_phase_tracker.Init(constinit_two_phase_base);
    initialized = true;
  }

  EXPECT_EQ(constinit_two_phase_tracker.capabilities(),
            constinit_two_phase_base.capabilities());

  void* ptr = constinit_two_phase_tracker.Allocate(Layout::Of<uint32_t[2]>());
  ASSERT_NE(ptr, nullptr);
  EXPECT_GT(constinit_two_phase_tracker.metrics().allocated_bytes.value(), 0U);

  constinit_two_phase_tracker.Deallocate(ptr);
  EXPECT_EQ(constinit_two_phase_tracker.metrics().allocated_bytes.value(), 0U);
}

TEST(TrackingAllocatorConstinitTest, CompositeTreeWithParentGroup) {
  EXPECT_EQ(constinit_tree.root.children().size(), 2U);
  EXPECT_EQ(constinit_tree.root.children().find(kConstinitCompositeToken),
            &constinit_tree.tracker.metric_group());
  EXPECT_EQ(constinit_tree.root.children().find(kConstinitTwoPhaseToken),
            &constinit_tree.two_phase_tracker.metric_group());
  EXPECT_EQ(constinit_tree.tracker.capabilities(),
            constinit_external_base.capabilities());
  EXPECT_EQ(constinit_tree.two_phase_tracker.capabilities(),
            constinit_tree.base.capabilities());

  static bool initialized = false;
  if (!initialized) {
    constinit_external_base.Init(constinit_external_buffer);
    constinit_tree.base.Init(constinit_tree.buffer);
    constinit_tree.two_phase_tracker.Init(constinit_tree.base);
    initialized = true;
  }

  void* ptr1 = constinit_tree.tracker.Allocate(Layout::Of<uint32_t>());
  ASSERT_NE(ptr1, nullptr);
  EXPECT_GT(constinit_tree.tracker.metrics().allocated_bytes.value(), 0U);
  constinit_tree.tracker.Deallocate(ptr1);
  EXPECT_EQ(constinit_tree.tracker.metrics().allocated_bytes.value(), 0U);

  void* ptr2 =
      constinit_tree.two_phase_tracker.Allocate(Layout::Of<uint32_t>());
  ASSERT_NE(ptr2, nullptr);
  EXPECT_GT(constinit_tree.two_phase_tracker.metrics().allocated_bytes.value(),
            0U);
  constinit_tree.two_phase_tracker.Deallocate(ptr2);
  EXPECT_EQ(constinit_tree.two_phase_tracker.metrics().allocated_bytes.value(),
            0U);
}

TEST(TrackingAllocatorConstinitTest, LegacyAllocatorWithoutCapabilityFlags) {
  AllocatorForTest<256> backing;
  // Wraps `backing` with zero capability flags while still forwarding
  // `DoGetAllocatedBytes()` and `DoGetInfo(kRequestedLayoutOf)`.
  class LegacyAllocator : public pw::allocator::ForwardingAllocator {
   public:
    explicit LegacyAllocator(pw::Allocator& allocator)
        : ForwardingAllocator(allocator, pw::allocator::Capabilities(0)) {}
  };
  LegacyAllocator legacy(backing);
  EXPECT_FALSE(legacy.HasCapability(
      pw::allocator::Capability::kImplementsGetAllocatedBytes));
  EXPECT_FALSE(legacy.HasCapability(
      pw::allocator::Capability::kImplementsGetRequestedLayout));

  TrackingAllocator<TestMetrics> tracker(kConstinitSinglePhaseToken, legacy);
  constexpr Layout layout = Layout::Of<uint32_t[2]>();
  void* ptr1 = tracker.Allocate(layout);
  ASSERT_NE(ptr1, nullptr);
  EXPECT_EQ(tracker.metrics().requested_bytes.value(), layout.size());
  EXPECT_GT(tracker.metrics().allocated_bytes.value(), 0U);
  tracker.Deallocate(ptr1);
  EXPECT_EQ(tracker.metrics().allocated_bytes.value(), 0U);

  pw::metric::Group group(kConstinitParentToken);
  TrackingAllocator<TestMetrics> grouped_tracker(
      kConstinitCompositeToken, legacy, group.children());
  void* ptr2 = grouped_tracker.Allocate(layout);
  ASSERT_NE(ptr2, nullptr);
  EXPECT_GT(grouped_tracker.metrics().allocated_bytes.value(), 0U);
  grouped_tracker.Deallocate(ptr2);
  EXPECT_EQ(grouped_tracker.metrics().allocated_bytes.value(), 0U);
}

#if PW_NC_TEST(ConstinitMissingRequestedLayoutCapability)
PW_NC_EXPECT("PW_ASSERT_failed_in_constant_expression");
struct RequestedOnlyMetrics : public ::pw::allocator::NoMetrics {
  PW_ALLOCATOR_METRICS_ENABLE(requested_bytes);
};
PW_CONSTINIT ConstinitBaseAllocator nc_requested_base;
PW_CONSTINIT TrackingAllocator<RequestedOnlyMetrics> nc_requested_tracker(
    kConstinitSinglePhaseToken,
    nc_requested_base,
    pw::allocator::Capability::kImplementsGetAllocatedBytes);
#elif PW_NC_TEST(ConstinitMissingAllocatedBytesCapability)
PW_NC_EXPECT("PW_ASSERT_failed_in_constant_expression");
struct AllocatedOnlyMetrics : public ::pw::allocator::NoMetrics {
  PW_ALLOCATOR_METRICS_ENABLE(allocated_bytes);
};
PW_CONSTINIT ConstinitBaseAllocator nc_allocated_base;
PW_CONSTINIT TrackingAllocator<AllocatedOnlyMetrics> nc_allocated_tracker(
    kConstinitSinglePhaseToken,
    nc_allocated_base,
    pw::allocator::Capability::kImplementsGetRequestedLayout);
#endif  // PW_NC_TEST

TEST_F(TrackingAllocatorTest, AllocateDeallocate) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout1 = Layout::Of<uintptr_t[2]>();
  void* ptr1 = tracker_.Allocate(layout1);
  size_t ptr1_allocated = tracker_.GetAllocatedLayout(ptr1)->size();
  ASSERT_NE(ptr1, nullptr);
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr1);
  expected.requested_bytes -= layout1.size();
  expected.allocated_bytes -= ptr1_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, AllocateFailure) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout = Layout::Of<uintptr_t[0x1000000U]>();
  void* ptr = tracker_.Allocate(layout);
  EXPECT_EQ(ptr, nullptr);
  expected.num_failures += 1;
  expected.unfulfilled_bytes += layout.size();
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, AllocateDeallocateMultiple) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  Layout layout1 = Layout::Of<uintptr_t[3]>();
  void* ptr1 = tracker_.Allocate(layout1);
  ASSERT_NE(ptr1, nullptr);
  size_t ptr1_allocated = tracker_.GetAllocatedLayout(ptr1)->size();
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  Layout layout2 = Layout::Of<uintptr_t[2]>();
  void* ptr2 = tracker_.Allocate(layout2);
  ASSERT_NE(ptr2, nullptr);
  size_t ptr2_allocated = tracker_.GetAllocatedLayout(ptr2)->size();
  expected.AddRequestedBytes(layout2.size());
  expected.AddAllocatedBytes(ptr2_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr1);
  expected.requested_bytes -= layout1.size();
  expected.allocated_bytes -= ptr1_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  Layout layout3 = Layout::Of<uintptr_t>();
  void* ptr3 = tracker_.Allocate(layout3);
  ASSERT_NE(ptr3, nullptr);
  size_t ptr3_allocated = tracker_.GetAllocatedLayout(ptr3)->size();
  expected.AddRequestedBytes(layout3.size());
  expected.AddAllocatedBytes(ptr3_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr3);
  expected.requested_bytes -= layout3.size();
  expected.allocated_bytes -= ptr3_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr2);
  expected.requested_bytes -= layout2.size();
  expected.allocated_bytes -= ptr2_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, ResizeLarger) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout1 = Layout::Of<uintptr_t[3]>();
  void* ptr = tracker_.Allocate(layout1);
  size_t ptr_allocated1 = tracker_.GetAllocatedLayout(ptr)->size();
  ASSERT_NE(ptr, nullptr);
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr_allocated1);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  constexpr size_t size2 = sizeof(uintptr_t[5]);
  EXPECT_TRUE(tracker_.Resize(ptr, size2));
  size_t ptr_allocated2 = tracker_.GetAllocatedLayout(ptr)->size();
  expected.AddRequestedBytes(size2 - layout1.size());
  expected.AddAllocatedBytes(ptr_allocated2 - ptr_allocated1);
  expected.num_resizes += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr);
  expected.requested_bytes -= size2;
  expected.allocated_bytes -= ptr_allocated2;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, ResizeSmaller) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout1 = Layout::Of<uintptr_t[2]>();
  void* ptr = tracker_.Allocate(layout1);
  size_t ptr_allocated1 = tracker_.GetAllocatedLayout(ptr)->size();
  ASSERT_NE(ptr, nullptr);
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr_allocated1);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  constexpr size_t size2 = sizeof(uintptr_t[1]);
  EXPECT_TRUE(tracker_.Resize(ptr, size2));
  size_t ptr_allocated2 = tracker_.GetAllocatedLayout(ptr)->size();
  expected.requested_bytes -= layout1.size() - size2;
  expected.allocated_bytes -= ptr_allocated1 - ptr_allocated2;
  expected.num_resizes += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr);
  expected.requested_bytes -= size2;
  expected.allocated_bytes -= ptr_allocated2;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, ResizeFailure) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout = Layout::Of<uintptr_t[4]>();
  void* ptr1 = tracker_.Allocate(layout);
  ASSERT_NE(ptr1, nullptr);
  size_t ptr1_allocated = tracker_.GetAllocatedLayout(ptr1)->size();
  expected.AddRequestedBytes(layout.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  void* ptr2 = tracker_.Allocate(layout);
  ASSERT_NE(ptr2, nullptr);
  size_t ptr2_allocated = tracker_.GetAllocatedLayout(ptr2)->size();
  expected.AddRequestedBytes(layout.size());
  expected.AddAllocatedBytes(ptr2_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  EXPECT_FALSE(tracker_.Resize(ptr1, layout.size() * 2));
  expected.num_failures += 1;
  expected.unfulfilled_bytes += layout.size() * 2;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, Reallocate) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout1 = Layout::Of<uintptr_t[2]>();
  void* ptr1 = tracker_.Allocate(layout1);
  ASSERT_NE(ptr1, nullptr);
  size_t ptr1_allocated = tracker_.GetAllocatedLayout(ptr1)->size();
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // If `Reallocate` just resizes, no extra memory is allocated
  constexpr Layout layout2 = Layout::Of<uintptr_t[4]>();
  void* ptr2 = tracker_.Reallocate(ptr1, layout2);
  EXPECT_EQ(ptr2, ptr1);
  size_t ptr2_allocated = tracker_.GetAllocatedLayout(ptr2)->size();
  expected.AddRequestedBytes(layout2.size() - layout1.size());
  expected.AddAllocatedBytes(ptr2_allocated - ptr1_allocated);
  expected.num_reallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Make a second allocation to force reallocation.
  constexpr Layout layout3 = layout1;
  void* ptr3 = tracker_.Allocate(layout1);
  ASSERT_NE(ptr3, nullptr);
  size_t ptr3_allocated = tracker_.GetAllocatedLayout(ptr3)->size();
  expected.AddRequestedBytes(layout3.size());
  expected.AddAllocatedBytes(ptr3_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // If `Reallocate` must copy to a new location, it allocates before
  // deallocating and results in higher peaks.
  constexpr Layout layout4 = Layout::Of<uintptr_t[8]>();
  void* ptr4 = tracker_.Reallocate(ptr2, layout4);
  EXPECT_NE(ptr4, ptr2);
  size_t ptr4_allocated = tracker_.GetAllocatedLayout(ptr4)->size();
  expected.AddRequestedBytes(layout4.size());
  expected.requested_bytes -= layout2.size();
  expected.AddAllocatedBytes(ptr4_allocated);
  expected.allocated_bytes -= ptr2_allocated;
  expected.num_reallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr3);
  expected.requested_bytes -= layout3.size();
  expected.allocated_bytes -= ptr3_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker_.Deallocate(ptr4);
  expected.requested_bytes -= layout4.size();
  expected.allocated_bytes -= ptr4_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, ReallocateFailure) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  constexpr Layout layout1 = Layout::Of<uintptr_t[4]>();
  void* ptr1 = tracker_.Allocate(layout1);
  ASSERT_NE(ptr1, nullptr);
  size_t ptr1_allocated = tracker_.GetAllocatedLayout(ptr1)->size();
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  constexpr Layout layout2 = Layout(0x10000000U, 1);
  void* ptr2 = tracker_.Reallocate(ptr1, layout2);
  EXPECT_EQ(ptr2, nullptr);
  expected.num_failures += 1;
  expected.unfulfilled_bytes += layout2.size();
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, CorrectlyAccountsForShiftedBytes) {
  const TestMetrics& metrics = tracker_.metrics();
  ExpectedValues expected;

  // Find an alignment greater than two block headers.
  size_t alignment = 1;
  while (alignment <= (BlockType::kBlockOverhead * 2)) {
    alignment *= 2;
  }

  // Allocate one block to align the usable space of the following block.
  Layout layout1(alignment - BlockType::kBlockOverhead, alignment);
  void* ptr1 = tracker_.Allocate(layout1);
  ASSERT_NE(ptr1, nullptr);
  auto* block1 = BlockType::FromUsableSpace(ptr1);
  size_t ptr1_allocated = block1->OuterSize();
  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Allocate a second block that ends two block headers from an alignment
  // boundary.
  Layout layout2(alignment - (BlockType::kBlockOverhead * 2), alignment);
  void* ptr2 = tracker_.Allocate(layout2);
  ASSERT_NE(ptr2, nullptr);
  auto* block2 = BlockType::FromUsableSpace(ptr2);
  EXPECT_EQ(block2->InnerSize(), layout2.size());
  size_t ptr2_allocated = block2->OuterSize();
  expected.AddRequestedBytes(layout2.size());
  expected.AddAllocatedBytes(ptr2_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Allocate a third block to prevent the second block from being coalesced.
  // The extra bytes should be appended to the second block.
  Layout layout3(1, alignment);
  void* ptr3 = tracker_.Allocate(layout3);
  ASSERT_NE(ptr3, nullptr);
  auto* block3 = BlockType::FromUsableSpace(ptr3);
  size_t ptr3_allocated = block3->OuterSize();
  size_t shifted = block2->OuterSize() - ptr2_allocated;
  expected.AddRequestedBytes(layout3.size());
  expected.AddAllocatedBytes(ptr3_allocated + shifted);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Free the second block, which is larger than when it was allocated.
  tracker_.Deallocate(ptr2);
  expected.requested_bytes -= layout2.size();
  expected.allocated_bytes -= ptr2_allocated + shifted;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Allocate the second block again. The trailing space should be appended.
  ptr2 = tracker_.Allocate(layout2);
  ASSERT_NE(ptr2, nullptr);
  block2 = BlockType::FromUsableSpace(ptr2);
  EXPECT_EQ(block2->OuterSize(), ptr2_allocated + shifted);
  expected.AddRequestedBytes(layout2.size());
  expected.AddAllocatedBytes(ptr2_allocated + shifted);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Free the third block, which should reclaim space from the second block.
  tracker_.Deallocate(ptr3);
  expected.requested_bytes -= layout3.size();
  expected.allocated_bytes -= ptr3_allocated + shifted;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Free the second block, which is now smaller than when it was allocated.
  tracker_.Deallocate(ptr2);
  expected.requested_bytes -= layout2.size();
  expected.allocated_bytes -= ptr2_allocated;
  expected.num_deallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);
}

TEST_F(TrackingAllocatorTest, ReallocateWithoutLayoutInfo) {
  AllocatorForTest<kCapacity> underlying;
  underlying.DisableResize();
  underlying.DisableGetAllocatedLayout();
  TrackingAllocatorForTest tracker(kToken, underlying);

  const TestMetrics& metrics = tracker.metrics();
  ExpectedValues expected;

  // Perform an initial allocation.
  constexpr Layout layout1 = Layout::Of<uintptr_t[2]>();
  void* ptr1 = tracker.Allocate(layout1);
  ASSERT_NE(ptr1, nullptr);

  auto* block1 = AllocatorType::BlockType::FromUsableSpace(ptr1);
  size_t ptr1_allocated = block1->OuterSize();

  expected.AddRequestedBytes(layout1.size());
  expected.AddAllocatedBytes(ptr1_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Allocate another block to block resizing and force a move during
  // reallocation.
  constexpr Layout layout_block = Layout::Of<uintptr_t>();
  void* ptr_block = tracker.Allocate(layout_block);
  ASSERT_NE(ptr_block, nullptr);
  auto* block_ptr_block = AllocatorType::BlockType::FromUsableSpace(ptr_block);
  size_t ptr_block_allocated = block_ptr_block->OuterSize();

  expected.AddRequestedBytes(layout_block.size());
  expected.AddAllocatedBytes(ptr_block_allocated);
  expected.num_allocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  // Reallocate the first block. Since it's blocked by the second allocation,
  // it must be moved.
  constexpr Layout layout2 = Layout::Of<uintptr_t[4]>();
  void* ptr2 = tracker.Reallocate(ptr1, layout2);
  ASSERT_NE(ptr2, nullptr);
  EXPECT_NE(ptr2, ptr1);  // Should have moved

  auto* block2 = AllocatorType::BlockType::FromUsableSpace(ptr2);
  ASSERT_NE(block2, nullptr);
  size_t ptr_block_allocated2 = block2->OuterSize();

  // The metrics should reflect the move: new bytes allocated, old bytes
  // deallocated.
  expected.AddRequestedBytes(layout2.size());
  expected.requested_bytes -= layout1.size();
  expected.AddAllocatedBytes(ptr_block_allocated2);
  expected.allocated_bytes -= ptr1_allocated;

  expected.num_reallocations += 1;
  EXPECT_METRICS_EQ(expected, metrics);

  tracker.Deallocate(ptr_block);
  tracker.Deallocate(ptr2);
}

TEST_F(TrackingAllocatorTest, MeasureFragmentation) {
  AllocatorForTest<kCapacity> underlying;
  TrackingAllocatorForTest tracker(kToken, underlying);

  // Default behavior.
  std::optional<Fragmentation> fragmentation1 = tracker.MeasureFragmentation();
  ASSERT_TRUE(fragmentation1.has_value());
  EXPECT_GT(fragmentation1->sum, 0U);

  // Set fragmentation explicitly.
  Fragmentation fragmentation2;
  fragmentation2.sum = 100;
  fragmentation2.sum_of_squares.hi = 0;
  fragmentation2.sum_of_squares.lo = 10000;
  underlying.SetFragmentation(fragmentation2);

  std::optional<Fragmentation> result = tracker.MeasureFragmentation();
  ASSERT_TRUE(result.has_value());
  EXPECT_EQ(result->sum, 100U);
  EXPECT_EQ(result->sum_of_squares.hi, 0U);
  EXPECT_EQ(result->sum_of_squares.lo, 10000U);

  // Disable fragmentation measurement.
  underlying.DisableMeasureFragmentation();
  result = tracker.MeasureFragmentation();
  EXPECT_FALSE(result.has_value());
}

}  // namespace

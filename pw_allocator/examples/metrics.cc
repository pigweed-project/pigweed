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

#include "pw_allocator/metrics.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "examples/named_u32.h"
#include "pw_allocator/allocator.h"
#include "pw_allocator/first_fit.h"
#include "pw_allocator/testing.h"
#include "pw_allocator/tracking_allocator.h"
#include "pw_metric/global.h"
#include "pw_metric/metric.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_unit_test/framework.h"

namespace examples {

// DOCSTAG: [pw_allocator-examples-metrics-custom_metrics1]
struct CustomMetrics : public ::pw::allocator::NoMetrics {
  PW_ALLOCATOR_METRICS_ENABLE(allocated_bytes);
  PW_ALLOCATOR_METRICS_ENABLE(peak_allocated_bytes);
  PW_ALLOCATOR_METRICS_ENABLE(num_failures);
};
// DOCSTAG: [pw_allocator-examples-metrics-custom_metrics1]

void CollectCustomMetrics(pw::Allocator& allocator) {
  // DOCSTAG: [pw_allocator-examples-metrics-custom_metrics2]
  constexpr pw::metric::Token kToken = PW_METRIC_TOKEN("CustomMetrics");
  pw::allocator::TrackingAllocator<CustomMetrics> tracker(kToken, allocator);
  // DOCSTAG: [pw_allocator-examples-metrics-custom_metrics2]

  // Keep one UniquePtr in scope, and let the other deallocate immediately.
  auto ptr = tracker.MakeUnique<NamedU32>("test", 111u);
  ptr = tracker.MakeUnique<NamedU32>("test", 222u);

  // DOCSTAG: [pw_allocator-examples-metrics-dump]
  tracker.metric_group().Dump();
  // DOCSTAG: [pw_allocator-examples-metrics-dump]
}

void CollectMultipleTrackers(pw::Allocator& allocator) {
  // DOCSTAG: [pw_allocator-examples-metrics-multiple_trackers]
  using MyTrackingAllocator =
      pw::allocator::TrackingAllocator<pw::allocator::internal::AllMetrics>;

  constexpr pw::metric::Token kToken0 = PW_METRIC_TOKEN("Combined");
  MyTrackingAllocator combined(kToken0, allocator);

  constexpr pw::metric::Token kToken1 = PW_METRIC_TOKEN("Tracker1");
  MyTrackingAllocator tracker1(kToken1, combined);

  constexpr pw::metric::Token kToken2 = PW_METRIC_TOKEN("Tracker2");
  MyTrackingAllocator tracker2(kToken2, combined);

  combined.metric_group().Add(tracker1.metric_group());
  combined.metric_group().Add(tracker2.metric_group());
  // DOCSTAG: [pw_allocator-examples-metrics-multiple_trackers]

  // Keep one UniquePtr in scope, and let others deallocate immediately.
  auto ptr = tracker1.MakeUnique<NamedU32>("test", 111u);
  ptr = tracker1.MakeUnique<NamedU32>("test", 222u);
  ptr = tracker2.MakeUnique<NamedU32>("test", 222u);

  combined.metric_group().Dump();
}

void CollectRegisteredMetrics(pw::Allocator& allocator) {
  // DOCSTAG: [pw_allocator-examples-metrics-group_list]
  constexpr pw::metric::Token kToken = PW_METRIC_TOKEN("GlobalTracker");
  pw::allocator::TrackingAllocator<CustomMetrics> tracker(
      kToken, allocator, pw::metric::global_groups);
  // DOCSTAG: [pw_allocator-examples-metrics-group_list]

  auto ptr = tracker.MakeUnique<NamedU32>("test", 111u);
}

// DOCSTAG: [pw_allocator-examples-metrics-constinit]
constexpr pw::metric::Token kConstinitToken =
    PW_METRIC_TOKEN("ConstinitTracker");
PW_CONSTINIT pw::allocator::FirstFitAllocator<> base_allocator;
PW_CONSTINIT pw::allocator::TrackingAllocator<CustomMetrics> constinit_tracker(
    kConstinitToken,
    base_allocator,
    pw::allocator::FirstFitAllocator<>::kCapabilities);
// DOCSTAG: [pw_allocator-examples-metrics-constinit]

}  // namespace examples

namespace pw::allocator {

using AllocatorForTest = ::pw::allocator::test::AllocatorForTest<256>;

class MetricsExampleTest : public ::testing::Test {
 protected:
  AllocatorForTest allocator_;
};

// TODO: b/328076428 - Use pwrev/193642.
TEST_F(MetricsExampleTest, CollectCustomMetrics) {
  // log_basic::test::LogCache<32> logs;
  examples::CollectCustomMetrics(allocator_);

  // std::array<std::atring_view, 1> kExpectedLines{
  //   "todo",
  // };
  // for (const &auto line : kExpectedLines) {
  //   ASSERT_TRUE(logs.HasNext());
  //   log_basic::test::LogMessage log = logs.Next();
  //   EXPECT_EQ(log.level, PW_LOG_LEVEL_INFO);
  //   EXPECT_STREQ(log.message.c_str(), line.data());
  // }
}

// TODO: b/328076428 - Use pwrev/193642.
TEST_F(MetricsExampleTest, CollectMultipleTrackers) {
  // log_basic::test::LogCache<32> logs;
  examples::CollectMultipleTrackers(allocator_);

  // std::array<std::atring_view, 1> kExpectedLines{
  //   "todo",
  // };
  // for (const &auto line : kExpectedLines) {
  //   ASSERT_TRUE(logs.HasNext());
  //   log_basic::test::LogMessage log = logs.Next();
  //   EXPECT_EQ(log.level, PW_LOG_LEVEL_INFO);
  //   EXPECT_STREQ(log.message.c_str(), line.data());
  // }
}

TEST_F(MetricsExampleTest, CollectRegisteredMetrics) {
  examples::CollectRegisteredMetrics(allocator_);
}

TEST_F(MetricsExampleTest, ConstinitTracker) {
  alignas(pw::allocator::FirstFitAllocator<>::BlockType::
              kAlignment) static std::array<std::byte, 256>
      buffer{};
  static bool initialized = false;
  if (!initialized) {
    examples::base_allocator.Init(buffer);
    initialized = true;
  }
  auto ptr =
      examples::constinit_tracker.MakeUnique<examples::NamedU32>("test", 333u);
  ASSERT_NE(ptr, nullptr);
  EXPECT_GT(examples::constinit_tracker.metrics().allocated_bytes.value(), 0u);
  EXPECT_GE(examples::constinit_tracker.metrics().peak_allocated_bytes.value(),
            examples::constinit_tracker.metrics().allocated_bytes.value());
}

}  // namespace pw::allocator

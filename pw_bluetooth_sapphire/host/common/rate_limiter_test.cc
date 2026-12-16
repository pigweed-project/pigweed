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

#include "pw_bluetooth_sapphire/internal/host/common/rate_limiter.h"

#include <pw_async/fake_dispatcher_fixture.h>
#include <pw_chrono/system_clock.h>

#include <chrono>
#include <optional>

#include "pw_unit_test/framework.h"

namespace bt {
namespace {

constexpr pw::chrono::SystemClock::duration kInterval =
    std::chrono::seconds(10);

using RateLimiterTest = pw::async::test::FakeDispatcherFixture;

TEST_F(RateLimiterTest, AllowsFirstCallImmediately) {
  RateLimiter limiter(dispatcher(), kInterval);

  EXPECT_EQ(limiter.suppressed_count(), 0u);
  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));
  EXPECT_EQ(limiter.suppressed_count(), 0u);
}

TEST_F(RateLimiterTest, SuppressesWithinInterval) {
  RateLimiter limiter(dispatcher(), kInterval);
  ASSERT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));

  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);
  EXPECT_EQ(limiter.suppressed_count(), 1u);

  RunFor(kInterval - pw::chrono::SystemClock::duration(1));
  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);
  EXPECT_EQ(limiter.suppressed_count(), 2u);
}

TEST_F(RateLimiterTest, AllowsAtIntervalBoundaryAndReportsSuppressedCount) {
  RateLimiter limiter(dispatcher(), kInterval);
  ASSERT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));

  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);
  RunFor(kInterval / 2);
  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);
  EXPECT_EQ(limiter.suppressed_count(), 2u);

  RunFor(kInterval - kInterval / 2);
  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(2u));
  EXPECT_EQ(limiter.suppressed_count(), 0u);
}

TEST_F(RateLimiterTest, ResetsWindowAfterAllowedCall) {
  RateLimiter limiter(dispatcher(), kInterval);
  ASSERT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));
  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);

  RunFor(kInterval);
  ASSERT_EQ(limiter.TryAcquire(), std::optional<size_t>(1u));

  // New window starts at the second allowed call.
  RunFor(kInterval - pw::chrono::SystemClock::duration(1));
  EXPECT_EQ(limiter.TryAcquire(), std::nullopt);
  EXPECT_EQ(limiter.suppressed_count(), 1u);

  RunFor(pw::chrono::SystemClock::duration(1));
  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(1u));
  EXPECT_EQ(limiter.suppressed_count(), 0u);
}

TEST_F(RateLimiterTest, AllowsAfterIdleIntervalWithZeroSuppressed) {
  RateLimiter limiter(dispatcher(), kInterval);
  ASSERT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));

  RunFor(kInterval * 3);
  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));
  EXPECT_EQ(limiter.suppressed_count(), 0u);
}

TEST_F(RateLimiterTest, ZeroIntervalAllowsEveryCall) {
  RateLimiter limiter(dispatcher(), pw::chrono::SystemClock::duration::zero());

  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));
  EXPECT_EQ(limiter.TryAcquire(), std::optional<size_t>(0u));
  EXPECT_EQ(limiter.suppressed_count(), 0u);
}

TEST_F(RateLimiterTest, NegativeIntervalCrashes) {
  EXPECT_DEATH_IF_SUPPORTED(
      RateLimiter(dispatcher(), -pw::chrono::SystemClock::duration(1)), ".*");
}

}  // namespace
}  // namespace bt

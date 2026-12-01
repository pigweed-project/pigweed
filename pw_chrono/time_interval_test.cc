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

#include "pw_chrono/time_interval.h"

#include <chrono>
#include <cstdint>
#include <type_traits>

#include "pw_unit_test/framework.h"

namespace pw::chrono {
namespace {

using ::std::chrono_literals::operator""ms;

struct TestClock {
  using rep = int64_t;
  using period = std::milli;
  using duration = std::chrono::milliseconds;
  using time_point = std::chrono::time_point<TestClock>;
  static constexpr bool is_monotonic = true;
  static constexpr bool is_steady = true;
};

static_assert(TestClock::is_monotonic);
static_assert(TestClock::is_steady);
static_assert(!std::is_default_constructible_v<TimeInterval<TestClock>>);
static_assert(std::is_trivially_copyable_v<TimeInterval<TestClock>>);

constexpr TestClock::time_point At(TestClock::duration offset) {
  return TestClock::time_point(offset);
}

TEST(TimeIntervalTest, BoundsAndDurationConstructorsMatch) {
  constexpr TimeInterval<TestClock> kFromBounds(At(100ms), At(350ms));
  constexpr TimeInterval<TestClock> kFromDuration(At(100ms), 250ms);
  constexpr TimeInterval<TestClock> kDifferentEnd(At(100ms), At(400ms));
  constexpr TimeInterval<TestClock> kDifferentStart(At(150ms), At(350ms));
  constexpr TimeInterval<TestClock> kDifferentBoth(At(150ms), At(400ms));

  static_assert(kFromBounds.start() == At(100ms));
  static_assert(kFromBounds.end() == At(350ms));
  static_assert(kFromBounds.duration() == 250ms);
  static_assert(kFromBounds == kFromDuration);
  static_assert(!(kFromBounds != kFromDuration));
  static_assert(kFromBounds != kDifferentEnd);
  static_assert(!(kFromBounds == kDifferentEnd));
  static_assert(kFromBounds != kDifferentStart);
  static_assert(!(kFromBounds == kDifferentStart));
  static_assert(kFromBounds != kDifferentBoth);
  static_assert(!(kFromBounds == kDifferentBoth));

  EXPECT_EQ(kFromBounds, kFromDuration);
  EXPECT_NE(kFromBounds, kDifferentEnd);
  EXPECT_NE(kFromBounds, kDifferentStart);
  EXPECT_NE(kFromBounds, kDifferentBoth);
}

TEST(TimeIntervalTest, ClosedBoundsContains) {
  constexpr TimeInterval<TestClock> kWindow(At(100ms), At(200ms));
  static_assert(!kWindow.contains(At(99ms)));
  static_assert(kWindow.contains(At(100ms)));
  static_assert(kWindow.contains(At(150ms)));
  static_assert(kWindow.contains(At(200ms)));
  static_assert(!kWindow.contains(At(201ms)));

  constexpr TimeInterval<TestClock> kPoint(At(100ms), 0ms);
  static_assert(!kPoint.contains(At(99ms)));
  static_assert(kPoint.contains(At(100ms)));
  static_assert(!kPoint.contains(At(101ms)));

  EXPECT_FALSE(kWindow.contains(At(99ms)));
  EXPECT_TRUE(kWindow.contains(At(100ms)));
  EXPECT_TRUE(kWindow.contains(At(200ms)));
  EXPECT_FALSE(kWindow.contains(At(201ms)));
  EXPECT_TRUE(kPoint.contains(At(100ms)));
}

}  // namespace
}  // namespace pw::chrono

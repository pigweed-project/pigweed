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

#pragma once

#include <pw_assert/check.h>
#include <pw_async/dispatcher.h>
#include <pw_chrono/system_clock.h>

#include <cstddef>
#include <optional>

#include "pw_bluetooth_sapphire/internal/host/common/macros.h"

namespace bt {

// Fixed-interval rate limiter backed by a pw::async::Dispatcher clock.
// Allows the first call immediately, then suppresses subsequent calls until at
// least |min_interval| has elapsed since the last allowed call, counting how
// many calls were suppressed in the meantime.
//
// Not thread-safe; use from the dispatcher thread.
class RateLimiter final {
 public:
  RateLimiter(pw::async::Dispatcher& dispatcher,
              pw::chrono::SystemClock::duration min_interval)
      : dispatcher_(dispatcher), min_interval_(min_interval) {
    PW_CHECK(min_interval_ >= pw::chrono::SystemClock::duration::zero());
  }

  // Attempts to pass the rate limiter at the current dispatcher time.
  //
  // If allowed, records the current time, resets the suppressed counter, and
  // returns the number of calls suppressed since the previous allowed call (0
  // on the first call or when no calls were suppressed).
  // If suppressed, increments the suppressed counter and returns std::nullopt.
  [[nodiscard]] std::optional<size_t> TryAcquire() {
    const pw::chrono::SystemClock::time_point now = dispatcher_.now();
    if (!last_allowed_time_.has_value() ||
        now - *last_allowed_time_ >= min_interval_) {
      const size_t suppressed = suppressed_count_;
      last_allowed_time_ = now;
      suppressed_count_ = 0;
      return suppressed;
    }
    suppressed_count_++;
    return std::nullopt;
  }

  // Returns the number of calls suppressed since the last allowed call.
  size_t suppressed_count() const { return suppressed_count_; }

 private:
  pw::async::Dispatcher& dispatcher_;
  pw::chrono::SystemClock::duration min_interval_;
  std::optional<pw::chrono::SystemClock::time_point> last_allowed_time_;
  size_t suppressed_count_ = 0;

  BT_DISALLOW_COPY_ASSIGN_AND_MOVE(RateLimiter);
};

}  // namespace bt

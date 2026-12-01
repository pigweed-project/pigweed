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

#include "pw_assert/assert.h"

namespace pw::chrono {

/// @module{pw_chrono}

/// A closed time interval `[start, end]` on `Clock`.
///
/// Both endpoints are inclusive, so a zero-duration interval `[t, t]` is valid
/// and represents the single point in time `t` (`contains(t) == true`).
///
/// Intervals are stored as `(start, end)` so endpoint queries and membership
/// checks require no arithmetic, while `duration()` computes `end - start`.
///
/// @pre `start <= end` (equivalently `duration >= Clock::duration::zero()`).
template <typename Clock>
class TimeInterval {
 public:
  /// Constructs the closed interval `[start, end]`.
  ///
  /// @pre `start <= end`.
  constexpr TimeInterval(typename Clock::time_point start,
                         typename Clock::time_point end)
      : start_(start), end_(end) {
    PW_DASSERT(start <= end);
  }

  /// Constructs the closed interval `[start, start + duration]`.
  ///
  /// @pre `duration >= Clock::duration::zero()`, and `start + duration` must
  ///      remain within the representable `std::chrono` range (at least +/-292
  ///      years).
  constexpr TimeInterval(typename Clock::time_point start,
                         typename Clock::duration duration)
      : start_(start), end_(start + duration) {
    PW_DASSERT(duration >= Clock::duration::zero());
  }

  /// Returns the inclusive start of the interval.
  [[nodiscard]] constexpr typename Clock::time_point start() const noexcept {
    return start_;
  }

  /// Returns the inclusive end of the interval.
  [[nodiscard]] constexpr typename Clock::time_point end() const noexcept {
    return end_;
  }

  /// Returns the duration of the interval (`end() - start()`).
  [[nodiscard]] constexpr typename Clock::duration duration() const noexcept {
    return end_ - start_;
  }

  /// Returns whether `t` lies within the closed interval `[start(), end()]`.
  [[nodiscard]] constexpr bool contains(
      typename Clock::time_point t) const noexcept {
    return t >= start_ && t <= end_;
  }

  constexpr bool operator==(const TimeInterval& other) const noexcept {
    return start_ == other.start_ && end_ == other.end_;
  }

  constexpr bool operator!=(const TimeInterval& other) const noexcept {
    return !(*this == other);
  }

 private:
  typename Clock::time_point start_;
  typename Clock::time_point end_;
};

}  // namespace pw::chrono

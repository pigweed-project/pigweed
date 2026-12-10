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

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "pw_preprocessor/compiler.h"

namespace pw::numeric {

/// @module{pw_numeric}

/// The optional statistics and features of a `pw::numeric::StreamingStats`.
/// Combine them with `|`. The count, total, and average are always computed.
///
/// Statistics and features that are not included cost no time in
/// `pw::numeric::StreamingStats::Add()`, and calling their functions fails to
/// compile. They also take no space in the object.
enum class StreamingStatsConfig : uint8_t {
  /// No optional statistics or features.
  kNone = 0,
  /// The smallest value added.
  kMin = 1 << 0,
  /// The largest value added.
  kMax = 1 << 1,
  /// The variance and standard deviation of the values added.
  kStdev = 1 << 2,
  /// Adding a value in parts with `AddPartial()` and `SubmitPartial()`.
  kPartialValues = 1 << 3,
  /// Every optional statistic and feature.
  kAll = kMin | kMax | kStdev | kPartialValues,
};

/// @returns The statistics and features that are in `lhs`, in `rhs`, or in
/// both.
constexpr StreamingStatsConfig operator|(StreamingStatsConfig lhs,
                                         StreamingStatsConfig rhs) {
  return static_cast<StreamingStatsConfig>(static_cast<uint8_t>(lhs) |
                                           static_cast<uint8_t>(rhs));
}

/// @endmodule

namespace internal {

// Returns whether `stats` includes `stat`.
constexpr bool StreamingStatsInclude(StreamingStatsConfig stats,
                                     StreamingStatsConfig stat) {
  return (static_cast<uint8_t>(stats) & static_cast<uint8_t>(stat)) != 0;
}

// The type of the field of a statistic or feature that is excluded. It is
// empty, so that as a `PW_NO_UNIQUE_ADDRESS` member it takes no space. Each
// field uses a different `kTag`, because only empty members of different types
// can share an address.
template <int kTag>
struct Empty {};

}  // namespace internal

/// @module{pw_numeric}

/// Computes statistics over a stream of values without storing the values.
///
/// `StreamingStats` tracks the count, total, minimum, maximum, average, and
/// standard deviation of the values added so far. It uses constant memory and
/// constant time per value, so it suits measurements that arrive one at a time,
/// such as the duration of each call to a function.
///
/// The standard deviation is computed with Welford's online algorithm, which
/// keeps a running average. Unlike a sum of squares, it does not overflow and
/// it keeps the deviation of values that are large relative to their spread.
/// With `Float` as `float`, the running average and the standard deviation
/// lose accuracy after about 2^24 values; use `double` for longer streams.
///
/// If the standard deviation is included, the average is that running average.
/// Otherwise, the average is the total divided by the count, so it is only
/// correct while the total is. Choose a value type `T` that can hold the sum of
/// all the values added, such as `uint64_t` for a long-running stream, or call
/// `Reset()` periodically. Once the sum overflows `T`, `total()` is wrong, and
/// so is `average()` without the standard deviation. If `T` is `float`, the
/// total stops growing once it is about 2^24 times the size of the values
/// added; use `double` for long streams of floating-point values.
///
/// @code{.cpp}
///   pw::numeric::StreamingStats<uint32_t> latency_us;
///   latency_us.Add(120);
///   latency_us.Add(180);
///   PW_LOG_INFO("average: %f, max: %u",
///               static_cast<double>(latency_us.average()),
///               static_cast<unsigned>(latency_us.max()));
/// @endcode
///
/// To skip the work for statistics that are not needed, name the ones to
/// compute:
///
/// @code{.cpp}
///   using pw::numeric::StreamingStatsConfig;
///   pw::numeric::StreamingStats<uint32_t,
///                               StreamingStatsConfig::kMin |
///                               StreamingStatsConfig::kMax>
///       latency_us;
/// @endcode
///
/// This class is not thread-safe. Guard it with a lock to add values in one
/// thread and read the statistics in another.
///
/// @tparam T The arithmetic type of the values added.
/// @tparam kConfig The optional statistics and features to include.
/// @tparam Float The floating-point type of the average and standard
///   deviation.
template <typename T,
          StreamingStatsConfig kConfig = StreamingStatsConfig::kAll,
          typename Float = float>
class StreamingStats {
 public:
  static_assert(std::is_arithmetic_v<T>);
  static_assert(std::is_floating_point_v<Float>);

  /// Constructs a `StreamingStats` with no values added.
  constexpr StreamingStats() = default;

  /// Adds one value to the statistics.
  ///
  /// @param[in] value The value to add.
  ///
  /// @pre `value` is in the range of `Float`.
  /// @pre The running total after every call fits in `T`.
  constexpr void Add(T value) {
    if constexpr (kIncludeMin) {
      if (count_ == 0 || value < min_) {
        min_ = value;
      }
    }
    if constexpr (kIncludeMax) {
      if (count_ == 0 || value > max_) {
        max_ = value;
      }
    }
    ++count_;
    total_ += value;

    if constexpr (kIncludeStdev) {
      const Float sample = static_cast<Float>(value);
      const Float difference_from_old_average = sample - running_average_;
      running_average_ +=
          difference_from_old_average / static_cast<Float>(count_);
      sum_squared_differences_ +=
          difference_from_old_average * (sample - running_average_);
    }
  }

  /// Adds `value` to a partial value, which is not counted in the statistics
  /// until `SubmitPartial()` is called.
  ///
  /// Use this to add one value that is measured in several parts, such as the
  /// time spent in a function that is called several times per event.
  ///
  /// @param[in] value The part to add to the partial value.
  ///
  /// @pre The partial value after every call fits in `T`.
  constexpr void AddPartial(T value) {
    static_assert(kIncludePartialValues,
                  "AddPartial() requires StreamingStatsConfig::kPartialValues");
    partial_ += value;
  }

  /// Adds the partial value, which is the sum of the values passed to
  /// `AddPartial()` since the last call to `SubmitPartial()`, to the
  /// statistics as one value, and starts a new partial value. Adds 0 if
  /// `AddPartial()` was not called.
  ///
  /// @pre The partial value meets the preconditions of `Add()`.
  constexpr void SubmitPartial() {
    static_assert(
        kIncludePartialValues,
        "SubmitPartial() requires StreamingStatsConfig::kPartialValues");
    Add(partial_);
    partial_ = 0;
  }

  /// Discards all values added and any partial value, as if none were added.
  constexpr void Reset() { *this = StreamingStats(); }

  /// @returns The number of values added.
  constexpr size_t count() const { return count_; }

  /// @returns The sum of the values added.
  constexpr T total() const { return total_; }

  /// @returns The smallest value added, or 0 if none were added.
  constexpr T min() const {
    static_assert(kIncludeMin, "min() requires StreamingStatsConfig::kMin");
    return min_;
  }

  /// @returns The largest value added, or 0 if none were added.
  constexpr T max() const {
    static_assert(kIncludeMax, "max() requires StreamingStatsConfig::kMax");
    return max_;
  }

  /// @returns The mean of the values added, or 0 if none were added. If the
  /// standard deviation is included, this is its running average. Otherwise,
  /// it is the total divided by the count, which is wrong if the total
  /// overflowed `T`.
  constexpr Float average() const {
    if constexpr (kIncludeStdev) {
      return running_average_;
    }
    if (count_ == 0) {
      return 0;
    }
    // Divide in `T` if it is the wider floating-point type, because the total
    // may not fit in `Float` even if the average does.
    if constexpr (std::is_floating_point_v<T> && sizeof(T) > sizeof(Float)) {
      return static_cast<Float>(total_ / static_cast<T>(count_));
    } else {
      return static_cast<Float>(total_) / static_cast<Float>(count_);
    }
  }

  /// @returns The population variance of the values added, or 0 if none were
  /// added.
  constexpr Float variance() const {
    static_assert(kIncludeStdev,
                  "variance() requires StreamingStatsConfig::kStdev");
    if (count_ == 0) {
      return 0;
    }
    return sum_squared_differences_ / static_cast<Float>(count_);
  }

  /// @returns The population standard deviation of the values added, or 0 if
  /// none were added.
  Float stdev() const {
    static_assert(kIncludeStdev,
                  "stdev() requires StreamingStatsConfig::kStdev");
    return std::sqrt(variance());
  }

 private:
  static constexpr bool kIncludeMin =
      internal::StreamingStatsInclude(kConfig, StreamingStatsConfig::kMin);
  static constexpr bool kIncludeMax =
      internal::StreamingStatsInclude(kConfig, StreamingStatsConfig::kMax);
  static constexpr bool kIncludeStdev =
      internal::StreamingStatsInclude(kConfig, StreamingStatsConfig::kStdev);
  static constexpr bool kIncludePartialValues = internal::StreamingStatsInclude(
      kConfig, StreamingStatsConfig::kPartialValues);

  // The field of a statistic or feature that is excluded is an
  // `internal::Empty`, which takes no space.
  PW_NO_UNIQUE_ADDRESS
  std::conditional_t<kIncludeMin, T, internal::Empty<0>> min_{};
  PW_NO_UNIQUE_ADDRESS
  std::conditional_t<kIncludeMax, T, internal::Empty<1>> max_{};
  // The sum of the squared differences between each value and the average.
  PW_NO_UNIQUE_ADDRESS
  std::conditional_t<kIncludeStdev, Float, internal::Empty<2>>
      sum_squared_differences_{};
  // The average of the values added, updated with each value, for the
  // standard deviation.
  PW_NO_UNIQUE_ADDRESS
  std::conditional_t<kIncludeStdev, Float, internal::Empty<3>>
      running_average_{};
  // The sum of the values passed to `AddPartial()` since `SubmitPartial()`.
  PW_NO_UNIQUE_ADDRESS
  std::conditional_t<kIncludePartialValues, T, internal::Empty<4>> partial_{};

  T total_ = 0;
  size_t count_ = 0;
};

/// @endmodule

}  // namespace pw::numeric

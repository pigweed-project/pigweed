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

#include "pw_numeric/streaming_stats.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include "pw_compilation_testing/negative_compilation.h"
#include "pw_unit_test/constexpr.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::numeric::StreamingStatsConfig;

constexpr StreamingStatsConfig kMinOnly = StreamingStatsConfig::kMin;
constexpr StreamingStatsConfig kMaxOnly = StreamingStatsConfig::kMax;
constexpr StreamingStatsConfig kStdevOnly = StreamingStatsConfig::kStdev;
constexpr StreamingStatsConfig kMinAndMax =
    StreamingStatsConfig::kMin | StreamingStatsConfig::kMax;
constexpr StreamingStatsConfig kNoOptionalStatistics =
    StreamingStatsConfig::kNone;

// The type depends only on which statistics are named.
static_assert(std::is_same_v<
              pw::numeric::StreamingStats<uint32_t, kMinAndMax>,
              pw::numeric::StreamingStats<uint32_t,
                                          StreamingStatsConfig::kMax |
                                              StreamingStatsConfig::kMin>>);
static_assert(
    std::is_same_v<pw::numeric::StreamingStats<uint32_t>,
                   pw::numeric::StreamingStats<
                       uint32_t,
                       StreamingStatsConfig::kMin | StreamingStatsConfig::kMax |
                           StreamingStatsConfig::kStdev |
                           StreamingStatsConfig::kPartialValues>>);

// The size tests compare a `StreamingStats` to a struct of the fields that it
// is expected to store, so that they hold for any size and alignment of
// `size_t`, the value type, and the floating-point types.

TEST(StreamingStatsSize, NoOptionalStatisticsStoresCountAndTotal) {
  struct Expected {
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(
      sizeof(pw::numeric::StreamingStats<uint32_t, kNoOptionalStatistics>),
      sizeof(Expected));
}

TEST(StreamingStatsSize, NoOptionalStatisticsWithA64BitValueType) {
  struct Expected {
    uint64_t total;
    size_t count;
  };

  EXPECT_EQ(
      sizeof(pw::numeric::StreamingStats<uint64_t, kNoOptionalStatistics>),
      sizeof(Expected));
}

TEST(StreamingStatsSize, NoOptionalStatisticsWithADoubleValueType) {
  struct Expected {
    double total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<double, kNoOptionalStatistics>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, MinOnlyAddsOneValue) {
  struct Expected {
    uint32_t min;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t, kMinOnly>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, MaxOnlyAddsOneValue) {
  struct Expected {
    uint32_t max;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t, kMaxOnly>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, StdevOnlyAddsTwoFloats) {
  struct Expected {
    float sum_squared_differences;
    float running_average;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t, kStdevOnly>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, MinAndMaxAddsTwoValues) {
  struct Expected {
    uint32_t min;
    uint32_t max;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t, kMinAndMax>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, AllStatisticsStoresEveryField) {
  struct Expected {
    uint32_t min;
    uint32_t max;
    float sum_squared_differences;
    float running_average;
    uint32_t partial;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t>), sizeof(Expected));
}

TEST(StreamingStatsSize, PartialValuesAddOneValue) {
  struct Expected {
    uint32_t partial;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(
      sizeof(pw::numeric::StreamingStats<uint32_t,
                                         StreamingStatsConfig::kPartialValues>),
      sizeof(Expected));
}

TEST(StreamingStatsSize, ExcludingStatisticsShrinksTheObject) {
  EXPECT_LT(
      sizeof(pw::numeric::StreamingStats<uint32_t, kNoOptionalStatistics>),
      sizeof(pw::numeric::StreamingStats<uint32_t>));
}

TEST(StreamingStatsSize, MinMaxAndTotalHaveTheSizeOfTheValueType) {
  struct Expected {
    uint8_t min;
    uint8_t max;
    uint8_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint8_t, kMinAndMax>),
            sizeof(Expected));
}

TEST(StreamingStatsSize, DoubleStoresDeviationStateAsDouble) {
  struct Expected {
    uint32_t min;
    uint32_t max;
    double sum_squared_differences;
    double running_average;
    uint32_t partial;
    uint32_t total;
    size_t count;
  };

  EXPECT_EQ(sizeof(pw::numeric::StreamingStats<uint32_t,
                                               StreamingStatsConfig::kAll,
                                               double>),
            sizeof(Expected));
}

TEST(StreamingStats, NoValuesReturnsZeros) {
  const pw::numeric::StreamingStats<uint32_t> stats;

  EXPECT_EQ(stats.count(), 0u);
  EXPECT_EQ(stats.total(), 0u);
  EXPECT_EQ(stats.min(), 0u);
  EXPECT_EQ(stats.max(), 0u);
  EXPECT_FLOAT_EQ(stats.average(), 0.0f);
  EXPECT_FLOAT_EQ(stats.variance(), 0.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 0.0f);
}

TEST(StreamingStats, OneValueHasNoVariance) {
  pw::numeric::StreamingStats<uint32_t> stats;

  stats.Add(500);

  EXPECT_EQ(stats.count(), 1u);
  EXPECT_EQ(stats.total(), 500u);
  EXPECT_EQ(stats.min(), 500u);
  EXPECT_EQ(stats.max(), 500u);
  EXPECT_FLOAT_EQ(stats.average(), 500.0f);
  EXPECT_FLOAT_EQ(stats.variance(), 0.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 0.0f);
}

TEST(StreamingStats, SeveralValuesAccumulate) {
  pw::numeric::StreamingStats<uint32_t> stats;

  for (const uint32_t value : {2u, 4u, 4u, 4u, 5u, 5u, 7u, 9u}) {
    stats.Add(value);
  }

  EXPECT_EQ(stats.count(), 8u);
  EXPECT_EQ(stats.total(), 40u);
  EXPECT_EQ(stats.min(), 2u);
  EXPECT_EQ(stats.max(), 9u);
  EXPECT_FLOAT_EQ(stats.average(), 5.0f);
  // The population variance: 32 / 8.
  EXPECT_FLOAT_EQ(stats.variance(), 4.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 2.0f);
}

TEST(StreamingStats, ZeroIsTheMinimum) {
  pw::numeric::StreamingStats<uint32_t> stats;

  stats.Add(10);
  stats.Add(0);

  EXPECT_EQ(stats.min(), 0u);
  EXPECT_EQ(stats.max(), 10u);
}

TEST(StreamingStats, NegativeValues) {
  pw::numeric::StreamingStats<int32_t> stats;

  stats.Add(-30);
  stats.Add(-10);

  EXPECT_EQ(stats.total(), -40);
  EXPECT_EQ(stats.min(), -30);
  EXPECT_EQ(stats.max(), -10);
  EXPECT_FLOAT_EQ(stats.average(), -20.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 10.0f);
}

TEST(StreamingStats, FloatingPointValues) {
  pw::numeric::StreamingStats<float> stats;

  stats.Add(0.25f);
  stats.Add(0.75f);

  EXPECT_FLOAT_EQ(stats.total(), 1.0f);
  EXPECT_FLOAT_EQ(stats.min(), 0.25f);
  EXPECT_FLOAT_EQ(stats.max(), 0.75f);
  EXPECT_FLOAT_EQ(stats.average(), 0.5f);
  EXPECT_FLOAT_EQ(stats.stdev(), 0.25f);
}

TEST(StreamingStats, LargeValuesKeepSmallDeviation) {
  pw::numeric::StreamingStats<uint64_t> stats;

  // The variance of these values is smaller than the spacing of `float`s near
  // their squares, so a sum of squares would lose the deviation to rounding.
  stats.Add(10'000'000);
  stats.Add(10'002'000);

  EXPECT_FLOAT_EQ(stats.average(), 10'001'000.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 1000.0f);
}

TEST(StreamingStats, DoubleKeepsDigitsThatFloatLoses) {
  pw::numeric::StreamingStats<uint64_t, StreamingStatsConfig::kAll, double>
      stats;

  // 2^24 + 1 is not representable as a `float`.
  stats.Add(16'777'217);
  stats.Add(16'777'219);

  EXPECT_DOUBLE_EQ(stats.average(), 16'777'218.0);
  EXPECT_DOUBLE_EQ(stats.stdev(), 1.0);
}

TEST(StreamingStats, TotalHasTheValueType) {
  pw::numeric::StreamingStats<uint8_t> stats;

  stats.Add(100);
  stats.Add(100);

  static_assert(std::is_same_v<decltype(stats.total()), uint8_t>);
  EXPECT_EQ(stats.total(), 200u);
}

TEST(StreamingStats, AverageOfIntegersFromTheTotalKeepsTheFraction) {
  pw::numeric::StreamingStats<int32_t, kNoOptionalStatistics> stats;

  stats.Add(-1);
  stats.Add(-2);

  EXPECT_FLOAT_EQ(stats.average(), -1.5f);
}

TEST(StreamingStats, AverageOfDoublesWhoseTotalExceedsFloat) {
  pw::numeric::StreamingStats<double, StreamingStatsConfig::kNone> stats;

  // The total, 4e38, is larger than the largest `float`.
  for (int i = 0; i < 4; ++i) {
    stats.Add(1e38);
  }

  EXPECT_FLOAT_EQ(stats.average(), 1e38f);
}

TEST(StreamingStats, AverageWithStdevDoesNotDependOnTheTotal) {
  pw::numeric::StreamingStats<uint8_t, kStdevOnly> stats;

  // The total, 400, overflows a `uint8_t`.
  stats.Add(200);
  stats.Add(200);

  EXPECT_FLOAT_EQ(stats.average(), 200.0f);
}

TEST(StreamingStats, ResetDiscardsValues) {
  pw::numeric::StreamingStats<uint32_t> stats;
  stats.Add(10);
  stats.Add(30);

  stats.Reset();

  EXPECT_EQ(stats.count(), 0u);
  EXPECT_EQ(stats.total(), 0u);
  EXPECT_EQ(stats.min(), 0u);
  EXPECT_EQ(stats.max(), 0u);
  EXPECT_FLOAT_EQ(stats.average(), 0.0f);
  EXPECT_FLOAT_EQ(stats.variance(), 0.0f);
}

TEST(StreamingStats, AddAfterResetStartsOver) {
  pw::numeric::StreamingStats<uint32_t> stats;
  stats.Add(10);
  stats.Reset();

  stats.Add(500);

  EXPECT_EQ(stats.count(), 1u);
  EXPECT_EQ(stats.total(), 500u);
  EXPECT_EQ(stats.min(), 500u);
  EXPECT_EQ(stats.max(), 500u);
  EXPECT_FLOAT_EQ(stats.average(), 500.0f);
  EXPECT_FLOAT_EQ(stats.variance(), 0.0f);
}

TEST(StreamingStats, MinOnly) {
  pw::numeric::StreamingStats<uint32_t, kMinOnly> stats;

  stats.Add(30);
  stats.Add(10);

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.min(), 10u);

#if PW_NC_TEST(MaxRequiresIncludeMax)
  PW_NC_EXPECT("requires StreamingStatsConfig::kMax");
  [[maybe_unused]] auto max = stats.max();
#endif  // PW_NC_TEST
}

TEST(StreamingStats, MaxOnly) {
  pw::numeric::StreamingStats<uint32_t, kMaxOnly> stats;

  stats.Add(10);
  stats.Add(30);

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.max(), 30u);

#if PW_NC_TEST(MinRequiresIncludeMin)
  PW_NC_EXPECT("requires StreamingStatsConfig::kMin");
  [[maybe_unused]] auto min = stats.min();
#endif  // PW_NC_TEST
}

TEST(StreamingStats, NoOptionalStatistics) {
  pw::numeric::StreamingStats<uint32_t, kNoOptionalStatistics> stats;

  stats.Add(10);
  stats.Add(30);

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.total(), 40u);
  EXPECT_FLOAT_EQ(stats.average(), 20.0f);

#if PW_NC_TEST(VarianceRequiresIncludeStdev)
  PW_NC_EXPECT("requires StreamingStatsConfig::kStdev");
  [[maybe_unused]] auto variance = stats.variance();
#elif PW_NC_TEST(StdevRequiresIncludeStdev)
  PW_NC_EXPECT("requires StreamingStatsConfig::kStdev");
  [[maybe_unused]] auto stdev = stats.stdev();
#endif  // PW_NC_TEST
}

TEST(StreamingStats, StdevOnly) {
  pw::numeric::StreamingStats<uint32_t, kStdevOnly> stats;

  stats.Add(10);
  stats.Add(30);

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_FLOAT_EQ(stats.variance(), 100.0f);
  EXPECT_FLOAT_EQ(stats.stdev(), 10.0f);
}

PW_CONSTEXPR_TEST(StreamingStats, ResetWithNoOptionalStatistics, {
  pw::numeric::StreamingStats<int32_t, kNoOptionalStatistics> stats;
  stats.Add(10);
  stats.Add(30);

  stats.Reset();

  PW_TEST_EXPECT_EQ(stats.count(), 0u);
  PW_TEST_EXPECT_EQ(stats.total(), 0);
  PW_TEST_EXPECT_EQ(stats.average(), 0.0f);
});

TEST(StreamingStats, PartialValuesAreSubmittedAsOneValue) {
  pw::numeric::StreamingStats<uint32_t> stats;

  stats.AddPartial(1);
  stats.AddPartial(2);
  stats.AddPartial(3);
  stats.SubmitPartial();

  EXPECT_EQ(stats.count(), 1u);
  EXPECT_EQ(stats.total(), 6u);
  EXPECT_EQ(stats.min(), 6u);
  EXPECT_EQ(stats.max(), 6u);
  EXPECT_FLOAT_EQ(stats.average(), 6.0f);
}

TEST(StreamingStats, PartialValueIsNotCountedUntilSubmitted) {
  pw::numeric::StreamingStats<uint32_t> stats;

  stats.AddPartial(5);

  EXPECT_EQ(stats.count(), 0u);
  EXPECT_EQ(stats.total(), 0u);
}

TEST(StreamingStats, SubmitPartialStartsANewPartialValue) {
  pw::numeric::StreamingStats<uint32_t> stats;
  stats.AddPartial(1);
  stats.SubmitPartial();

  stats.AddPartial(4);
  stats.AddPartial(6);
  stats.SubmitPartial();

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.total(), 11u);
  EXPECT_EQ(stats.min(), 1u);
  EXPECT_EQ(stats.max(), 10u);
}

TEST(StreamingStats, SubmitPartialWithNoPartialValueAddsZero) {
  pw::numeric::StreamingStats<uint32_t> stats;
  stats.Add(10);

  stats.SubmitPartial();

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.total(), 10u);
  EXPECT_EQ(stats.min(), 0u);
}

TEST(StreamingStats, AddDoesNotChangeThePartialValue) {
  pw::numeric::StreamingStats<uint32_t> stats;

  stats.AddPartial(1);
  stats.Add(10);
  stats.AddPartial(2);
  stats.SubmitPartial();

  EXPECT_EQ(stats.count(), 2u);
  EXPECT_EQ(stats.total(), 13u);
  EXPECT_EQ(stats.min(), 3u);
  EXPECT_EQ(stats.max(), 10u);
}

TEST(StreamingStats, ResetDiscardsThePartialValue) {
  pw::numeric::StreamingStats<uint32_t> stats;
  stats.AddPartial(5);

  stats.Reset();
  stats.AddPartial(1);
  stats.SubmitPartial();

  EXPECT_EQ(stats.count(), 1u);
  EXPECT_EQ(stats.total(), 1u);
}

TEST(StreamingStats, PartialValuesCanBeExcluded) {
  [[maybe_unused]] pw::numeric::StreamingStats<uint32_t, kMinAndMax> stats;

#if PW_NC_TEST(AddPartialRequiresPartialValues)
  PW_NC_EXPECT("AddPartial.. requires StreamingStatsConfig::kPartialValues");
  stats.AddPartial(1);
#elif PW_NC_TEST(SubmitPartialRequiresPartialValues)
  PW_NC_EXPECT("SubmitPartial.. requires StreamingStatsConfig::kPartialValues");
  stats.SubmitPartial();
#endif  // PW_NC_TEST
}

PW_CONSTEXPR_TEST(StreamingStats, PartialValuesInConstantEvaluation, {
  pw::numeric::StreamingStats<int32_t, StreamingStatsConfig::kPartialValues>
      stats;
  stats.AddPartial(1);
  stats.AddPartial(3);
  stats.SubmitPartial();

  PW_TEST_EXPECT_EQ(stats.count(), 1u);
  PW_TEST_EXPECT_EQ(stats.total(), 4);
});

PW_CONSTEXPR_TEST(StreamingStats, ConstantEvaluation, {
  pw::numeric::StreamingStats<int32_t> stats;
  stats.Add(1);
  stats.Add(3);

  PW_TEST_EXPECT_EQ(stats.count(), 2u);
  PW_TEST_EXPECT_EQ(stats.total(), 4);
  PW_TEST_EXPECT_EQ(stats.min(), 1);
  PW_TEST_EXPECT_EQ(stats.max(), 3);
  PW_TEST_EXPECT_EQ(stats.average(), 2.0f);
  PW_TEST_EXPECT_EQ(stats.variance(), 1.0f);
});

}  // namespace

# Copyright 2024 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.

include($ENV{PW_ROOT}/pw_build/pigweed.cmake)

pw_add_library(pw_numeric.absolute_value INTERFACE
  HEADERS
    public/pw_numeric/absolute_value.h
  PUBLIC_INCLUDES
    public
)

pw_add_test(pw_numeric.absolute_value_test
  SOURCES
    absolute_value_test.cc
  PRIVATE_DEPS
    pw_numeric.absolute_value
    pw_unit_test.constexpr
  GROUPS
    modules
    pw_numeric
)

pw_add_library(pw_numeric.checked_arithmetic INTERFACE
  HEADERS
    public/pw_numeric/checked_arithmetic.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_assert.assert
    pw_third_party.fuchsia.stdcompat
)

pw_add_test(pw_numeric.checked_arithmetic_test
  SOURCES
    checked_arithmetic_test.cc
  PRIVATE_DEPS
    pw_numeric.checked_arithmetic
    pw_unit_test.constexpr
  GROUPS
    modules
    pw_numeric
)
pw_add_library(pw_numeric.integer_division INTERFACE
  HEADERS
    public/pw_numeric/integer_division.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_numeric.absolute_value
    pw_numeric.checked_arithmetic
)

pw_add_test(pw_numeric.integer_division_test
  SOURCES
    integer_division_test.cc
  PRIVATE_DEPS
    pw_numeric.integer_division
    pw_unit_test.constexpr
  GROUPS
    modules
    pw_numeric
)

pw_add_library(pw_numeric.rounding INTERFACE
  HEADERS
    public/pw_numeric/rounding.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_assert
    pw_numeric.checked_arithmetic
)

pw_add_test(pw_numeric.rounding_test
  SOURCES
    rounding_test.cc
  PRIVATE_DEPS
    pw_numeric.rounding
    pw_unit_test.constexpr
  GROUPS
    modules
    pw_numeric
)

pw_add_library(pw_numeric.saturating_arithmetic INTERFACE
  HEADERS
    public/pw_numeric/saturating_arithmetic.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_numeric.checked_arithmetic
)

pw_add_test(pw_numeric.saturating_arithmetic_test
  SOURCES
    saturating_arithmetic_test.cc
  PRIVATE_DEPS
    pw_numeric.saturating_arithmetic
    pw_unit_test.constexpr
)

pw_add_library(pw_numeric.streaming_stats INTERFACE
  HEADERS
    public/pw_numeric/streaming_stats.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_preprocessor
)

pw_add_test(pw_numeric.streaming_stats_test
  SOURCES
    streaming_stats_test.cc
  PRIVATE_DEPS
    pw_compilation_testing._pigweed_only_negative_compilation
    pw_numeric.streaming_stats
    pw_unit_test.constexpr
  GROUPS
    modules
    pw_numeric
)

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

#include "pw_compilation_testing/negative_compilation.h"

// Test config.h directly before any standard library headers (such as
// <optional> via poll.h) are included, because libstdc++ rejects synthetic
// __cpp_exceptions definitions when compiled with -fno-exceptions.
#if PW_NC_TEST(RejectsCppExceptions)
PW_NC_EXPECT("pw_async2 is not exception-safe");
PW_NC_EXPECT("PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK");
PW_NC_EXPECT(
    "pigweed\.dev/pw_async2/guides\.html#disabling-the-exceptions-check");
#undef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#define __cpp_exceptions 199711L
#include "pw_async2/internal/config.h"
#undef __cpp_exceptions
#elif PW_NC_TEST(RejectsGnuExceptions)
PW_NC_EXPECT("pw_async2 is not exception-safe");
#undef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#define __EXCEPTIONS 1
#include "pw_async2/internal/config.h"
#undef __EXCEPTIONS
#elif PW_NC_TEST(RejectsMsvcExceptions)
PW_NC_EXPECT("pw_async2 is not exception-safe");
#undef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#define _CPPUNWIND 1
#include "pw_async2/internal/config.h"
#undef _CPPUNWIND
#elif PW_NC_TEST(RejectsWhenCheckExplicitlyEnabled)
PW_NC_EXPECT("pw_async2 is not exception-safe");
#undef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#define PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK 0
#define __cpp_exceptions 199711L
#include "pw_async2/internal/config.h"
#undef __cpp_exceptions
#endif  // PW_NC_TEST

#include "pw_async2/poll.h"

#ifndef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#error "pw_async2/poll.h must include pw_async2/internal/config.h"
#endif  // PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK

#include "pw_unit_test/framework.h"

namespace {

TEST(ExceptionsCheck, PollHeaderIncludesConfig) {
  EXPECT_TRUE(pw::async2::Poll<int>(pw::async2::Ready(1)).IsReady());
}

}  // namespace

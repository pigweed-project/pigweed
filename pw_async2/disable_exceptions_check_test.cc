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

#if !defined(__cpp_exceptions) && !defined(__EXCEPTIONS) && !defined(_CPPUNWIND)
#define _PW_ASYNC2_TEST_SYNTHETIC_EXCEPTIONS 1
#define __cpp_exceptions 199711L
#define __EXCEPTIONS 1
#define _CPPUNWIND 1
#else
#define _PW_ASYNC2_TEST_SYNTHETIC_EXCEPTIONS 0
#endif  // !defined(__cpp_exceptions) && !defined(__EXCEPTIONS) &&
        // !defined(_CPPUNWIND)

#include "pw_async2/internal/config.h"

#if _PW_ASYNC2_TEST_SYNTHETIC_EXCEPTIONS
#undef __cpp_exceptions
#undef __EXCEPTIONS
#undef _CPPUNWIND
#endif  // _PW_ASYNC2_TEST_SYNTHETIC_EXCEPTIONS
#undef _PW_ASYNC2_TEST_SYNTHETIC_EXCEPTIONS

#include "pw_async2/poll.h"
#include "pw_async2/waker.h"
#include "pw_unit_test/framework.h"

static_assert(PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK == 1,
              "Expected PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK=1 from "
              ":disable_exceptions_check");

namespace {

using pw::async2::Poll;
using pw::async2::Ready;
using pw::async2::Waker;

TEST(DisableExceptionsCheck, CompilesWithExceptionsEnabled) {
  Poll<int> poll = Ready(42);
  EXPECT_TRUE(poll.IsReady());
  EXPECT_EQ(*poll, 42);

  Waker waker;
  EXPECT_TRUE(waker.IsEmpty());
}

}  // namespace

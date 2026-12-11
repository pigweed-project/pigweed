// Copyright 2025 The Pigweed Authors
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

// Configuration macros for the pw_async2 module.
#pragma once

/// @submodule{pw_async2,config}

/// Controls how the `wait_reason_string` argument to `PW_ASYNC_STORE_WAKER` and
/// `PW_ASYNC_CLONE_WAKER` is used.  If enabled, wait reasons are stored within
/// their wakers, allowing easier debugging of sleeping tasks.
///
/// Enabled by default.
///
/// Note: The module dependencies of `pw_async2` vary based on on the value of
/// `PW_ASYNC2_DEBUG_WAIT_REASON`.  When building pw_async2 with Bazel, you
/// should NOT set this module config value directly. Instead, tell the build
/// system which value you wish to select by adding one of the following
/// constraint_values to the target platform:
///
///   - `@pigweed//pw_async2:debug_wait_reason_disabled`
///   - `@pigweed//pw_async2:debug_wait_reason_enabled` (default)
#ifndef PW_ASYNC2_DEBUG_WAIT_REASON
#define PW_ASYNC2_DEBUG_WAIT_REASON 1
#endif  // PW_ASYNC2_DEBUG_WAIT_REASON

/// The log level to use for this module. Logs below this level are omitted.
#ifndef PW_ASYNC2_LOG_LEVEL
#define PW_ASYNC2_LOG_LEVEL PW_LOG_LEVEL_INFO
#endif  // PW_ASYNC2_LOG_LEVEL

/// Controls whether `Task::RunInDispatcher` asserts that all woken wakers are
/// handled by the task before returning. If enabled, any unhandled woken waker
/// results in a fatal check failure.
///
/// Disabled by default.
#ifndef PW_ASYNC2_CONFIG_ASSERT_LEAKED_WAKES
#define PW_ASYNC2_CONFIG_ASSERT_LEAKED_WAKES 0
#endif  // PW_ASYNC2_CONFIG_ASSERT_LEAKED_WAKES

/// Controls whether `pw_async2` disables its compile-time check rejecting
/// builds with C++ exceptions enabled.
///
/// `pw_async2` is not exception-safe and does not support C++ exceptions;
/// builds should normally compile with exceptions disabled (e.g.,
/// `-fno-exceptions`). By default (`0`), compiling `pw_async2` headers with
/// C++ exceptions enabled fails with a `static_assert`.
///
/// Set to `1` only as a temporary escape hatch when exceptions cannot yet be
/// disabled in compiler or tooling flags (such as `bindgen` invocations that
/// do not forward `-fno-exceptions`).
///
/// See [Disabling the exceptions
/// check](../../pw_async2/guides.html#disabling-the-exceptions-check) for
/// build-system configuration examples.
///
/// Disabled by default (`0`, meaning the compile-time check is active).
#ifndef PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#define PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK 0
#endif  // PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK

/// @endsubmodule

// pw_async2 is not exception-safe and does not support C++ exceptions.
#if !PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK
#if defined(__cpp_exceptions) || defined(__EXCEPTIONS) || defined(_CPPUNWIND)
static_assert(
    false,
    "pw_async2 is not exception-safe and does not support C++ exceptions. "
    "Compile with exceptions disabled (e.g., -fno-exceptions). To "
    "temporarily bypass this check (e.g., for tooling or during migration), "
    "set PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK=1 in your module "
    "configuration. See "
    "https://pigweed.dev/pw_async2/guides.html#disabling-the-exceptions-check");
#endif  // defined(__cpp_exceptions) || defined(__EXCEPTIONS) ||
        // defined(_CPPUNWIND)
#endif  // !PW_ASYNC2_CONFIG_DISABLE_EXCEPTIONS_CHECK

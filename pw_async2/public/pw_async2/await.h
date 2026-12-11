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

#include "pw_async2/try.h"
#include "pw_preprocessor/arguments.h"

/// @submodule{pw_async2,poll}

/// @brief Poll and resolve a future or return `Pending` if not ready.
///
/// `PW_AWAIT` polls the provided future, returning `Pending` from the current
/// function if the future is not yet ready. When the future completes,
/// `PW_AWAIT` assigns its result to `variable_declaration`, if one is given.
/// This macro is convenient for writing `DoPend` implementations that need to
/// wait on other futures.
///
/// Use `PW_AWAIT` only in a function that returns a `Poll`, such as
/// `Task::DoPend` or the `Pend` function of a composite future. The function
/// returns when the future is pending and starts again from the top when the
/// task is woken, so local variables do not keep their values across a
/// `PW_AWAIT`. Store the future, and any state that must survive, in member
/// variables.
///
/// @warning
/// `PW_AWAIT` does not extend the lifetime of the future. The future must
/// remain valid until it completes. Do not use `PW_AWAIT` with temporary
/// futures unless you are certain they will complete immediately.
///
/// @warning
/// `variable_declaration` must not contain a comma outside parentheses. Use
/// `auto` for a type that has one.
///
/// Parameters:
/// * `variable_declaration` - (Optional) The variable declaration to which
///   the future's result will be assigned. For example: `auto result` or
///   `int value`. An existing variable also works.
/// * `future` - The `pw::async2::Future` to poll.
/// * `context` - The `pw::async2::Context&` with which to poll the future.
///
/// `PW_AWAIT` has two forms. `PW_AWAIT(future, context)` waits for `future`
/// to complete. Use it for futures that return `void`.
/// `PW_AWAIT(variable_declaration, future, context)` waits for `future` to
/// complete and assigns the result to `variable_declaration`.
///
/// @code{.cpp}
///   // Wait for a void future:
///   PW_AWAIT(void_future_, cx);
///
///   // Wait for a value and declare a local or assign to an existing variable:
///   PW_AWAIT(auto result, value_future_, cx);
///   PW_AWAIT(member_value_, int_future_, cx);
///
///   // Create the future, unless one is already in progress.
///   if (!future_.is_pendable()) {
///     future_ = sensor_.Read();
///   }
///   PW_AWAIT(auto reading, future_, cx);
/// @endcode
///
/// `PW_AWAIT` expands to code that pends the future, checks for readiness, and
/// returns `Pending` or unwraps the value.
///
/// For example, `PW_AWAIT(auto value, future, cx)` expands roughly to:
/// @code{.cpp}
///   auto&& _pw_poll_result = future.Pend(cx);
///   if (_pw_poll_result.IsPending()) {
///     return Pending();
///   }
///   auto value = std::move(*_pw_poll_result);
/// @endcode
#define PW_AWAIT(...) PW_DELEGATE_BY_ARG_COUNT(_PW_AWAIT_, __VA_ARGS__)

/// @endsubmodule

#define _PW_AWAIT_2(future, cx) PW_TRY_READY((future).Pend(cx))
#define _PW_AWAIT_3(lhs, future, cx) PW_TRY_READY_ASSIGN(lhs, (future).Pend(cx))

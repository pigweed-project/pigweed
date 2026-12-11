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
#pragma once

/// @submodule{pw_async2,poll}

/// Returns `Pending()` from the enclosing function if `expr` is pending.
///
/// To poll a future, use `PW_AWAIT` instead.
///
/// @param[in] expr An expression that evaluates to a `pw::async2::Poll<T>`.
#define PW_TRY_READY(expr)            \
  do {                                \
    if ((expr).IsPending()) {         \
      return ::pw::async2::Pending(); \
    }                                 \
  } while (0)

/// Returns `Pending()` from the enclosing function if `expression` is pending.
/// Otherwise, assigns its inner value to `lhs`.
///
/// To poll a future, use `PW_AWAIT` instead.
///
/// @param[out] lhs A variable declaration, such as `auto result`, or an
///     assignable lvalue. It receives the inner value.
/// @param[in] expression An expression that evaluates to a
///     `pw::async2::Poll<T>`.
#define PW_TRY_READY_ASSIGN(lhs, expression) \
  _PW_TRY_READY_ASSIGN(_PW_TRY_READY_UNIQUE(__LINE__), lhs, expression)

/// @endsubmodule

#define _PW_TRY_READY_ASSIGN(result, lhs, expr) \
  auto&& result = (expr);                       \
  if (result.IsPending()) {                     \
    return ::pw::async2::Pending();             \
  }                                             \
  lhs = std::move(*result)

#define _PW_TRY_READY_UNIQUE(line) _PW_TRY_READY_UNIQUE_EXPANDED(line)
#define _PW_TRY_READY_UNIQUE_EXPANDED(line) _pw_try_unique_name_##line

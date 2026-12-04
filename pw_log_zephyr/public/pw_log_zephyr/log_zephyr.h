// Copyright 2021 The Pigweed Authors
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

#include <stdarg.h>

#include "pw_preprocessor/compiler.h"
#include "pw_preprocessor/util.h"

PW_EXTERN_C_START

/// Emits a Pigweed log message through Zephyr's logging subsystem.
///
/// @param level Pigweed log level (`PW_LOG_LEVEL_*`).
/// @param fmt Printf-style format string. Must have static storage duration
///     (such as a string literal) because Zephyr deferred logging stores the
///     format string pointer without copying it.
void pw_log_zephyr_HandleLog(int level, const char* fmt, ...)
    PW_PRINTF_FORMAT(2, 3);

/// `va_list` overload of `pw_log_zephyr_HandleLog`.
void pw_log_zephyr_HandleLogVaList(int level, const char* fmt, va_list args);

PW_EXTERN_C_END

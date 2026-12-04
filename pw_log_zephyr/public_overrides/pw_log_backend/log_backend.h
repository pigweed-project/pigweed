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

// IWYU pragma: private, include "pw_log/log.h"

#include "pw_log_zephyr/log_zephyr.h"  // IWYU pragma: export
#include "pw_preprocessor/arguments.h"

#define PW_HANDLE_LOG(level, module, flags, message, ...)                   \
  do {                                                                      \
    (void)(flags);                                                          \
    pw_log_zephyr_HandleLog((level),                                        \
                            module " " message PW_COMMA_ARGS(__VA_ARGS__)); \
  } while (0)

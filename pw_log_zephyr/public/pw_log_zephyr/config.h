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

#include <zephyr/logging/log_core.h>

#if defined(PW_LOG_ZEPHYR_CONFIG_HEADER)
#include PW_LOG_ZEPHYR_CONFIG_HEADER
#endif  // defined(PW_LOG_ZEPHYR_CONFIG_HEADER)

/// Zephyr logging module name used to register Pigweed logs.
#ifndef PW_LOG_ZEPHYR_MODULE_NAME
#define PW_LOG_ZEPHYR_MODULE_NAME pigweed
#endif  // PW_LOG_ZEPHYR_MODULE_NAME

/// Maximum compiled-in Zephyr log level for the Pigweed log module.
///
/// Defaults to `CONFIG_PIGWEED_LOG_LEVEL` when defined by Kconfig, or
/// `LOG_LEVEL_DBG` otherwise so per-file `PW_LOG_LEVEL` controls filtering.
#ifndef PW_LOG_ZEPHYR_LOG_LEVEL
#if defined(CONFIG_PIGWEED_LOG_LEVEL)
#define PW_LOG_ZEPHYR_LOG_LEVEL CONFIG_PIGWEED_LOG_LEVEL
#else
#define PW_LOG_ZEPHYR_LOG_LEVEL LOG_LEVEL_DBG
#endif  // defined(CONFIG_PIGWEED_LOG_LEVEL)
#endif  // PW_LOG_ZEPHYR_LOG_LEVEL

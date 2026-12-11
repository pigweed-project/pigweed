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

pw_add_module_config(pw_atomic_CONFIG)

pw_add_library(pw_atomic.config INTERFACE
  HEADERS
    pw_atomic_private/config.h
  PUBLIC_INCLUDES
    .
  PUBLIC_DEPS
    ${pw_atomic_CONFIG}
)

# Uniprocessor-only software `__atomic_*` library using local `PRIMASK`
# interrupt masking (not SMP-safe). Provides 1/2/4/8-byte helpers on
# single-core ARMv6-M targets (lacking `LDREX`/`STREX`) and 8-byte plus generic
# helpers on single-core ARMv7-M/v7E-M/v8-M targets (lacking 64-bit
# `LDREXD`/`STREXD`). Requires defining `PW_ATOMIC_CONFIG_SMP=0`.
pw_add_library(pw_atomic.atomic_cortex_m_single_core STATIC
  PRIVATE_DEPS
    pw_atomic.config
    pw_preprocessor
  SOURCES
    atomic_cortex_m_single_core.c
)

# TODO: b/595365818 - Remove deprecated target once downstream consumers migrate
# to `pw_atomic.atomic_cortex_m_single_core` and define
# `PW_ATOMIC_CONFIG_SMP=0`.
pw_add_library(pw_atomic.atomic_cortex_m STATIC
  PRIVATE_DEFINES
    _PW_ATOMIC_ALLOW_UNCONFIGURED_DEPRECATED_ALIAS=1
  PRIVATE_DEPS
    pw_atomic.config
    pw_preprocessor
  SOURCES
    atomic_cortex_m_single_core.c
)

# CMake does not yet support building docs.

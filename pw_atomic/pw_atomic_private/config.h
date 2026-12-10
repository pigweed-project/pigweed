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

// User-provided header to optionally override options in this file.
#if defined(PW_ATOMIC_CONFIG_HEADER)
#include PW_ATOMIC_CONFIG_HEADER
#endif  // defined(PW_ATOMIC_CONFIG_HEADER)

// Whether the target runs in a symmetric multiprocessing (SMP) / multi-core
// configuration (`1`) or strictly on a single core / uniprocessor (`0`).
//
// Single-core-only implementations such as `atomic_cortex_m_single_core.c`
// fail to compile unless `PW_ATOMIC_CONFIG_SMP` is explicitly set to `0` (or,
// in Bazel, the platform declares `//pw_atomic:uniprocessor_compatible`).
#if !defined(PW_ATOMIC_CONFIG_SMP)
#if defined(_PW_ATOMIC_BAZEL_UNIPROCESSOR_COMPATIBLE) && \
    _PW_ATOMIC_BAZEL_UNIPROCESSOR_COMPATIBLE
#define PW_ATOMIC_CONFIG_SMP 0
// TODO: b/595365818 - Remove `_PW_ATOMIC_ALLOW_UNCONFIGURED_DEPRECATED_ALIAS`
// once the deprecated `atomic_cortex_m` target is removed.
#elif defined(_PW_ATOMIC_ALLOW_UNCONFIGURED_DEPRECATED_ALIAS) && \
    _PW_ATOMIC_ALLOW_UNCONFIGURED_DEPRECATED_ALIAS
#define PW_ATOMIC_CONFIG_SMP 0
#endif
#endif  // !defined(PW_ATOMIC_CONFIG_SMP)

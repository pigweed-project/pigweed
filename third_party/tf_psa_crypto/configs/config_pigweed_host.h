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

// Pigweed's default TF-PSA-Crypto configuration for host unit tests.

#pragma once

#define PW_TF_PSA_CRYPTO_HOST 1

#define MBEDTLS_PSA_BUILTIN_GET_ENTROPY
#define MBEDTLS_HMAC_DRBG_C
#define MBEDTLS_MD_C

// Windows host builds omit MBEDTLS_THREADING_C because TF-PSA-Crypto has no
// built-in Win32 mutex backend; concurrent PSA use is not synchronized on
// Windows.
#if !defined(_WIN32)
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD
#endif  // !defined(_WIN32)

#include "config_pigweed.h"

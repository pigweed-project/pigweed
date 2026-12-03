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

// Pigweed's default TF-PSA-Crypto configuration for MCU targets (and base
// configuration included by config_pigweed_host.h).
//
// Projects should strongly consider providing their own tailored configuration
// via the `@pigweed//third_party/tf_psa_crypto:tf_psa_crypto_config` label
// flag, or pointing `@pigweed//third_party/tf_psa_crypto:psa_crypto` at an
// existing PSA Crypto provider.

#pragma once

#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_STATIC_KEY_SLOTS
#define MBEDTLS_PSA_KEY_SLOT_COUNT 1
// Avoid per-call calloc/memcpy buffer copies in psa_hash_update/finish for
// in-process callers (required for zero-heap MCU targets). Do not enable when
// passing buffers across a shared-memory trust boundary; enabling this option
// also disallows overlapping input and output buffers in PSA functions.
#define MBEDTLS_PSA_ASSUME_EXCLUSIVE_BUFFERS

// Required on Windows (MinGW and _MSC_VER <= 1900) by
// tf_psa_crypto_check_config.h, and enables platform overrides on MCU targets.
#define MBEDTLS_PLATFORM_C

#define PSA_WANT_ALG_SHA_256 1

#if !defined(PW_TF_PSA_CRYPTO_HOST)
// Bare-metal / MCU defaults: avoid OS entropy (/dev/random, BCrypt) and avoid
// pulling libc heap/stdio symbols into freestanding firmware images.
// Applications calling RNG-dependent PSA APIs (such as key generation or
// psa_generate_random) on MCU must supply an entropy/RNG source via their own
// TF-PSA-Crypto config.
//
// core/psa_crypto.c defines psa_generate_random() (which references
// mbedtls_psa_external_get_random) in the same translation unit as
// psa_crypto_init() and psa_hash_*(). SHA-256-only MCU builds without an
// external RNG implementation therefore rely on -ffunction-sections with
// --gc-sections or -dead_strip to discard the unresolved symbol.
#define MBEDTLS_PSA_CRYPTO_EXTERNAL_RNG
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_PLATFORM_NO_STD_FUNCTIONS
#define MBEDTLS_PLATFORM_FPRINTF_MACRO(stream, format, ...) (0)
#define MBEDTLS_PLATFORM_PRINTF_MACRO(format, ...) (0)
#endif  // !defined(PW_TF_PSA_CRYPTO_HOST)

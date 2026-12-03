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

#include <psa/crypto.h>

#if defined(MBEDTLS_PRIVATE) && !defined(MBEDTLS_PSA_CRYPTO_C) && \
    !defined(MBEDTLS_PSA_CRYPTO_CLIENT)
#error \
    "<psa/crypto.h> resolved to an MbedTLS header without " \
    "MBEDTLS_PSA_CRYPTO_C or MBEDTLS_PSA_CRYPTO_CLIENT enabled. Check for " \
    "include-path shadowing from an MbedTLS 3.x dependency."
#endif

namespace pw::crypto::sha256::backend {

struct NativeSha256Context final {
  psa_hash_operation_t op = psa_hash_operation_init();

  NativeSha256Context() = default;
  ~NativeSha256Context() { psa_hash_abort(&op); }

  // PSA operation structs are implementation-defined and cannot be copied or
  // moved in memory, because hardware driver contexts can hold internal
  // pointers or state.
  NativeSha256Context(const NativeSha256Context&) = delete;
  NativeSha256Context& operator=(const NativeSha256Context&) = delete;
  NativeSha256Context(NativeSha256Context&&) = delete;
  NativeSha256Context& operator=(NativeSha256Context&&) = delete;
};

}  // namespace pw::crypto::sha256::backend

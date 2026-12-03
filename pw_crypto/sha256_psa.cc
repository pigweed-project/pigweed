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

#include "pw_crypto/sha256_psa.h"

#include <psa/crypto.h>

#include <cstddef>
#include <cstdint>

#include "pw_bytes/span.h"
#include "pw_crypto/sha256.h"
#include "pw_status/status.h"

namespace pw::crypto::sha256::backend {

Status DoInit(NativeSha256Context& ctx) {
  // `<psa/crypto.h>` requires `psa_crypto_init()` before any PSA operation and
  // provides no query API to check whether initialization already ran. The PSA
  // spec allows repeat calls, which return immediately once initialized.
  // Multi-threaded callers without `MBEDTLS_THREADING_C` must call
  // `psa_crypto_init()` once at startup before concurrent PSA Crypto use.
  if (psa_crypto_init() != PSA_SUCCESS) {
    return Status::Internal();
  }

  psa_hash_abort(&ctx.op);
  ctx.op = psa_hash_operation_init();
  if (psa_hash_setup(&ctx.op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
    psa_hash_abort(&ctx.op);
    return Status::Internal();
  }

  return OkStatus();
}

Status DoUpdate(NativeSha256Context& ctx, ConstByteSpan data) {
  if (psa_hash_update(&ctx.op,
                      reinterpret_cast<const uint8_t*>(data.data()),
                      data.size()) != PSA_SUCCESS) {
    psa_hash_abort(&ctx.op);
    return Status::Internal();
  }

  return OkStatus();
}

Status DoFinal(NativeSha256Context& ctx, ByteSpan out_digest) {
  if (out_digest.size() < kDigestSizeBytes) {
    psa_hash_abort(&ctx.op);
    return Status::InvalidArgument();
  }

  size_t hash_length = 0;
  if (psa_hash_finish(&ctx.op,
                      reinterpret_cast<uint8_t*>(out_digest.data()),
                      kDigestSizeBytes,
                      &hash_length) != PSA_SUCCESS ||
      hash_length != kDigestSizeBytes) {
    psa_hash_abort(&ctx.op);
    return Status::Internal();
  }

  return OkStatus();
}

}  // namespace pw::crypto::sha256::backend

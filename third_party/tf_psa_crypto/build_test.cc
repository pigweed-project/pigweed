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

#include <psa/crypto.h>

#include <array>
#include <cstddef>
#include <cstdint>

#include "pw_unit_test/framework.h"

namespace {

// FIPS 180-4 SHA-256("abc") test vector.
constexpr std::array<uint8_t, 3> kAbcInput = {'a', 'b', 'c'};
constexpr std::array<uint8_t, 32> kAbcSha256 = {
    0xba, 0x78, 0x16, 0xbf, 0x8f, 0x01, 0xcf, 0xea, 0x41, 0x41, 0x40,
    0xde, 0x5d, 0xae, 0x22, 0x23, 0xb0, 0x03, 0x61, 0xa3, 0x96, 0x17,
    0x7a, 0x9c, 0xb4, 0x10, 0xff, 0x61, 0xf2, 0x00, 0x15, 0xad,
};

TEST(TfPsaCrypto, Sha256Oneshot) {
  ASSERT_EQ(psa_crypto_init(), PSA_SUCCESS);

  std::array<uint8_t, PSA_HASH_LENGTH(PSA_ALG_SHA_256)> digest{};
  size_t digest_length = 0;
  ASSERT_EQ(psa_hash_compute(PSA_ALG_SHA_256,
                             kAbcInput.data(),
                             kAbcInput.size(),
                             digest.data(),
                             digest.size(),
                             &digest_length),
            PSA_SUCCESS);
  EXPECT_EQ(digest_length, kAbcSha256.size());
  for (size_t i = 0; i < kAbcSha256.size(); ++i) {
    EXPECT_EQ(digest[i], kAbcSha256[i]);
  }
}

TEST(TfPsaCrypto, Sha256Multipart) {
  ASSERT_EQ(psa_crypto_init(), PSA_SUCCESS);

  psa_hash_operation_t operation = psa_hash_operation_init();
  ASSERT_EQ(psa_hash_setup(&operation, PSA_ALG_SHA_256), PSA_SUCCESS);
  ASSERT_EQ(psa_hash_update(&operation, kAbcInput.data(), 1), PSA_SUCCESS);
  ASSERT_EQ(
      psa_hash_update(&operation, kAbcInput.data() + 1, kAbcInput.size() - 1),
      PSA_SUCCESS);

  std::array<uint8_t, PSA_HASH_LENGTH(PSA_ALG_SHA_256)> digest{};
  size_t digest_length = 0;
  ASSERT_EQ(
      psa_hash_finish(&operation, digest.data(), digest.size(), &digest_length),
      PSA_SUCCESS);
  EXPECT_EQ(digest_length, kAbcSha256.size());
  for (size_t i = 0; i < kAbcSha256.size(); ++i) {
    EXPECT_EQ(digest[i], kAbcSha256[i]);
  }
}

}  // namespace

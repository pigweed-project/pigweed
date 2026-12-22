
// Copyright 2024 The Pigweed Authors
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

#include <pw_assert/check.h>

#include <array>
#include <cinttypes>

#include "pw_bluetooth_sapphire/internal/host/common/int128.h"
#include "pw_bluetooth_sapphire/internal/host/common/uuid.h"

#ifndef SCNx8
#define SCNx8 "hhx"
#endif

namespace bt {
namespace {

// Format string that can be passed to sscanf. This allows sscanf to convert
// each octet into a uint8_t.
constexpr char kScanUuidFormatString[] =
    "%2" SCNx8 "%2" SCNx8 "%2" SCNx8 "%2" SCNx8
    "-"
    "%2" SCNx8 "%2" SCNx8
    "-"
    "%2" SCNx8 "%2" SCNx8
    "-"
    "%2" SCNx8 "%2" SCNx8
    "-"
    "%2" SCNx8 "%2" SCNx8 "%2" SCNx8 "%2" SCNx8 "%2" SCNx8 "%2" SCNx8;

// Parses the contents of a |uuid_string| and returns the result in |out_bytes|.
// Returns false if |uuid_string| does not represent a valid UUID.
// TODO(armansito): After having used UUID in camel-case words all over the
// place, I've decided that it sucks. I'm explicitly naming this using the
// "Uuid" style as a reminder to fix style elsewhere.
bool ParseUuidString(const std::string& uuid_string, UInt128* out_bytes) {
  PW_DCHECK(out_bytes);

  if (uuid_string.length() == 4) {
    // Possibly a 16-bit short UUID, parse it in context of the Base UUID.
    return ParseUuidString(
        "0000" + uuid_string + "-0000-1000-8000-00805F9B34FB", out_bytes);
  }

  // This is a 36 character string, including 4 "-" characters and two
  // characters for each of the 16-octets that form the 128-bit UUID.
  if (uuid_string.length() != 36)
    return false;

  std::array<uint8_t, kUInt128Size> bytes;
  int result = std::sscanf(uuid_string.c_str(),
                           kScanUuidFormatString,
                           bytes.data() + 15,
                           bytes.data() + 14,
                           bytes.data() + 13,
                           bytes.data() + 12,
                           bytes.data() + 11,
                           bytes.data() + 10,
                           bytes.data() + 9,
                           bytes.data() + 8,
                           bytes.data() + 7,
                           bytes.data() + 6,
                           bytes.data() + 5,
                           bytes.data() + 4,
                           bytes.data() + 3,
                           bytes.data() + 2,
                           bytes.data() + 1,
                           bytes.data());

  if ((result > 0) && (static_cast<size_t>(result) == bytes.size())) {
    *out_bytes = UInt128::FromLittleEndian(bytes);
    return true;
  }
  return false;
}

}  // namespace

bool IsStringValidUuid(const std::string& uuid_string) {
  UInt128 bytes;
  return ParseUuidString(uuid_string, &bytes);
}

bool StringToUuid(const std::string& uuid_string, UUID* out_uuid) {
  PW_DCHECK(out_uuid);

  UInt128 bytes;
  if (!ParseUuidString(uuid_string, &bytes)) {
    return false;
  }

  *out_uuid = UUID(bytes);
  return true;
}

}  // namespace bt

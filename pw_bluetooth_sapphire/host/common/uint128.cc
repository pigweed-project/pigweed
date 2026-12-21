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

#include "pw_bluetooth_sapphire/internal/host/common/uint128.h"

#include <pw_assert/check.h>

#include <algorithm>

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_string/format.h"

namespace bt {

UInt128 ReadBigEndianUInt128(const ByteBuffer& buf) {
  PW_CHECK(buf.size() >= kUInt128Size);
  UInt128 value;
  std::reverse_copy(buf.data(), buf.data() + kUInt128Size, value.begin());
  return value;
}

size_t WriteBigEndianUInt128(MutableByteBuffer* buf, const UInt128& value) {
  PW_CHECK(buf);
  PW_CHECK(buf->size() >= kUInt128Size);
  std::reverse_copy(value.begin(), value.end(), buf->mutable_data());
  return kUInt128Size;
}

Int128 ReadBigEndianInt128(const ByteBuffer& buf) {
  return Int128{ReadBigEndianUInt128(buf)};
}

size_t WriteBigEndianInt128(MutableByteBuffer* buf, const Int128& value) {
  return WriteBigEndianUInt128(buf, value.bytes);
}

std::string UInt128ToString(const UInt128& value) {
  char out[sizeof("0x00112233445566778899aabbccddeeff")];
  pw::StatusWithSize result = pw::string::Format(
      {out, sizeof(out)},
      "0x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
      value[15],
      value[14],
      value[13],
      value[12],
      value[11],
      value[10],
      value[9],
      value[8],
      value[7],
      value[6],
      value[5],
      value[4],
      value[3],
      value[2],
      value[1],
      value[0]);
  PW_DCHECK(result.ok());
  return out;
}

std::string Int128::ToString() const { return UInt128ToString(bytes); }

}  // namespace bt

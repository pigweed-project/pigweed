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

#include "pw_bluetooth_sapphire/internal/host/common/int128.h"

#include <pw_assert/check.h>

#include <algorithm>
#include <array>

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_string/format.h"

namespace bt {
namespace {

std::array<uint8_t, kUInt128Size> ReadLittleEndianBytes(const ByteBuffer& buf) {
  PW_CHECK(buf.size() >= kUInt128Size);
  std::array<uint8_t, kUInt128Size> bytes;
  std::copy_n(buf.data(), kUInt128Size, bytes.begin());
  return bytes;
}

std::array<uint8_t, kUInt128Size> ReadBigEndianBytes(const ByteBuffer& buf) {
  PW_CHECK(buf.size() >= kUInt128Size);
  std::array<uint8_t, kUInt128Size> bytes;
  std::reverse_copy(buf.data(), buf.data() + kUInt128Size, bytes.begin());
  return bytes;
}

size_t WriteLittleEndianBytes(MutableByteBuffer* buf,
                              const std::array<uint8_t, kUInt128Size>& bytes) {
  PW_CHECK(buf);
  PW_CHECK(buf->size() >= kUInt128Size);
  std::copy(bytes.begin(), bytes.end(), buf->mutable_data());
  return kUInt128Size;
}

size_t WriteBigEndianBytes(MutableByteBuffer* buf,
                           const std::array<uint8_t, kUInt128Size>& bytes) {
  PW_CHECK(buf);
  PW_CHECK(buf->size() >= kUInt128Size);
  std::reverse_copy(bytes.begin(), bytes.end(), buf->mutable_data());
  return kUInt128Size;
}

std::string BytesToHexString(const std::array<uint8_t, kUInt128Size>& bytes) {
  char out[sizeof("0x00112233445566778899aabbccddeeff")];
  pw::StatusWithSize result = pw::string::Format(
      {out, sizeof(out)},
      "0x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x%02x",
      bytes[15],
      bytes[14],
      bytes[13],
      bytes[12],
      bytes[11],
      bytes[10],
      bytes[9],
      bytes[8],
      bytes[7],
      bytes[6],
      bytes[5],
      bytes[4],
      bytes[3],
      bytes[2],
      bytes[1],
      bytes[0]);
  PW_DCHECK(result.ok());
  return out;
}

}  // namespace

UInt128 UInt128::ReadLittleEndian(const ByteBuffer& buf) {
  return UInt128::FromLittleEndian(ReadLittleEndianBytes(buf));
}

UInt128 UInt128::ReadBigEndian(const ByteBuffer& buf) {
  return UInt128::FromLittleEndian(ReadBigEndianBytes(buf));
}

UInt128 UInt128::ReadNativeEndian(const ByteBuffer& buf) {
  if constexpr (pw::endian::native == pw::endian::little) {
    return ReadLittleEndian(buf);
  } else {
    return ReadBigEndian(buf);
  }
}

size_t UInt128::WriteLittleEndian(MutableByteBuffer* buf) const {
  return WriteLittleEndianBytes(buf, bytes_);
}

size_t UInt128::WriteBigEndian(MutableByteBuffer* buf) const {
  return WriteBigEndianBytes(buf, bytes_);
}

size_t UInt128::WriteNativeEndian(MutableByteBuffer* buf) const {
  if constexpr (pw::endian::native == pw::endian::little) {
    return WriteLittleEndian(buf);
  } else {
    return WriteBigEndian(buf);
  }
}

std::string UInt128::ToString() const { return BytesToHexString(bytes_); }

Int128 Int128::ReadLittleEndian(const ByteBuffer& buf) {
  return Int128::FromLittleEndian(ReadLittleEndianBytes(buf));
}

Int128 Int128::ReadBigEndian(const ByteBuffer& buf) {
  return Int128::FromLittleEndian(ReadBigEndianBytes(buf));
}

Int128 Int128::ReadNativeEndian(const ByteBuffer& buf) {
  if constexpr (pw::endian::native == pw::endian::little) {
    return ReadLittleEndian(buf);
  } else {
    return ReadBigEndian(buf);
  }
}

size_t Int128::WriteLittleEndian(MutableByteBuffer* buf) const {
  return WriteLittleEndianBytes(buf, bytes_);
}

size_t Int128::WriteBigEndian(MutableByteBuffer* buf) const {
  return WriteBigEndianBytes(buf, bytes_);
}

size_t Int128::WriteNativeEndian(MutableByteBuffer* buf) const {
  if constexpr (pw::endian::native == pw::endian::little) {
    return WriteLittleEndian(buf);
  } else {
    return WriteBigEndian(buf);
  }
}

std::string Int128::ToString() const { return BytesToHexString(bytes_); }

}  // namespace bt

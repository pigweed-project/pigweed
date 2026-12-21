// Copyright 2023 The Pigweed Authors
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
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace bt {

class ByteBuffer;
class MutableByteBuffer;

// Represents a 128-bit (16-octet) unsigned integer in little-endian byte order
// (index 0 is the least significant byte and index 15 is the most significant
// byte). This is commonly used for encryption keys and UUID values.
inline constexpr size_t kUInt128Size = 16;
using UInt128 = std::array<uint8_t, kUInt128Size>;

static_assert(sizeof(UInt128) == kUInt128Size,
              "UInt128 must take up exactly 16 bytes");

// Represents a 128-bit (16-octet) signed two's-complement integer in
// little-endian byte order (index 0 is the least significant byte and index 15
// is the most significant byte, holding the sign bit).
//
// Distinct from UInt128 so APIs (such as sdp::DataElement) can differentiate
// signed and unsigned 128-bit integers at the type level.
struct Int128 {
  std::array<uint8_t, kUInt128Size> bytes = {};

  bool operator==(const Int128& other) const { return bytes == other.bytes; }
  bool operator!=(const Int128& other) const { return bytes != other.bytes; }

  // Returns a big-endian hexadecimal string representation (e.g.
  // "0x80000000000000000000000000000001").
  std::string ToString() const;
};

static_assert(sizeof(Int128) == kUInt128Size,
              "Int128 must take up exactly 16 bytes");

// Reads a 128-bit unsigned integer from the first |kUInt128Size| big-endian
// bytes of |buf| and returns it in little-endian storage order.
// |buf.size()| must be at least |kUInt128Size|.
UInt128 ReadBigEndianUInt128(const ByteBuffer& buf);

// Writes a little-endian |UInt128| to |buf| in big-endian byte order.
// |buf| must be non-null with |buf->size() >= kUInt128Size|. Returns
// |kUInt128Size|.
size_t WriteBigEndianUInt128(MutableByteBuffer* buf, const UInt128& value);

// Reads a 128-bit signed two's-complement integer from the first |kUInt128Size|
// big-endian bytes of |buf| and returns it in little-endian storage order.
// |buf.size()| must be at least |kUInt128Size|.
Int128 ReadBigEndianInt128(const ByteBuffer& buf);

// Writes a little-endian |Int128| to |buf| in big-endian byte order.
// |buf| must be non-null with |buf->size() >= kUInt128Size|. Returns
// |kUInt128Size|.
size_t WriteBigEndianInt128(MutableByteBuffer* buf, const Int128& value);

// Returns a big-endian hexadecimal string representation of |value| (e.g.
// "0x0102030405060708090a0b0c0d0e0f10").
std::string UInt128ToString(const UInt128& value);

}  // namespace bt

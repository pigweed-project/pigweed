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
#include <type_traits>

#include "pw_bytes/bit.h"

namespace bt {

class ByteBuffer;
class MutableByteBuffer;

inline constexpr size_t kUInt128Size = 16;
inline constexpr size_t kInt128Size = 16;

namespace internal {

constexpr std::array<uint8_t, kUInt128Size> ReverseBytes128(
    const std::array<uint8_t, kUInt128Size>& bytes) {
  std::array<uint8_t, kUInt128Size> reversed = {};
  for (size_t i = 0; i < kUInt128Size; ++i) {
    reversed[i] = bytes[kUInt128Size - 1 - i];
  }
  return reversed;
}

}  // namespace internal

// Represents a 128-bit (16-octet) unsigned integer. This is commonly used for
// encryption keys and UUID values.
//
// Bytes are stored internally in little-endian order (index 0 is the least
// significant byte and index 15 is the most significant byte). Construction
// from and conversion to raw bytes require specifying explicit endianness
// (little, big, or native).
class UInt128 {
 public:
  static constexpr size_t kSize = kUInt128Size;

  // Initializes the value to zero.
  constexpr UInt128() = default;

  // Constructs a UInt128 from 16 bytes in little-endian order (index 0 is LSB).
  static constexpr UInt128 FromLittleEndian(
      const std::array<uint8_t, kUInt128Size>& bytes) {
    return UInt128(bytes);
  }

  // Constructs a UInt128 from 16 bytes in big-endian order (index 0 is MSB).
  static constexpr UInt128 FromBigEndian(
      const std::array<uint8_t, kUInt128Size>& bytes) {
    return UInt128(internal::ReverseBytes128(bytes));
  }

  // Constructs a UInt128 from 16 bytes in host native byte order.
  static constexpr UInt128 FromNativeEndian(
      const std::array<uint8_t, kUInt128Size>& bytes) {
    static_assert(pw::endian::native == pw::endian::little ||
                  pw::endian::native == pw::endian::big);
    if constexpr (pw::endian::native == pw::endian::little) {
      return FromLittleEndian(bytes);
    } else {
      return FromBigEndian(bytes);
    }
  }

  // Returns the 16-byte little-endian representation (index 0 is LSB). The
  // returned reference remains valid for the lifetime of this UInt128.
  constexpr const std::array<uint8_t, kUInt128Size>& ToLittleEndian() const {
    return bytes_;
  }

  // Returns the 16-byte big-endian representation (index 0 is MSB).
  constexpr std::array<uint8_t, kUInt128Size> ToBigEndian() const {
    return internal::ReverseBytes128(bytes_);
  }

  // Returns the 16-byte representation in host native byte order.
  constexpr std::array<uint8_t, kUInt128Size> ToNativeEndian() const {
    static_assert(pw::endian::native == pw::endian::little ||
                  pw::endian::native == pw::endian::big);
    if constexpr (pw::endian::native == pw::endian::little) {
      return bytes_;
    } else {
      return ToBigEndian();
    }
  }

  constexpr bool operator==(const UInt128& other) const {
    for (size_t i = 0; i < bytes_.size(); ++i) {
      if (bytes_[i] != other.bytes_[i]) {
        return false;
      }
    }
    return true;
  }
  constexpr bool operator!=(const UInt128& other) const {
    return !(*this == other);
  }
  constexpr bool operator<(const UInt128& other) const {
    for (size_t i = bytes_.size(); i > 0; --i) {
      if (bytes_[i - 1] != other.bytes_[i - 1]) {
        return bytes_[i - 1] < other.bytes_[i - 1];
      }
    }
    return false;
  }

  // Reads a 128-bit unsigned integer from the first |kUInt128Size| bytes of
  // |buf| in the specified byte order. |buf.size()| must be at least
  // |kUInt128Size|.
  static UInt128 ReadLittleEndian(const ByteBuffer& buf);
  static UInt128 ReadBigEndian(const ByteBuffer& buf);
  static UInt128 ReadNativeEndian(const ByteBuffer& buf);

  // Writes this |UInt128| to |buf| in the specified byte order. |buf| must be
  // non-null with |buf->size() >= kUInt128Size|. Returns |kUInt128Size|.
  size_t WriteLittleEndian(MutableByteBuffer* buf) const;
  size_t WriteBigEndian(MutableByteBuffer* buf) const;
  size_t WriteNativeEndian(MutableByteBuffer* buf) const;

  // Returns a big-endian hexadecimal string representation (e.g.
  // "0x0102030405060708090a0b0c0d0e0f10").
  std::string ToString() const;

 private:
  constexpr explicit UInt128(const std::array<uint8_t, kUInt128Size>& bytes)
      : bytes_(bytes) {}

  std::array<uint8_t, kUInt128Size> bytes_ = {};
};

static_assert(sizeof(UInt128) == kUInt128Size,
              "UInt128 must take up exactly 16 bytes");
static_assert(std::is_trivially_copyable_v<UInt128>,
              "UInt128 must be trivially copyable");
static_assert(std::is_standard_layout_v<UInt128>,
              "UInt128 must have standard layout");
static_assert(std::is_default_constructible_v<UInt128>,
              "UInt128 must be default constructible");

// Represents a 128-bit (16-octet) signed two's-complement integer.
//
// Distinct from UInt128 so APIs (such as sdp::DataElement) can differentiate
// signed and unsigned 128-bit integers at the type level. Bytes are stored
// internally in little-endian order (index 0 is LSB and index 15 holds the sign
// bit). Construction from and conversion to raw bytes require specifying
// explicit endianness (little, big, or native).
class Int128 {
 public:
  static constexpr size_t kSize = kInt128Size;

  // Initializes the value to zero.
  constexpr Int128() = default;

  // Constructs an Int128 from 16 two's-complement bytes in little-endian order
  // (index 0 is LSB, index 15 holds the sign bit).
  static constexpr Int128 FromLittleEndian(
      const std::array<uint8_t, kInt128Size>& bytes) {
    return Int128(bytes);
  }

  // Constructs an Int128 from 16 two's-complement bytes in big-endian order
  // (index 0 holds the sign bit, index 15 is LSB).
  static constexpr Int128 FromBigEndian(
      const std::array<uint8_t, kInt128Size>& bytes) {
    return Int128(internal::ReverseBytes128(bytes));
  }

  // Constructs an Int128 from 16 two's-complement bytes in host native byte
  // order.
  static constexpr Int128 FromNativeEndian(
      const std::array<uint8_t, kInt128Size>& bytes) {
    static_assert(pw::endian::native == pw::endian::little ||
                  pw::endian::native == pw::endian::big);
    if constexpr (pw::endian::native == pw::endian::little) {
      return FromLittleEndian(bytes);
    } else {
      return FromBigEndian(bytes);
    }
  }

  // Returns the 16-byte little-endian two's-complement representation (index 0
  // is LSB). The returned reference remains valid for the lifetime of this
  // Int128.
  constexpr const std::array<uint8_t, kInt128Size>& ToLittleEndian() const {
    return bytes_;
  }

  // Returns the 16-byte big-endian two's-complement representation (index 0
  // holds the sign bit).
  constexpr std::array<uint8_t, kInt128Size> ToBigEndian() const {
    return internal::ReverseBytes128(bytes_);
  }

  // Returns the 16-byte two's-complement representation in host native byte
  // order.
  constexpr std::array<uint8_t, kInt128Size> ToNativeEndian() const {
    static_assert(pw::endian::native == pw::endian::little ||
                  pw::endian::native == pw::endian::big);
    if constexpr (pw::endian::native == pw::endian::little) {
      return bytes_;
    } else {
      return ToBigEndian();
    }
  }

  constexpr bool operator==(const Int128& other) const {
    for (size_t i = 0; i < bytes_.size(); ++i) {
      if (bytes_[i] != other.bytes_[i]) {
        return false;
      }
    }
    return true;
  }
  constexpr bool operator!=(const Int128& other) const {
    return !(*this == other);
  }
  constexpr bool operator<(const Int128& other) const {
    const bool lhs_neg = (bytes_[kInt128Size - 1] & 0x80) != 0;
    const bool rhs_neg = (other.bytes_[kInt128Size - 1] & 0x80) != 0;
    if (lhs_neg != rhs_neg) {
      return lhs_neg;
    }
    for (size_t i = bytes_.size(); i > 0; --i) {
      if (bytes_[i - 1] != other.bytes_[i - 1]) {
        return bytes_[i - 1] < other.bytes_[i - 1];
      }
    }
    return false;
  }

  // Reads a 128-bit signed two's-complement integer from the first
  // |kInt128Size| bytes of |buf| in the specified byte order. |buf.size()| must
  // be at least |kInt128Size|.
  static Int128 ReadLittleEndian(const ByteBuffer& buf);
  static Int128 ReadBigEndian(const ByteBuffer& buf);
  static Int128 ReadNativeEndian(const ByteBuffer& buf);

  // Writes this |Int128| to |buf| in the specified byte order. |buf| must be
  // non-null with |buf->size() >= kInt128Size|. Returns |kInt128Size|.
  size_t WriteLittleEndian(MutableByteBuffer* buf) const;
  size_t WriteBigEndian(MutableByteBuffer* buf) const;
  size_t WriteNativeEndian(MutableByteBuffer* buf) const;

  // Returns a big-endian hexadecimal string representation (e.g.
  // "0x80000000000000000000000000000001").
  std::string ToString() const;

 private:
  constexpr explicit Int128(const std::array<uint8_t, kInt128Size>& bytes)
      : bytes_(bytes) {}

  std::array<uint8_t, kInt128Size> bytes_ = {};
};

static_assert(sizeof(Int128) == kInt128Size,
              "Int128 must take up exactly 16 bytes");
static_assert(std::is_trivially_copyable_v<Int128>,
              "Int128 must be trivially copyable");
static_assert(std::is_standard_layout_v<Int128>,
              "Int128 must have standard layout");
static_assert(std::is_default_constructible_v<Int128>,
              "Int128 must be default constructible");

}  // namespace bt

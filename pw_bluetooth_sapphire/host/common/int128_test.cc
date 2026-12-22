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

#include <array>
#include <type_traits>

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/to_string.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_bytes/bit.h"
#include "pw_unit_test/framework.h"

namespace bt {
namespace {

static_assert(
    !std::is_constructible_v<UInt128, std::array<uint8_t, kUInt128Size>>,
    "UInt128 must require explicit endianness for construction");
static_assert(
    !std::is_constructible_v<Int128, std::array<uint8_t, kInt128Size>>,
    "Int128 must require explicit endianness for construction");

constexpr std::array<uint8_t, kUInt128Size> kLittleEndianSample = {0x10,
                                                                   0x0F,
                                                                   0x0E,
                                                                   0x0D,
                                                                   0x0C,
                                                                   0x0B,
                                                                   0x0A,
                                                                   0x09,
                                                                   0x08,
                                                                   0x07,
                                                                   0x06,
                                                                   0x05,
                                                                   0x04,
                                                                   0x03,
                                                                   0x02,
                                                                   0x01};
constexpr std::array<uint8_t, kUInt128Size> kBigEndianSample = {0x01,
                                                                0x02,
                                                                0x03,
                                                                0x04,
                                                                0x05,
                                                                0x06,
                                                                0x07,
                                                                0x08,
                                                                0x09,
                                                                0x0A,
                                                                0x0B,
                                                                0x0C,
                                                                0x0D,
                                                                0x0E,
                                                                0x0F,
                                                                0x10};

TEST(Int128Test, UInt128EndianRoundTrip) {
  constexpr UInt128 kFromLe = UInt128::FromLittleEndian(kLittleEndianSample);
  constexpr UInt128 kFromBe = UInt128::FromBigEndian(kBigEndianSample);
  static_assert(kFromLe == kFromBe);

  EXPECT_EQ(kLittleEndianSample, kFromLe.ToLittleEndian());
  EXPECT_EQ(kBigEndianSample, kFromLe.ToBigEndian());
  EXPECT_EQ(kLittleEndianSample, kFromBe.ToLittleEndian());
  EXPECT_EQ(kBigEndianSample, kFromBe.ToBigEndian());

  constexpr std::array<uint8_t, kUInt128Size> kNativeBytes =
      (pw::endian::native == pw::endian::little) ? kLittleEndianSample
                                                 : kBigEndianSample;
  constexpr UInt128 kFromNe = UInt128::FromNativeEndian(kNativeBytes);
  static_assert(kFromNe == kFromLe);
  EXPECT_EQ(kNativeBytes, kFromLe.ToNativeEndian());
}

TEST(Int128Test, UInt128ReadLittleEndian) {
  const StaticByteBuffer kWire(0x10,
                               0x0F,
                               0x0E,
                               0x0D,
                               0x0C,
                               0x0B,
                               0x0A,
                               0x09,
                               0x08,
                               0x07,
                               0x06,
                               0x05,
                               0x04,
                               0x03,
                               0x02,
                               0x01,
                               0xDE,
                               0xAD);
  EXPECT_EQ(UInt128::FromLittleEndian(kLittleEndianSample),
            UInt128::ReadLittleEndian(kWire));
}

TEST(Int128Test, UInt128WriteLittleEndian) {
  const UInt128 kValue = UInt128::FromLittleEndian(kLittleEndianSample);
  StaticByteBuffer<kUInt128Size> buf;
  EXPECT_EQ(kUInt128Size, kValue.WriteLittleEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kLittleEndianSample, buf));
}

TEST(Int128Test, UInt128ReadBigEndian) {
  const StaticByteBuffer kWire(0x01,
                               0x02,
                               0x03,
                               0x04,
                               0x05,
                               0x06,
                               0x07,
                               0x08,
                               0x09,
                               0x0A,
                               0x0B,
                               0x0C,
                               0x0D,
                               0x0E,
                               0x0F,
                               0x10,
                               0xDE,
                               0xAD);
  EXPECT_EQ(UInt128::FromLittleEndian(kLittleEndianSample),
            UInt128::ReadBigEndian(kWire));
}

TEST(Int128Test, UInt128WriteBigEndian) {
  const UInt128 kValue = UInt128::FromLittleEndian(kLittleEndianSample);
  StaticByteBuffer<kUInt128Size> buf;
  EXPECT_EQ(kUInt128Size, kValue.WriteBigEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kBigEndianSample, buf));
}

TEST(Int128Test, UInt128ReadWriteNativeEndian) {
  const UInt128 kValue = UInt128::FromLittleEndian(kLittleEndianSample);
  StaticByteBuffer<kUInt128Size> buf;
  EXPECT_EQ(kUInt128Size, kValue.WriteNativeEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kValue.ToNativeEndian(), buf));
  EXPECT_EQ(kValue, UInt128::ReadNativeEndian(buf));
}

TEST(Int128Test, UInt128Comparison) {
  const UInt128 kDefault;
  const UInt128 kZero = UInt128::FromLittleEndian({});
  const UInt128 kOne = UInt128::FromLittleEndian({1});
  const UInt128 kHighBit = UInt128::FromBigEndian({0x80});

  EXPECT_EQ(kDefault, kZero);
  EXPECT_FALSE(kDefault != kZero);
  EXPECT_NE(kZero, kOne);
  EXPECT_FALSE(kZero == kOne);

  EXPECT_LT(kZero, kOne);
  EXPECT_LT(kOne, kHighBit);
  EXPECT_FALSE(kOne < kOne);
  EXPECT_FALSE(kHighBit < kOne);
}

TEST(Int128Test, UInt128ToString) {
  EXPECT_EQ("0x00000000000000000000000000000000", UInt128().ToString());
  EXPECT_EQ("0x00000000000000000000000000000001",
            UInt128::FromLittleEndian({1}).ToString());
  const UInt128 kValue = UInt128::FromLittleEndian(kLittleEndianSample);
  EXPECT_EQ("0x0102030405060708090a0b0c0d0e0f10", kValue.ToString());
  EXPECT_STREQ("0x0102030405060708090a0b0c0d0e0f10", bt_str(kValue));
}

TEST(Int128Test, Int128EndianRoundTrip) {
  constexpr Int128 kFromLe = Int128::FromLittleEndian(kLittleEndianSample);
  constexpr Int128 kFromBe = Int128::FromBigEndian(kBigEndianSample);
  static_assert(kFromLe == kFromBe);

  EXPECT_EQ(kLittleEndianSample, kFromLe.ToLittleEndian());
  EXPECT_EQ(kBigEndianSample, kFromLe.ToBigEndian());
  EXPECT_EQ(kLittleEndianSample, kFromBe.ToLittleEndian());
  EXPECT_EQ(kBigEndianSample, kFromBe.ToBigEndian());

  constexpr std::array<uint8_t, kInt128Size> kNativeBytes =
      (pw::endian::native == pw::endian::little) ? kLittleEndianSample
                                                 : kBigEndianSample;
  constexpr Int128 kFromNe = Int128::FromNativeEndian(kNativeBytes);
  static_assert(kFromNe == kFromLe);
  EXPECT_EQ(kNativeBytes, kFromLe.ToNativeEndian());
}

TEST(Int128Test, Int128ReadLittleEndian) {
  const StaticByteBuffer kWire(0x00,
                               0x11,
                               0x22,
                               0x33,
                               0x44,
                               0x55,
                               0x66,
                               0x77,
                               0x88,
                               0x99,
                               0xAA,
                               0xBB,
                               0xCC,
                               0xDD,
                               0xEE,
                               0xFF,
                               0xBE,
                               0xEF);
  const Int128 kExpected = Int128::FromLittleEndian({0x00,
                                                     0x11,
                                                     0x22,
                                                     0x33,
                                                     0x44,
                                                     0x55,
                                                     0x66,
                                                     0x77,
                                                     0x88,
                                                     0x99,
                                                     0xAA,
                                                     0xBB,
                                                     0xCC,
                                                     0xDD,
                                                     0xEE,
                                                     0xFF});
  EXPECT_EQ(kExpected, Int128::ReadLittleEndian(kWire));
}

TEST(Int128Test, Int128WriteLittleEndian) {
  const Int128 kValue = Int128::FromLittleEndian(kLittleEndianSample);
  StaticByteBuffer<kInt128Size> buf;
  EXPECT_EQ(kInt128Size, kValue.WriteLittleEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kLittleEndianSample, buf));
}

TEST(Int128Test, Int128ReadBigEndian) {
  const StaticByteBuffer kWire(0xFF,
                               0xEE,
                               0xDD,
                               0xCC,
                               0xBB,
                               0xAA,
                               0x99,
                               0x88,
                               0x77,
                               0x66,
                               0x55,
                               0x44,
                               0x33,
                               0x22,
                               0x11,
                               0x00,
                               0xBE,
                               0xEF);
  const Int128 kExpected = Int128::FromLittleEndian({0x00,
                                                     0x11,
                                                     0x22,
                                                     0x33,
                                                     0x44,
                                                     0x55,
                                                     0x66,
                                                     0x77,
                                                     0x88,
                                                     0x99,
                                                     0xAA,
                                                     0xBB,
                                                     0xCC,
                                                     0xDD,
                                                     0xEE,
                                                     0xFF});
  EXPECT_EQ(kExpected, Int128::ReadBigEndian(kWire));
}

TEST(Int128Test, Int128WriteBigEndian) {
  const Int128 kValue = Int128::FromLittleEndian({0x01,
                                                  0x23,
                                                  0x45,
                                                  0x67,
                                                  0x89,
                                                  0xAB,
                                                  0xCD,
                                                  0xEF,
                                                  0xFE,
                                                  0xDC,
                                                  0xBA,
                                                  0x98,
                                                  0x76,
                                                  0x54,
                                                  0x32,
                                                  0x80});
  const StaticByteBuffer kExpected(0x80,
                                   0x32,
                                   0x54,
                                   0x76,
                                   0x98,
                                   0xBA,
                                   0xDC,
                                   0xFE,
                                   0xEF,
                                   0xCD,
                                   0xAB,
                                   0x89,
                                   0x67,
                                   0x45,
                                   0x23,
                                   0x01);
  StaticByteBuffer<kInt128Size> buf;
  EXPECT_EQ(kInt128Size, kValue.WriteBigEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kExpected, buf));
}

TEST(Int128Test, Int128ReadWriteNativeEndian) {
  const Int128 kValue = Int128::FromLittleEndian(kLittleEndianSample);
  StaticByteBuffer<kInt128Size> buf;
  EXPECT_EQ(kInt128Size, kValue.WriteNativeEndian(&buf));
  EXPECT_TRUE(ContainersEqual(kValue.ToNativeEndian(), buf));
  EXPECT_EQ(kValue, Int128::ReadNativeEndian(buf));
}

TEST(Int128Test, Int128Comparison) {
  const Int128 kDefault;
  const Int128 kZero = Int128::FromLittleEndian({});
  const Int128 kOne = Int128::FromLittleEndian({1});
  const Int128 kNegOne = Int128::FromBigEndian({0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF,
                                                0xFF});
  const Int128 kMin = Int128::FromBigEndian({0x80});
  const Int128 kMax = Int128::FromBigEndian({0x7F,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF,
                                             0xFF});

  EXPECT_EQ(kDefault, kZero);
  EXPECT_FALSE(kDefault != kZero);
  EXPECT_NE(kZero, kOne);
  EXPECT_FALSE(kZero == kOne);

  EXPECT_LT(kMin, kNegOne);
  EXPECT_LT(kNegOne, kZero);
  EXPECT_LT(kZero, kOne);
  EXPECT_LT(kOne, kMax);
  EXPECT_FALSE(kZero < kNegOne);
  EXPECT_FALSE(kNegOne < kMin);
  EXPECT_FALSE(kNegOne < kNegOne);
}

TEST(Int128Test, Int128ToString) {
  EXPECT_EQ("0x00000000000000000000000000000000", Int128().ToString());
  const Int128 kNeg = Int128::FromLittleEndian({0x01,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x00,
                                                0x80});
  EXPECT_EQ("0x80000000000000000000000000000001", kNeg.ToString());
  EXPECT_STREQ("0x80000000000000000000000000000001", bt_str(kNeg));
}

}  // namespace
}  // namespace bt

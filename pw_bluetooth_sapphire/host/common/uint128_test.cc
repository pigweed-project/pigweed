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

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/to_string.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_unit_test/framework.h"

namespace bt {
namespace {

TEST(UInt128Test, ReadBigEndianUInt128) {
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
  const UInt128 kExpected{0x10,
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
  EXPECT_EQ(kExpected, ReadBigEndianUInt128(kWire));
}

TEST(UInt128Test, WriteBigEndianUInt128) {
  const UInt128 kValue{0x10,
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
  const StaticByteBuffer kExpected(0x01,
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
                                   0x10);
  StaticByteBuffer<kUInt128Size> buf;
  EXPECT_EQ(kUInt128Size, WriteBigEndianUInt128(&buf, kValue));
  EXPECT_TRUE(ContainersEqual(kExpected, buf));
}

TEST(UInt128Test, UInt128ToString) {
  EXPECT_EQ("0x00000000000000000000000000000000", UInt128ToString(UInt128{}));
  EXPECT_EQ("0x00000000000000000000000000000001", UInt128ToString(UInt128{1}));
  const UInt128 kValue{0x10,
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
  EXPECT_EQ("0x0102030405060708090a0b0c0d0e0f10", UInt128ToString(kValue));
}

TEST(UInt128Test, ReadBigEndianInt128) {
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
  const Int128 kExpected{{0x00,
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
                          0xFF}};
  EXPECT_EQ(kExpected, ReadBigEndianInt128(kWire));
}

TEST(UInt128Test, WriteBigEndianInt128) {
  const Int128 kValue{{0x01,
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
                       0x80}};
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
  StaticByteBuffer<kUInt128Size> buf;
  EXPECT_EQ(kUInt128Size, WriteBigEndianInt128(&buf, kValue));
  EXPECT_TRUE(ContainersEqual(kExpected, buf));
}

TEST(UInt128Test, Int128Equality) {
  const Int128 kDefault;
  const Int128 kZero{{}};
  const Int128 kOne{{1}};
  EXPECT_EQ(kDefault, kZero);
  EXPECT_FALSE(kDefault != kZero);
  EXPECT_NE(kZero, kOne);
  EXPECT_FALSE(kZero == kOne);
}

TEST(UInt128Test, Int128ToString) {
  EXPECT_EQ("0x00000000000000000000000000000000", Int128{}.ToString());
  const Int128 kNeg{{0x01,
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
                     0x80}};
  EXPECT_EQ("0x80000000000000000000000000000001", kNeg.ToString());
  EXPECT_STREQ("0x80000000000000000000000000000001", bt_str(kNeg));
}

}  // namespace
}  // namespace bt

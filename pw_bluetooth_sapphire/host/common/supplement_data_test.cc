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

#include "pw_bluetooth_sapphire/internal/host/common/supplement_data.h"

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_unit_test/framework.h"

namespace bt {
namespace {

TEST(SupplementDataTest, ReaderEmptyData) {
  BufferView empty;
  SupplementDataReader reader(empty);
  EXPECT_FALSE(reader.is_valid());
  EXPECT_FALSE(reader.HasMoreData());
}

TEST(SupplementDataTest, ReaderMalformedData) {
  // TLV length exceeds the size of the payload
  StaticByteBuffer bytes0(0x01);
  SupplementDataReader reader(bytes0);
  EXPECT_FALSE(reader.is_valid());
  EXPECT_FALSE(reader.HasMoreData());

  StaticByteBuffer bytes(0x05, 0x00, 0x00, 0x00, 0x00);
  reader = SupplementDataReader(bytes);
  EXPECT_FALSE(reader.is_valid());
  EXPECT_FALSE(reader.HasMoreData());

  // TLV length is 0. This is not considered malformed. Data should be valid but
  // should not return more data.
  bytes = StaticByteBuffer(0x00, 0x00, 0x00, 0x00, 0x00);
  reader = SupplementDataReader(bytes);
  EXPECT_TRUE(reader.is_valid());
  EXPECT_FALSE(reader.HasMoreData());

  // First field is valid, second field is not.
  DataType type;
  BufferView data;
  bytes = StaticByteBuffer(0x02, 0x00, 0x00, 0x02, 0x00);
  reader = SupplementDataReader(bytes);
  EXPECT_FALSE(reader.is_valid());
  EXPECT_FALSE(reader.HasMoreData());
  EXPECT_FALSE(reader.GetNextField(&type, &data));

  // First field is valid, second field has length 0.
  bytes = StaticByteBuffer(0x02, 0x00, 0x00, 0x00, 0x00);
  reader = SupplementDataReader(bytes);
  EXPECT_TRUE(reader.is_valid());
  EXPECT_TRUE(reader.HasMoreData());
  EXPECT_TRUE(reader.GetNextField(&type, &data));
  EXPECT_FALSE(reader.HasMoreData());
  EXPECT_FALSE(reader.GetNextField(&type, &data));
}

TEST(SupplementDataTest, ReaderParseFields) {
  StaticByteBuffer bytes(0x02, 0x01, 0x00, 0x05, 0x09, 'T', 'e', 's', 't');
  SupplementDataReader reader(bytes);
  EXPECT_TRUE(reader.is_valid());
  EXPECT_TRUE(reader.HasMoreData());

  DataType type;
  BufferView data;
  EXPECT_TRUE(reader.GetNextField(&type, &data));
  EXPECT_EQ(DataType::kFlags, type);
  EXPECT_EQ(1u, data.size());
  EXPECT_TRUE(ContainersEqual(StaticByteBuffer(0x00), data));

  EXPECT_TRUE(reader.HasMoreData());
  EXPECT_TRUE(reader.GetNextField(&type, &data));
  EXPECT_EQ(DataType::kCompleteLocalName, type);
  EXPECT_EQ(4u, data.size());
  EXPECT_TRUE(ContainersEqual(std::string("Test"), data));

  EXPECT_FALSE(reader.HasMoreData());
  EXPECT_FALSE(reader.GetNextField(&type, &data));
}

// Helper for computing the size of a string literal at compile time. sizeof()
// would have worked too but that counts the null character.
template <std::size_t N>
constexpr size_t StringSize(char const (&)[N]) {
  return N - 1;
}

TEST(SupplementDataTest, WriteFieldAndVerifyContents) {
  constexpr char kValue0[] = "value zero";
  constexpr char kValue1[] = "value one";
  constexpr char kValue2[] = "value two";
  constexpr char kValue3[] = "value three";

  // Have just enough space for the first three values (+ 6 for 2 extra octets
  // for each TLV field).
  constexpr char kBufferSize =
      StringSize(kValue0) + StringSize(kValue1) + StringSize(kValue2) + 6;
  StaticByteBuffer<kBufferSize> buffer;

  SupplementDataWriter writer(&buffer);
  EXPECT_EQ(0u, writer.bytes_written());

  // We write malformed values here for testing purposes.
  EXPECT_TRUE(writer.WriteField(DataType::kFlags, BufferView(kValue0)));
  EXPECT_EQ(StringSize(kValue0) + 2, writer.bytes_written());

  EXPECT_TRUE(
      writer.WriteField(DataType::kShortenedLocalName, BufferView(kValue1)));
  EXPECT_EQ(StringSize(kValue0) + 2 + StringSize(kValue1) + 2,
            writer.bytes_written());

  // Trying to write kValue3 should fail because there isn't enough room left in
  // the buffer.
  EXPECT_FALSE(
      writer.WriteField(DataType::kCompleteLocalName, BufferView(kValue3)));

  // Writing kValue2 should fill up the buffer.
  EXPECT_TRUE(
      writer.WriteField(DataType::kCompleteLocalName, BufferView(kValue2)));
  EXPECT_FALSE(
      writer.WriteField(DataType::kCompleteLocalName, BufferView(kValue3)));
  EXPECT_EQ(buffer.size(), writer.bytes_written());

  // Verify the contents.
  DataType type;
  BufferView value;
  SupplementDataReader reader(buffer);
  EXPECT_TRUE(reader.is_valid());

  EXPECT_TRUE(reader.GetNextField(&type, &value));
  EXPECT_EQ(DataType::kFlags, type);
  EXPECT_EQ(kValue0, value.AsString());

  EXPECT_TRUE(reader.GetNextField(&type, &value));
  EXPECT_EQ(DataType::kShortenedLocalName, type);
  EXPECT_EQ(kValue1, value.AsString());

  EXPECT_TRUE(reader.GetNextField(&type, &value));
  EXPECT_EQ(DataType::kCompleteLocalName, type);
  EXPECT_EQ(kValue2, value.AsString());

  EXPECT_FALSE(reader.GetNextField(&type, &value));
}

TEST(SupplementDataTest, TrimEmptyBuffer) {
  BufferView empty;
  BufferView trimmed = TrimSupplementData(empty);
  EXPECT_EQ(0u, trimmed.size());
}

TEST(SupplementDataTest, TrimValidSingleTlv) {
  StaticByteBuffer bytes(0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(bytes, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimValidMultipleTlvs) {
  StaticByteBuffer bytes(0x02, 0x01, 0x06, 0x05, 0x09, 'T', 'e', 's', 't');
  EXPECT_TRUE(ContainersEqual(bytes, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimValidZeroLengthAdData) {
  // Length == 1 represents an AD Type with zero octets of AD Data.
  StaticByteBuffer bytes(0x01, 0x03, 0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(bytes, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimValidMaxLengthTlv) {
  // Length == 0xFF spans 256 octets total (1 length + 1 type + 254 data).
  StaticByteBuffer<256> bytes;
  bytes.Fill(0xAA);
  bytes[0] = 0xFF;
  bytes[1] = static_cast<uint8_t>(DataType::kManufacturerSpecificData);
  EXPECT_TRUE(ContainersEqual(bytes, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimTrailingZeroPadding) {
  StaticByteBuffer bytes(0x02, 0x01, 0x06, 0x00, 0x00, 0x00);
  StaticByteBuffer expected(0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(expected, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimStopsAtFirstZeroBeforeNonZeroBytes) {
  // A 0x00 length octet starts the non-significant tail; subsequent bytes must
  // not be spliced in.
  StaticByteBuffer bytes(0x02, 0x01, 0x06, 0x00, 0x02, 0x09, 'A');
  StaticByteBuffer expected(0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(expected, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimAllZeroBuffer) {
  StaticByteBuffer bytes(0x00, 0x00, 0x00, 0x00);
  EXPECT_EQ(0u, TrimSupplementData(bytes).size());
}

TEST(SupplementDataTest, TrimPreservesLeadingTlvsBeforeTruncatedTail) {
  // Second TLV declares length 0x05 (6 bytes) but only 3 bytes remain.
  StaticByteBuffer bytes(0x02, 0x01, 0x06, 0x05, 0x09, 'T');
  StaticByteBuffer expected(0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(expected, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimPreservesLeadingTlvBeforeLoneTrailingLength) {
  // Lone trailing 0x01 needs 2 bytes ([0x01][type]) but only 1 byte remains.
  StaticByteBuffer bytes(0x02, 0x01, 0x06, 0x01);
  StaticByteBuffer expected(0x02, 0x01, 0x06);
  EXPECT_TRUE(ContainersEqual(expected, TrimSupplementData(bytes)));
}

TEST(SupplementDataTest, TrimTruncatedAtOffsetZeroReturnsEmpty) {
  StaticByteBuffer bytes(0x05, 0x09, 'A', 'B');
  EXPECT_EQ(0u, TrimSupplementData(bytes).size());
}

TEST(SupplementDataTest, TrimLoneLengthAtOffsetZeroReturnsEmpty) {
  StaticByteBuffer bytes(0x01);
  EXPECT_EQ(0u, TrimSupplementData(bytes).size());
}

}  // namespace
}  // namespace bt

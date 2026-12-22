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

#include "pw_bluetooth_sapphire/internal/host/sdp/data_element.h"

#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/int128.h"
#include "pw_bluetooth_sapphire/internal/host/sdp/sdp.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_unit_test/framework.h"

namespace bt::sdp {
namespace {

template <std::size_t N>
DynamicByteBuffer make_dynamic_byte_buffer(std::array<uint8_t, N> bytes) {
  DynamicByteBuffer ret(N);
  ret.Write(bytes.data(), N);
  return ret;
}

TEST(DataElementTest, CreateIsNull) {
  DataElement elem;
  EXPECT_EQ(DataElement::Type::kNull, elem.type());
  EXPECT_TRUE(elem.Get<std::nullptr_t>());
  EXPECT_EQ(nullptr, *elem.Get<std::nullptr_t>());

  StaticByteBuffer expected(0x00);
  DynamicByteBuffer buf(1);
  EXPECT_EQ(1u, elem.Write(&buf));
  EXPECT_TRUE(ContainersEqual(expected, buf));
}

TEST(DataElementTest, SetAndGet) {
  DataElement elem;

  elem.Set(uint8_t{5});

  EXPECT_TRUE(elem.Get<uint8_t>());
  EXPECT_EQ(5u, *elem.Get<uint8_t>());
  EXPECT_FALSE(elem.Get<int16_t>());

  elem.Set(std::string("Fuchsia💖"));

  EXPECT_FALSE(elem.Get<uint8_t>());
  EXPECT_TRUE(elem.Get<std::string>());
  EXPECT_EQ(std::string("Fuchsia💖"), *elem.Get<std::string>());
}

TEST(DataElementTest, Read) {
  StaticByteBuffer buf(
      0x25,  // Type (4: String) & Size (5: in an additional byte) = 0b00100 101
      0x0B,  // Bytes
      'F',
      'u',
      'c',
      'h',
      's',
      'i',
      'a',
      0xF0,
      0x9F,
      0x92,
      0x96,  // String
      0xDE,
      0xAD,
      0xBE,
      0xEF  // Extra data (shouldn't be parsed)
  );

  DataElement elem;
  EXPECT_EQ(13u, DataElement::Read(&elem, buf));

  EXPECT_EQ(DataElement::Type::kString, elem.type());
  EXPECT_EQ(std::string("Fuchsia💖"), *elem.Get<std::string>());

  // Invalid - 0xDE: 0x11011 110 = 37 (invalid) + 6 (2 following byte size)
  EXPECT_EQ(0u, DataElement::Read(&elem, buf.view(13)));

  // elem shouldn't have been touched
  EXPECT_EQ(DataElement::Type::kString, elem.type());
  EXPECT_EQ(std::string("Fuchsia💖"), *elem.Get<std::string>());
}

TEST(DataElementTest, ReadInvalidType) {
  StaticByteBuffer buf(
      0xFD,  // Type (Invalid) & Size (5: in an additional byte) = 0b11111 101
      0x0B,  // Bytes
      'F',
      'u',
      'c',
      'h',
      's',
      'i',
      'a',
      0xF0,
      0x9F,
      0x92,
      0x96  // String
  );

  DataElement elem;
  EXPECT_EQ(0u, DataElement::Read(&elem, buf));
}

TEST(DataElementTest, ReadUUID) {
  StaticByteBuffer buf(
      0x19,  // Type (3: UUID) & Size (1: two bytes) = 0b00011 001
      0x01,
      0x00  // L2CAP
  );

  DataElement elem;
  EXPECT_EQ(3u, DataElement::Read(&elem, buf));
  EXPECT_EQ(DataElement::Type::kUuid, elem.type());
  EXPECT_EQ(UUID(uint16_t{0x0100}), *elem.Get<UUID>());

  StaticByteBuffer buf2(
      0x1A,  // Type (3: UUID) & Size (2: four bytes) = 0b00011 010
      0x01,
      0x02,
      0x03,
      0x04);

  EXPECT_EQ(5u, DataElement::Read(&elem, buf2));
  EXPECT_EQ(DataElement::Type::kUuid, elem.type());
  EXPECT_EQ(UUID(uint32_t{0x01020304}), *elem.Get<UUID>());

  StaticByteBuffer buf3(
      0x1B,  // Type (3: UUID) & Size (3: eight bytes) = 0b00011 011
      0x01,
      0x02,
      0x03,
      0x04,
      0x01,
      0x02,
      0x03,
      0x04,
      0x01,
      0x02,
      0x03,
      0x04,
      0x01,
      0x02,
      0x03,
      0x04);

  EXPECT_EQ(0u, DataElement::Read(&elem, buf3));

  StaticByteBuffer buf4(
      0x1C,  // Type (3: UUID) & Size (3: eight bytes) = 0b00011 100
      0x01,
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

  EXPECT_EQ(17u, DataElement::Read(&elem, buf4));
  EXPECT_EQ(DataElement::Type::kUuid, elem.type());
  // UInt128 in UUID is little-endian
  EXPECT_EQ(UUID(UInt128::FromLittleEndian({0x10,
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
                                            0x01})),
            *elem.Get<UUID>());
}

TEST(DataElementTest, Write) {
  // This represents a plausible attribute_lists parameter of a
  // SDP_ServiceSearchAttributeResponse PDU for an SPP service.
  std::vector<DataElement> attribute_list;

  // SerialPort from Assigned Numbers
  std::vector<DataElement> service_class_list;
  service_class_list.emplace_back(DataElement(UUID(uint16_t{0x1101})));
  DataElement service_class_value(std::move(service_class_list));
  attribute_list.emplace_back(DataElement(kServiceClassIdList));
  attribute_list.emplace_back(std::move(service_class_value));

  // Protocol Descriptor List

  std::vector<DataElement> protocol_list_value;

  // ( L2CAP, PSM=RFCOMM )
  std::vector<DataElement> protocol_l2cap;
  protocol_l2cap.emplace_back(DataElement(protocol::kL2CAP));
  protocol_l2cap.emplace_back(DataElement(uint16_t{0x0003}));  // RFCOMM

  protocol_list_value.emplace_back(DataElement(std::move(protocol_l2cap)));

  // ( RFCOMM, CHANNEL=1 )
  std::vector<DataElement> protocol_rfcomm;
  protocol_rfcomm.push_back(DataElement(protocol::kRFCOMM));
  protocol_rfcomm.push_back(DataElement(uint8_t{1}));  // Server Channel = 1

  protocol_list_value.emplace_back(DataElement(std::move(protocol_rfcomm)));

  attribute_list.emplace_back(DataElement(kProtocolDescriptorList));
  attribute_list.emplace_back(DataElement(std::move(protocol_list_value)));

  // Bluetooth Profile Descriptor List
  std::vector<DataElement> profile_sequence_list;
  std::vector<DataElement> spp_sequence;
  spp_sequence.push_back(DataElement(UUID(uint16_t{0x1101})));
  spp_sequence.push_back(DataElement(uint16_t{0x0102}));

  profile_sequence_list.emplace_back(std::move(spp_sequence));

  attribute_list.push_back(DataElement(kBluetoothProfileDescriptorList));
  attribute_list.push_back((DataElement(std::move(profile_sequence_list))));

  // A custom attribute that has a uint64_t in it.
  attribute_list.emplace_back(DataElement(UUID(uint16_t(0xF00D))));
  attribute_list.emplace_back(DataElement(uint64_t(0xB0BAC0DECAFEFACE)));

  DataElement attribute_lists_elem(std::move(attribute_list));

  // clang-format off
  StaticByteBuffer expected(
      0x35, 0x35,  // Sequence uint8 41 bytes
      0x09,        // uint16_t type
      UpperBits(kServiceClassIdList), LowerBits(kServiceClassIdList),
      0x35, 0x03,  // Sequence uint8 3 bytes
      0x19,        // UUID (16 bits)
      0x11, 0x01,  // Serial Port from assigned numbers
      0x09,        // uint16_t type
      UpperBits(kProtocolDescriptorList), LowerBits(kProtocolDescriptorList),
      0x35, 0x0F,  // Sequence uint8 15 bytes
      0x35, 0x06,  // Sequence uint8 6 bytes
      0x19,        // Type: UUID (16 bits)
      0x01, 0x00,  // L2CAP UUID
      0x09,        // Type: uint16_t
      0x00, 0x03,  // RFCOMM PSM
      0x35, 0x05,  // Sequence uint8 5 bytes
      0x19,        // Type: UUID (16 bits)
      0x00, 0x03,  // RFCOMM UUID
      0x08,        // Type: uint8_t
      0x01,        // RFCOMM Channel 1
      0x09,        // uint16_t type
      UpperBits(kBluetoothProfileDescriptorList),
      LowerBits(kBluetoothProfileDescriptorList),
      0x35, 0x08,  // Sequence uint8 8 bytes
      0x35, 0x06,  // Sequence uint8 6 bytes
      0x19,        // Type: UUID (16 bits)
      0x11, 0x01,  // 0x1101 (SPP)
      0x09,        // Type: uint16_t
      0x01, 0x02,  // v1.2
      0x19,        // Type: UUID (16 bits)
      0xF0, 0x0D,  // Custom attribute ID,
      0x0B,        // uint64_t type
      0xB0, 0xBA, 0xC0, 0xDE, 0xCA, 0xFE, 0xFA, 0xCE // Data for uint64_t
  );
  // clang-format on

  DynamicByteBuffer block(55);

  size_t written = attribute_lists_elem.Write(&block);

  EXPECT_EQ(expected.size(), written);
  EXPECT_EQ(written, attribute_lists_elem.WriteSize());
  EXPECT_TRUE(ContainersEqual(expected, block));
}

TEST(DataElementTest, ReadSequence) {
  // clang-format off
  StaticByteBuffer buf(
      0x35, 0x08, // Sequence with 1 byte length (8)
      0x09, 0x00, 0x01,  // uint16_t: 1
      0x0A, 0x00, 0x00, 0x00, 0x02   // uint32_t: 2
  );
  // clang-format on

  DataElement elem;
  EXPECT_EQ(buf.size(), DataElement::Read(&elem, buf));
  EXPECT_EQ(DataElement::Type::kSequence, elem.type());
  auto* it = elem.At(0);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, it->type());
  EXPECT_EQ(1u, *it->Get<uint16_t>());

  it = elem.At(1);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, it->type());
  EXPECT_EQ(2u, *it->Get<uint32_t>());
}

TEST(DataElementTest, ReadNestedSequence) {
  StaticByteBuffer buf(0x35,
                       0x1C,  // Sequence uint8 28 bytes
                              // Sequence 0
                       0x35,
                       0x08,  // Sequence uint8 8 bytes
                       0x09,
                       0x00,
                       0x00,  // Element: uint16_t (0)
                       0x0A,
                       0xFE,
                       0xED,
                       0xBE,
                       0xEF,  // Element: uint32_t (0xFEEDBEEF)
                       // Sequence 1
                       0x35,
                       0x10,  // Sequence uint8 16 bytes
                       0x09,
                       0x00,
                       0x00,  // Element: uint16_t (0)
                       0x0A,
                       0xFE,
                       0xDB,
                       0xAC,
                       0x01,  // Element: uint32_t (0xFEDBAC01)
                       0x09,
                       0x00,
                       0x01,  // Handle: uint16_t (1 = kServiceClassIdList)
                       0x35,
                       0x03,
                       0x19,
                       0x11,
                       0x01  // Element: Sequence (3) { UUID(0x1101) }
  );

  DataElement elem;
  EXPECT_EQ(buf.size(), DataElement::Read(&elem, buf));
  EXPECT_EQ(DataElement::Type::kSequence, elem.type());
  auto* outer_it = elem.At(0);
  EXPECT_EQ(DataElement::Type::kSequence, outer_it->type());

  auto* it = outer_it->At(0);
  EXPECT_EQ(0u, *it->Get<uint16_t>());

  it = outer_it->At(1);
  EXPECT_EQ(0xfeedbeef, *it->Get<uint32_t>());

  outer_it = elem.At(1);
  EXPECT_EQ(DataElement::Type::kSequence, outer_it->type());

  it = outer_it->At(0);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, it->type());
  EXPECT_EQ(0u, *it->Get<uint16_t>());

  it = outer_it->At(1);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, it->type());
  EXPECT_EQ(0xfedbac01, *it->Get<uint32_t>());

  it = outer_it->At(2);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, it->type());
  EXPECT_EQ(1u, *it->Get<uint16_t>());

  it = outer_it->At(3);
  EXPECT_EQ(DataElement::Type::kSequence, it->type());

  auto inner_it = it->At(0);
  EXPECT_EQ(DataElement::Type::kUuid, inner_it->type());
}

TEST(DataElementTest, ReadDeeplyNestedSequenceFails) {
  std::vector<uint8_t> bytes = {0x00};  // Innermost Null
  for (int i = 0; i < 1000; ++i) {
    size_t len = bytes.size();
    if (len <= 0xFF) {
      bytes.insert(bytes.begin(), static_cast<uint8_t>(len));
      bytes.insert(bytes.begin(), 0x35);
    } else {
      bytes.insert(bytes.begin(), static_cast<uint8_t>(len & 0xFF));
      bytes.insert(bytes.begin(), static_cast<uint8_t>((len >> 8) & 0xFF));
      bytes.insert(bytes.begin(), 0x36);
    }
  }

  DynamicByteBuffer buf(bytes.size());
  buf.Write(bytes.data(), bytes.size());

  DataElement elem;
  size_t read_bytes = DataElement::Read(&elem, buf);

  EXPECT_EQ(0u, read_bytes);
}

TEST(DataElementTest, ReadMaxElementsSequenceSucceeds) {
  constexpr size_t kCount = DataElement::kMaxElements;
  constexpr uint8_t kSequenceNextTwo = 0x36;
  constexpr size_t kHeaderSize = 3;

  DynamicByteBuffer buf(kHeaderSize + kCount);
  buf.Fill(0x00);  // Fill with 1-byte kNull elements.
  buf[0] = kSequenceNextTwo;
  buf[1] = static_cast<uint8_t>((kCount >> 8) & 0xFF);
  buf[2] = static_cast<uint8_t>(kCount & 0xFF);

  DataElement elem;
  EXPECT_EQ(buf.size(), DataElement::Read(&elem, buf));
  EXPECT_EQ(DataElement::Type::kSequence, elem.type());
  EXPECT_EQ(kCount, elem.ElementCount());
}

TEST(DataElementTest, ReadTooManyElementsInSequenceFails) {
  constexpr size_t kCount = DataElement::kMaxElements + 1;
  constexpr uint8_t kSequenceNextTwo = 0x36;
  constexpr size_t kHeaderSize = 3;

  DynamicByteBuffer buf(kHeaderSize + kCount);
  buf.Fill(0x00);  // Fill with 1-byte kNull elements.
  buf[0] = kSequenceNextTwo;
  buf[1] = static_cast<uint8_t>((kCount >> 8) & 0xFF);
  buf[2] = static_cast<uint8_t>(kCount & 0xFF);

  DataElement elem;
  EXPECT_EQ(0u, DataElement::Read(&elem, buf));
}

TEST(DataElementTest, ReadTooManyElementsAcrossNestedSequencesFails) {
  constexpr uint8_t kSequenceNextOne = 0x35;
  constexpr uint8_t kSequenceNextTwo = 0x36;
  constexpr size_t kInnerCount = 64;
  constexpr size_t kInnerSeqCount = 64;
  // Each inner sequence has a 2-byte header (0x35, 64) + 64 1-byte kNulls.
  // Total child DataElements across the tree = 64 inner sequences +
  // (64 * 64 = 4096) kNulls = 4160 > DataElement::kMaxElements.
  constexpr size_t kInnerSize = 2 + kInnerCount;
  constexpr size_t kOuterPayloadSize = kInnerSeqCount * kInnerSize;
  constexpr size_t kOuterHeaderSize = 3;

  DynamicByteBuffer buf(kOuterHeaderSize + kOuterPayloadSize);
  buf.Fill(0x00);
  buf[0] = kSequenceNextTwo;
  buf[1] = static_cast<uint8_t>((kOuterPayloadSize >> 8) & 0xFF);
  buf[2] = static_cast<uint8_t>(kOuterPayloadSize & 0xFF);

  for (size_t i = 0; i < kInnerSeqCount; ++i) {
    size_t offset = kOuterHeaderSize + i * kInnerSize;
    buf[offset] = kSequenceNextOne;
    buf[offset + 1] = static_cast<uint8_t>(kInnerCount);
  }

  DataElement elem;
  EXPECT_EQ(0u, DataElement::Read(&elem, buf));
}

TEST(DataElementTest, ToString) {
  EXPECT_EQ("Null", DataElement().ToString());
  EXPECT_EQ("Boolean(true)", DataElement(true).ToString());
  EXPECT_EQ("UnsignedInt:1(27)", DataElement(uint8_t{27}).ToString());
  EXPECT_EQ("SignedInt:4(-54321)", DataElement(int32_t{-54321}).ToString());
  const UInt128 kUInt128Le = UInt128::FromLittleEndian({0x10,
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
                                                        0x01});
  DataElement uint128_elem(uint64_t{99});
  uint128_elem.Set(kUInt128Le);
  EXPECT_EQ("UnsignedInt:16(0x0102030405060708090a0b0c0d0e0f10)",
            uint128_elem.ToString());
  EXPECT_EQ("UnsignedInt:16(0x00000000000000000000000000000001)",
            DataElement(UInt128::FromLittleEndian({1})).ToString());
  DataElement int128_elem(int64_t{-99});
  int128_elem.Set(Int128::FromLittleEndian({0x01,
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
                                            0x80}));
  EXPECT_EQ("SignedInt:16(0x80000000000000000000000000000001)",
            int128_elem.ToString());
  EXPECT_EQ("UUID(00000100-0000-1000-8000-00805f9b34fb)",
            DataElement(protocol::kL2CAP).ToString());
  EXPECT_EQ("String(fuchsia💖)",
            DataElement(std::string("fuchsia💖")).ToString());
  // This test and the following one print invalid unicode strings by replacing
  // nonASCII characters
  //  with '.'.  Somewhat confusingly, individual bytes of invalid unicode
  //  sequences can be valid
  // ASCII bytes.  In particular, the '\x28' in the invalid unicode sequences
  // below is a perfectly valid '(' in ASCII, so it prints as that.
  EXPECT_EQ(
      "String(ABC.(XYZ)",
      DataElement(std::string("ABC\xc3\x28XYZ")).ToString());  // Invalid UTF8.
  EXPECT_EQ("String(ABC.(XYZ....)",
            DataElement(std::string("ABC\xc3\x28XYZ💖"))
                .ToString());  // Invalid UTF8 means the whole
                               // string must be treated as ASCII.
  DataElement elem;
  elem.SetUrl(std::string("http://example.com"));
  EXPECT_EQ("Url(http://example.com)", elem.ToString());
  std::vector<DataElement> strings;
  strings.emplace_back(std::string("hello"));
  strings.emplace_back(std::string("sapphire🔷"));
  EXPECT_EQ("Sequence { String(hello) String(sapphire🔷) }",
            DataElement(std::move(strings)).ToString());
  DataElement alts;
  strings.clear();
  strings.emplace_back(std::string("hello"));
  strings.emplace_back(std::string("sapphire🔷"));
  alts.SetAlternative(std::move(strings));
  EXPECT_EQ("Alternatives { String(hello) String(sapphire🔷) }",
            alts.ToString());
}

TEST(DataElementTest, SetAndGetUrl) {
  DataElement elem;
  elem.SetUrl(std::string("https://foobar.dev"));

  EXPECT_FALSE(elem.Get<std::string>());
  EXPECT_EQ(DataElement::Type::kUrl, elem.type());
  EXPECT_EQ(std::string("https://foobar.dev"), *elem.GetUrl());
}

TEST(DataElementTest, SetEmptyUrlIgnored) {
  DataElement url_elem;
  url_elem.SetUrl(std::string(""));
  std::optional<std::string> url = url_elem.GetUrl();
  EXPECT_FALSE(url);
}

TEST(DataElementTest, SetAndGetAlt) {
  std::vector<DataElement> alternatives;
  DataElement elem1;
  elem1.Set<uint8_t>(5);
  alternatives.emplace_back(std::move(elem1));
  DataElement elem2;
  elem2.Set(std::string("foo"));
  alternatives.emplace_back(std::move(elem2));
  DataElement alt_elem;
  alt_elem.SetAlternative(std::move(alternatives));

  EXPECT_EQ(DataElement::Type::kAlternative, alt_elem.type());
  auto alt_get = alt_elem.Get<std::vector<DataElement>>();
  EXPECT_TRUE(alt_get);
  EXPECT_EQ(alt_get.value().size(), 2u);
  EXPECT_EQ(alt_get.value().at(0).Get<uint8_t>().value(), 5);
  EXPECT_EQ(alt_get.value().at(1).Get<std::string>().value(),
            std::string("foo"));
}

TEST(DataElementTest, SetInvalidUrlStringIsNoOp) {
  DataElement elem;
  EXPECT_EQ(DataElement::Type::kNull, elem.type());
  elem.SetUrl(std::string("https://foobar🔷.dev"));

  EXPECT_FALSE(elem.GetUrl());
  EXPECT_EQ(DataElement::Type::kNull, elem.type());
}

TEST(DataElementTest, ReadUrlFromBuffer) {
  StaticByteBuffer buf(
      0x45,  // Type (8: URL) & Size (5: in an additional byte) = 0b01000 101
      0x0B,  // 11 Bytes
      'F',
      'u',
      'c',
      'h',
      's',
      'i',
      'a',
      '.',
      'd',
      'e',
      'v',  // URL String
      0xDE,
      0xAD,
      0xBE,
      0xEF  // Extra data (shouldn't be parsed)
  );

  DataElement read_elem;
  EXPECT_EQ(13u, DataElement::Read(&read_elem, buf));

  EXPECT_EQ(DataElement::Type::kUrl, read_elem.type());
  EXPECT_EQ(std::string("Fuchsia.dev"), *read_elem.GetUrl());
}

TEST(DataElementTest, WriteUrlToBuffer) {
  DataElement url_elem;
  url_elem.SetUrl(std::string("Test.com"));

  auto expected = StaticByteBuffer(
      0x45,  // Type (8: URL) & Size (5: in an additional byte) = 0b01000 101
      0x08,  // 8 Bytes
      'T',
      'e',
      's',
      't',
      '.',
      'c',
      'o',
      'm'  // URL String
  );

  DynamicByteBuffer write_buf(10);

  size_t written = url_elem.Write(&write_buf);

  EXPECT_EQ(expected.size(), written);
  EXPECT_EQ(written, url_elem.WriteSize());
  EXPECT_TRUE(ContainersEqual(expected, write_buf));
}

TEST(DataElementTest, SetAndGetStrings) {
  auto buffer_set_string = make_dynamic_byte_buffer<10>(
      {'s', 'e', 't', ' ', 's', 't', 'r', 'i', 'n', 'g'});
  std::string string_set_string("set string");

  auto buffer_set_buffer = make_dynamic_byte_buffer<10>(
      {'s', 'e', 't', ' ', 'b', 'u', 'f', 'f', 'e', 'r'});
  std::string string_set_buffer("set buffer");

  DataElement elem_set_string;
  elem_set_string.Set(string_set_string);

  EXPECT_EQ(elem_set_string.Get<std::string>(), string_set_string);
  EXPECT_EQ(elem_set_string.Get<DynamicByteBuffer>(), buffer_set_string);

  DataElement elem_set_buffer;
  elem_set_buffer.Set(string_set_buffer);

  EXPECT_EQ(elem_set_buffer.Get<DynamicByteBuffer>(), buffer_set_buffer);
  EXPECT_EQ(elem_set_buffer.Get<std::string>(), string_set_buffer);
}

TEST(DataElementTest, SetAndGetUInt128) {
  const UInt128 kValue = UInt128::FromLittleEndian({0x10,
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
                                                    0x01});
  DataElement elem(kValue);
  EXPECT_EQ(DataElement::Type::kUnsignedInt, elem.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, elem.size());
  ASSERT_TRUE(elem.Get<UInt128>().has_value());
  EXPECT_EQ(kValue, *elem.Get<UInt128>());

  // Smaller integer and mismatched type getters must return std::nullopt.
  EXPECT_FALSE(elem.Get<uint8_t>().has_value());
  EXPECT_FALSE(elem.Get<uint16_t>().has_value());
  EXPECT_FALSE(elem.Get<uint32_t>().has_value());
  EXPECT_FALSE(elem.Get<uint64_t>().has_value());
  EXPECT_FALSE(elem.Get<int8_t>().has_value());
  EXPECT_FALSE(elem.Get<int16_t>().has_value());
  EXPECT_FALSE(elem.Get<int32_t>().has_value());
  EXPECT_FALSE(elem.Get<int64_t>().has_value());
  EXPECT_FALSE(elem.Get<Int128>().has_value());
  EXPECT_FALSE(elem.Get<UUID>().has_value());
  EXPECT_FALSE(elem.Get<bool>().has_value());
  EXPECT_FALSE(elem.Get<std::nullptr_t>().has_value());
  EXPECT_FALSE(elem.Get<std::string>().has_value());

  // Smaller unsigned integers must not match Get<UInt128>().
  elem.Set(uint64_t{42});
  EXPECT_FALSE(elem.Get<UInt128>().has_value());
  EXPECT_EQ(42u, elem.Get<uint64_t>());

  // Default Null element must not match Get<UInt128>().
  DataElement null_elem;
  EXPECT_FALSE(null_elem.Get<UInt128>().has_value());
}

TEST(DataElementTest, SetAndGetInt128) {
  const Int128 kNegValue = Int128::FromLittleEndian({0xF0,
                                                     0xF1,
                                                     0xF2,
                                                     0xF3,
                                                     0xF4,
                                                     0xF5,
                                                     0xF6,
                                                     0xF7,
                                                     0xF8,
                                                     0xF9,
                                                     0xFA,
                                                     0xFB,
                                                     0xFC,
                                                     0xFD,
                                                     0xFE,
                                                     0xFF});
  DataElement elem(kNegValue);
  EXPECT_EQ(DataElement::Type::kSignedInt, elem.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, elem.size());
  ASSERT_TRUE(elem.Get<Int128>().has_value());
  EXPECT_EQ(kNegValue, *elem.Get<Int128>());

  // Smaller signed/unsigned getters and Get<UInt128>() must return nullopt.
  EXPECT_FALSE(elem.Get<UInt128>().has_value());
  EXPECT_FALSE(elem.Get<int8_t>().has_value());
  EXPECT_FALSE(elem.Get<int16_t>().has_value());
  EXPECT_FALSE(elem.Get<int32_t>().has_value());
  EXPECT_FALSE(elem.Get<int64_t>().has_value());
  EXPECT_FALSE(elem.Get<uint8_t>().has_value());
  EXPECT_FALSE(elem.Get<uint16_t>().has_value());
  EXPECT_FALSE(elem.Get<uint32_t>().has_value());
  EXPECT_FALSE(elem.Get<uint64_t>().has_value());

  // Smaller signed integers must not match Get<Int128>().
  elem.Set(int64_t{-7});
  EXPECT_FALSE(elem.Get<Int128>().has_value());
  EXPECT_EQ(-7, elem.Get<int64_t>());
}

TEST(DataElementTest, ReadInt128) {
  // Type 1 (UnsignedInt), Size 4 (16 bytes): header 0x0C.
  // Big-endian wire value: 0x0102030405060708090A0B0C0D0E0F10.
  StaticByteBuffer uint_buf(0x0C,
                            0x01,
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
                            0xAD);  // Trailing data ignored.
  const UInt128 kExpectedLe = UInt128::FromLittleEndian({0x10,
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
                                                         0x01});

  DataElement elem;
  EXPECT_EQ(17u, DataElement::Read(&elem, uint_buf));
  EXPECT_EQ(DataElement::Type::kUnsignedInt, elem.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, elem.size());
  EXPECT_EQ(kExpectedLe, elem.Get<UInt128>());
  EXPECT_FALSE(elem.Get<Int128>().has_value());

  // Type 2 (SignedInt), Size 4 (16 bytes): header 0x14.
  // Big-endian wire value: 0xFFEEDDCCBBAA99887766554433221100.
  StaticByteBuffer sint_buf(0x14,
                            0xFF,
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
  const Int128 kExpectedSignedLe = Int128::FromLittleEndian({0x00,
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

  EXPECT_EQ(17u, DataElement::Read(&elem, sint_buf));
  EXPECT_EQ(DataElement::Type::kSignedInt, elem.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, elem.size());
  EXPECT_EQ(kExpectedSignedLe, elem.Get<Int128>());
  EXPECT_FALSE(elem.Get<UInt128>().has_value());
}

TEST(DataElementTest, ReadInt128TruncatedAndInvalidSizes) {
  DataElement sentinel(uint16_t{0xABCD});

  // Only header bytes or 15 payload bytes (1 byte short).
  EXPECT_EQ(0u, DataElement::Read(&sentinel, StaticByteBuffer(0x0C)));
  EXPECT_EQ(0u, DataElement::Read(&sentinel, StaticByteBuffer(0x14)));
  EXPECT_EQ(0u,
            DataElement::Read(&sentinel,
                              StaticByteBuffer(0x0C,
                                               0x01,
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
                                               0x0F)));
  EXPECT_EQ(0u,
            DataElement::Read(&sentinel,
                              StaticByteBuffer(0x14,
                                               0x01,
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
                                               0x0F)));

  // Variable size descriptors (5=kNextOne, 6=kNextTwo, 7=kNextFour) are invalid
  // for integer data elements per SDP spec Vol 3, Part B, Sec 3.2 & 3.3.
  EXPECT_EQ(0u,
            DataElement::Read(&sentinel, StaticByteBuffer(0x0D, 0x01, 0x00)));
  EXPECT_EQ(
      0u,
      DataElement::Read(&sentinel, StaticByteBuffer(0x0E, 0x00, 0x01, 0x00)));
  EXPECT_EQ(
      0u,
      DataElement::Read(&sentinel,
                        StaticByteBuffer(0x0F, 0x00, 0x00, 0x00, 0x01, 0x00)));
  EXPECT_EQ(0u,
            DataElement::Read(&sentinel, StaticByteBuffer(0x15, 0x01, 0x00)));
  EXPECT_EQ(
      0u,
      DataElement::Read(&sentinel, StaticByteBuffer(0x16, 0x00, 0x01, 0x00)));
  EXPECT_EQ(
      0u,
      DataElement::Read(&sentinel,
                        StaticByteBuffer(0x17, 0x00, 0x00, 0x00, 0x01, 0x00)));

  // Target element must remain unmodified after failed reads.
  EXPECT_EQ(DataElement::Type::kUnsignedInt, sentinel.type());
  EXPECT_EQ(0xABCDu, sentinel.Get<uint16_t>());
}

TEST(DataElementTest, WriteInt128RoundTrip) {
  const UInt128 kUnsignedLe = UInt128::FromLittleEndian({0x10,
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
                                                         0x01});
  const StaticByteBuffer kExpectedUnsignedWire(0x0C,
                                               0x01,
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
  DataElement u_elem(kUnsignedLe);
  EXPECT_EQ(17u, u_elem.WriteSize());

  DynamicByteBuffer too_small(16);
  EXPECT_EQ(0u, u_elem.Write(&too_small));

  DynamicByteBuffer wire_buf(17);
  EXPECT_EQ(17u, u_elem.Write(&wire_buf));
  EXPECT_TRUE(ContainersEqual(kExpectedUnsignedWire, wire_buf));

  DataElement u_read;
  EXPECT_EQ(17u, DataElement::Read(&u_read, wire_buf));
  EXPECT_EQ(DataElement::Type::kUnsignedInt, u_read.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, u_read.size());
  EXPECT_EQ(kUnsignedLe, u_read.Get<UInt128>());

  const Int128 kSignedLe = Int128::FromLittleEndian({0x01,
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
  const StaticByteBuffer kExpectedSignedWire(0x14,
                                             0x80,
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
  DataElement s_elem(kSignedLe);
  EXPECT_EQ(17u, s_elem.WriteSize());
  EXPECT_EQ(0u, s_elem.Write(&too_small));
  EXPECT_EQ(17u, s_elem.Write(&wire_buf));
  EXPECT_TRUE(ContainersEqual(kExpectedSignedWire, wire_buf));

  DataElement s_read;
  EXPECT_EQ(17u, DataElement::Read(&s_read, wire_buf));
  EXPECT_EQ(DataElement::Type::kSignedInt, s_read.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, s_read.size());
  EXPECT_EQ(kSignedLe, s_read.Get<Int128>());
}

TEST(DataElementTest, CloneInt128) {
  const UInt128 kUnsigned = UInt128::FromLittleEndian({0xAA,
                                                       0x01,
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
                                                       0xBB});
  const Int128 kSigned = Int128::FromLittleEndian({0xCC,
                                                   0x10,
                                                   0x20,
                                                   0x30,
                                                   0x40,
                                                   0x50,
                                                   0x60,
                                                   0x70,
                                                   0x80,
                                                   0x90,
                                                   0xA0,
                                                   0xB0,
                                                   0xC0,
                                                   0xD0,
                                                   0xE0,
                                                   0xFF});

  DataElement u_orig(kUnsigned);
  DataElement u_copy = u_orig.Clone();
  u_orig.Set(uint8_t{1});
  EXPECT_EQ("UnsignedInt:1(1)", u_orig.ToString());
  EXPECT_EQ(DataElement::Type::kUnsignedInt, u_copy.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, u_copy.size());
  EXPECT_EQ(kUnsigned, u_copy.Get<UInt128>());

  DataElement s_orig(kSigned);
  DataElement s_copy = s_orig.Clone();
  s_orig.Set(int8_t{-1});
  EXPECT_EQ("SignedInt:1(-1)", s_orig.ToString());
  EXPECT_EQ(DataElement::Type::kSignedInt, s_copy.type());
  EXPECT_EQ(DataElement::Size::kSixteenBytes, s_copy.size());
  EXPECT_EQ(kSigned, s_copy.Get<Int128>());
}

TEST(DataElementTest, Int128NestedInSequenceAndAlternative) {
  const UInt128 kUnsigned = UInt128::FromLittleEndian({0x01, 0x02});
  const Int128 kSigned = Int128::FromLittleEndian({0xFF,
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

  DataElement signed_elem(kSigned);

  std::vector<DataElement> alt_items;
  alt_items.emplace_back(kUnsigned);
  alt_items.emplace_back(signed_elem.Clone());
  DataElement alt_elem;
  alt_elem.SetAlternative(std::move(alt_items));

  std::vector<DataElement> seq_items;
  seq_items.emplace_back(kUnsigned);
  seq_items.emplace_back(std::move(signed_elem));
  seq_items.emplace_back(std::move(alt_elem));
  DataElement seq_elem(std::move(seq_items));

  // Inner alt = 2-byte hdr + 17 + 17 = 36; outer seq = 2-byte hdr + 17 + 17 +
  // 36 = 72 bytes.
  EXPECT_EQ(72u, seq_elem.WriteSize());
  DynamicByteBuffer buf(seq_elem.WriteSize());
  EXPECT_EQ(buf.size(), seq_elem.Write(&buf));

  DataElement read_seq;
  EXPECT_EQ(buf.size(), DataElement::Read(&read_seq, buf));
  ASSERT_EQ(DataElement::Type::kSequence, read_seq.type());
  ASSERT_EQ(3u, read_seq.ElementCount());
  EXPECT_EQ(kUnsigned, read_seq.At(0)->Get<UInt128>());
  EXPECT_EQ(kSigned, read_seq.At(1)->Get<Int128>());

  const DataElement* read_alt = read_seq.At(2);
  ASSERT_EQ(DataElement::Type::kAlternative, read_alt->type());
  ASSERT_EQ(2u, read_alt->ElementCount());
  EXPECT_EQ(kUnsigned, read_alt->At(0)->Get<UInt128>());
  EXPECT_EQ(kSigned, read_alt->At(1)->Get<Int128>());

  // Also verify Get<std::vector<DataElement>>() clones nested 128-bit values.
  auto cloned_vec = read_alt->Get<std::vector<DataElement>>();
  ASSERT_TRUE(cloned_vec.has_value());
  ASSERT_EQ(2u, cloned_vec->size());
  EXPECT_EQ(kUnsigned, cloned_vec->at(0).Get<UInt128>());
  EXPECT_EQ(kSigned, cloned_vec->at(1).Get<Int128>());
}

}  // namespace
}  // namespace bt::sdp

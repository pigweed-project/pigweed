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

#include <numeric>

#include "lib/stdcompat/utility.h"
#include "pw_unit_test/framework.h"

// clang-format off
// All emboss headers are listed (even if they don't have explicit tests) to
// ensure they are compiled.
#include "pw_bluetooth/emboss_util.h"
#include "pw_bluetooth/a2dp_aac.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/a2dp_android_opus.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/a2dp_sbc.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/a2dp_vendor_codec.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/att.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/gatt.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/hci_commands.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/hci_common.emb.h"
#include "pw_bluetooth/hci_data.emb.h"
#include "pw_bluetooth/hci_events.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/hci_h4.emb.h"      // IWYU pragma: keep
#include "pw_bluetooth/hci_test.emb.h"
#include "pw_bluetooth/hci_android.emb.h"    // IWYU pragma: keep
#include "pw_bluetooth/l2cap_frames.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/rfcomm_frames.emb.h"  // IWYU pragma: keep
#include "pw_bluetooth/avctp_avrcp.emb.h"    // IWYU pragma: keep
#include "pw_bluetooth/avdtp.emb.h"          // IWYU pragma: keep
#include "pw_bluetooth/snoop.emb.h"          // IWYU pragma: keep
// clang-format on

namespace pw::bluetooth {
namespace {

// Examples are used in docs.rst.
TEST(EmbossExamples, MakeView) {
  // DOCSTAG: [pw_bluetooth-examples-make_view]
  std::array<uint8_t, 4> buffer = {0x00, 0x01, 0x02, 0x03};
  auto view = emboss::MakeTestCommandPacketView(&buffer);
  EXPECT_TRUE(view.IsComplete());
  EXPECT_EQ(view.payload().Read(), 0x03);
  // DOCSTAG: [pw_bluetooth-examples-make_view]
}

TEST(EmbossTest, MakeView) {
  std::array<uint8_t, 4> buffer = {0x00, 0x01, 0x02, 0x03};
  auto view = emboss::MakeTestCommandPacketView(&buffer);
  EXPECT_TRUE(view.IsComplete());
  EXPECT_EQ(view.payload().Read(), 0x03);
}

static void InitializeIsoPacket(const emboss::IsoDataFramePacketWriter& view,
                                emboss::TsFlag ts_flag,
                                emboss::IsoDataPbFlag pb_flag,
                                size_t sdu_fragment_size) {
  view.header().connection_handle().Write(0x123);
  view.header().ts_flag().Write(ts_flag);
  view.header().pb_flag().Write(pb_flag);

  size_t optional_fields_total_size = 0;
  if (ts_flag == emboss::TsFlag::TIMESTAMP_PRESENT) {
    optional_fields_total_size += 4;
  }

  if ((pb_flag == emboss::IsoDataPbFlag::FIRST_FRAGMENT) ||
      (pb_flag == emboss::IsoDataPbFlag::COMPLETE_SDU)) {
    optional_fields_total_size += 4;
  }

  view.header().data_total_length().Write(sdu_fragment_size +
                                          optional_fields_total_size);
}

// This definition has a mix of full-width values and bitfields and includes
// conditional bitfields. Let's add this to verify that the structure itself
// doesn't get changed incorrectly and that emboss' size calculation matches
// ours.
TEST(EmbossTest, CheckIsoPacketSize) {
  std::array<uint8_t, 2048> buffer{};
  const size_t kSduFragmentSize = 100;
  auto view = emboss::MakeIsoDataFramePacketView(&buffer);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_NOT_PRESENT,
                      emboss::IsoDataPbFlag::FIRST_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 4);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_NOT_PRESENT,
                      emboss::IsoDataPbFlag::INTERMEDIATE_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_NOT_PRESENT,
                      emboss::IsoDataPbFlag::COMPLETE_SDU,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 4);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_NOT_PRESENT,
                      emboss::IsoDataPbFlag::LAST_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_PRESENT,
                      emboss::IsoDataPbFlag::FIRST_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 8);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_PRESENT,
                      emboss::IsoDataPbFlag::INTERMEDIATE_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 4);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_PRESENT,
                      emboss::IsoDataPbFlag::COMPLETE_SDU,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 8);

  InitializeIsoPacket(view,
                      emboss::TsFlag::TIMESTAMP_PRESENT,
                      emboss::IsoDataPbFlag::LAST_FRAGMENT,
                      kSduFragmentSize);
  ASSERT_TRUE(view.IntrinsicSizeInBytes().Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            view.hdr_size().Read() + kSduFragmentSize + 4);
}

// Test and demonstrate various ways of reading opcodes.
TEST(EmbossTest, ReadOpcodesFromCommandHeader) {
  // First two bytes will be used as opcode.
  std::array<uint8_t, 4> buffer = {0x00, 0x00, 0x02, 0x03};
  auto view = emboss::MakeTestCommandPacketView(&buffer);
  EXPECT_TRUE(view.IsComplete());
  auto header = view.header();

  EXPECT_EQ(header.opcode().Read(), emboss::OpCode::UNSPECIFIED);
  EXPECT_EQ(header.opcode_bits().BackingStorage().ReadUInt(), 0x0000);
  EXPECT_EQ(header.opcode_bits().ogf().Read(), 0x00);
  EXPECT_EQ(header.opcode_bits().ocf().Read(), 0x00);

  // LINK_KEY_REQUEST_REPLY is OGF 0x01 and OCF 0x0B.
  header.opcode().Write(emboss::OpCode::LINK_KEY_REQUEST_REPLY);
  EXPECT_EQ(header.opcode().Read(), emboss::OpCode::LINK_KEY_REQUEST_REPLY);
  EXPECT_EQ(header.opcode_bits().BackingStorage().ReadUInt(), 0x040B);
  EXPECT_EQ(header.opcode_bits().ogf().Read(), 0x01);
  EXPECT_EQ(header.opcode_bits().ocf().Read(), 0x0B);
}

// Test and demonstrate various ways of writing opcodes.
TEST(EmbossTest, WriteOpcodesFromCommandHeader) {
  std::array<uint8_t, 4> buffer = {};
  buffer.fill(0xFF);
  auto view = emboss::MakeTestCommandPacketView(&buffer);
  EXPECT_TRUE(view.IsComplete());
  auto header = view.header();

  header.opcode().Write(emboss::OpCode::UNSPECIFIED);
  EXPECT_EQ(header.opcode_bits().BackingStorage().ReadUInt(), 0x0000);

  header.opcode_bits().ocf().Write(0x0B);
  EXPECT_EQ(header.opcode_bits().BackingStorage().ReadUInt(), 0x000B);

  header.opcode_bits().ogf().Write(0x01);
  EXPECT_EQ(header.opcode_bits().BackingStorage().ReadUInt(), 0x040B);
  // LINK_KEY_REQUEST_REPLY is OGF 0x01 and OCF 0x0B.
  EXPECT_EQ(header.opcode().Read(), emboss::OpCode::LINK_KEY_REQUEST_REPLY);
}

// Test and demonstrate using to_underlying with OpCodes enums
TEST(EmbossTest, OPCodeEnumsWithToUnderlying) {
  EXPECT_EQ(0x0000, cpp23::to_underlying(emboss::OpCode::UNSPECIFIED));
}

TEST(EmbossTest, ReadAndWriteOpcodesInCommandResponseHeader) {
  // First two bytes will be used as opcode.
  std::array<uint8_t,
             emboss::ReadBufferSizeCommandCompleteEventView::SizeInBytes()>
      buffer;
  std::iota(buffer.begin(), buffer.end(), 100);
  auto view = emboss::MakeReadBufferSizeCommandCompleteEventView(&buffer);
  EXPECT_TRUE(view.IsComplete());
  auto header = view.command_complete();

  header.command_opcode_uint().Write(0x0000);
  EXPECT_EQ(header.command_opcode().Read(), emboss::OpCode::UNSPECIFIED);
  EXPECT_EQ(header.command_opcode_bits().BackingStorage().ReadUInt(), 0x0000);
  EXPECT_EQ(header.command_opcode_bits().ogf().Read(), 0x00);
  EXPECT_EQ(header.command_opcode_bits().ocf().Read(), 0x00);

  // LINK_KEY_REQUEST_REPLY is OGF 0x01 and OCF 0x0B.
  header.command_opcode().Write(emboss::OpCode::LINK_KEY_REQUEST_REPLY);
  EXPECT_EQ(header.command_opcode().Read(),
            emboss::OpCode::LINK_KEY_REQUEST_REPLY);
  EXPECT_EQ(header.command_opcode_bits().BackingStorage().ReadUInt(), 0x040B);
  EXPECT_EQ(header.command_opcode_bits().ogf().Read(), 0x01);
  EXPECT_EQ(header.command_opcode_bits().ocf().Read(), 0x0B);
}

TEST(EmbossTest, ReadAndWriteEventCodesInEventHeader) {
  std::array<uint8_t, emboss::EventHeaderWriter::SizeInBytes()> buffer;
  std::iota(buffer.begin(), buffer.end(), 100);
  auto header = emboss::MakeEventHeaderView(&buffer);
  EXPECT_TRUE(header.IsComplete());

  header.event_code_uint().Write(
      cpp23::to_underlying(emboss::EventCode::NUMBER_OF_COMPLETED_PACKETS));
  EXPECT_EQ(header.event_code().Read(),
            emboss::EventCode::NUMBER_OF_COMPLETED_PACKETS);
  EXPECT_EQ(
      header.event_code_uint().Read(),
      cpp23::to_underlying(emboss::EventCode::NUMBER_OF_COMPLETED_PACKETS));

  EXPECT_EQ(
      header.event_code_uint().Read(),
      cpp23::to_underlying(emboss::EventCode::NUMBER_OF_COMPLETED_PACKETS));

  header.event_code().Write(emboss::EventCode::CONNECTION_REQUEST);
  EXPECT_EQ(header.event_code_uint().Read(),
            cpp23::to_underlying(emboss::EventCode::CONNECTION_REQUEST));
}

TEST(EmbossTest, ReadCommandPayloadLength) {
  std::array<uint8_t, 8> hci_buffer = {
      0x4c, 0xfc, 0x05, 0x73, 0x86, 0x30, 0x00, 0x00};
  emboss::CommandHeaderView command = emboss::MakeCommandHeaderView(
      hci_buffer.data(), emboss::CommandHeaderView::SizeInBytes());
  EXPECT_TRUE(command.IsComplete());
  EXPECT_EQ(command.parameter_total_size().Read(), 5);
}

TEST(EmbossTest, ReadEventPayloadLength) {
  std::array<uint8_t, 8> hci_buffer = {0x0e, 0x04, 0x01, 0x2e, 0xfc, 0x00};
  emboss::EventHeaderView event = emboss::MakeEventHeaderView(
      hci_buffer.data(), emboss::EventHeaderView::SizeInBytes());
  EXPECT_TRUE(event.IsComplete());
  EXPECT_EQ(event.parameter_total_size().Read(), 4);
}

TEST(EmbossTest, ReadAclPayloadLength) {
  std::array<uint8_t, 16> hci_buffer = {0x0c,
                                        0x00,
                                        0x0c,
                                        0x00,
                                        0x08,
                                        0x00,
                                        0x01,
                                        0x00,
                                        0x06,
                                        0x06,
                                        0x04,
                                        0x00,
                                        0x5b,
                                        0x00,
                                        0x41,
                                        0x00};
  emboss::AclDataFrameHeaderView acl = emboss::MakeAclDataFrameHeaderView(
      hci_buffer.data(), emboss::AclDataFrameHeaderView::SizeInBytes());
  EXPECT_TRUE(acl.IsComplete());
  EXPECT_EQ(acl.data_total_length().Read(), 12);
}

TEST(EmbossTest, ReadScoPayloadLength) {
  std::array<uint8_t, 9> hci_buffer = {
      0x02, 0x00, 0x06, 0xFF, 0xD3, 0x4A, 0x1B, 0x2C, 0x3D};
  emboss::ScoDataHeaderView sco = emboss::ScoDataHeaderView(
      hci_buffer.data(), emboss::ScoDataHeaderView::SizeInBytes());
  EXPECT_TRUE(sco.IsComplete());
  EXPECT_EQ(sco.data_total_length().Read(), 6);
}

TEST(EmbossTest, WriteSniffMode) {
  std::array<uint8_t, emboss::SniffModeCommandWriter::SizeInBytes()> buffer{};
  emboss::SniffModeCommandWriter writer =
      emboss::MakeSniffModeCommandView(&buffer);
  writer.header().opcode().Write(emboss::OpCode::SNIFF_MODE);
  writer.header().parameter_total_size().Write(
      emboss::SniffModeCommandWriter::SizeInBytes() -
      emboss::CommandHeaderWriter::SizeInBytes());
  writer.connection_handle().Write(0x0004);
  writer.sniff_max_interval().Write(0x0330);
  writer.sniff_min_interval().Write(0x0190);
  writer.sniff_attempt().Write(0x0004);
  writer.sniff_timeout().Write(0x0001);
  std::array<uint8_t, emboss::SniffModeCommandView::SizeInBytes()> expected{
      // Opcode (LSB, MSB)
      0x03,
      0x08,
      // Parameter Total Size
      0x0A,
      // Connection Handle (LSB, MSB)
      0x04,
      0x00,
      // Sniff Max Interval (LSB, MSB)
      0x30,
      0x03,
      // Sniff Min Interval (LSB, MSB)
      0x90,
      0x01,
      // Sniff Attempt (LSB, MSB)
      0x04,
      0x00,
      // Sniff Timeout (LSB, MSB)
      0x01,
      0x00};
  EXPECT_EQ(buffer, expected);
}

TEST(EmbossTest, ReadSniffMode) {
  std::array<uint8_t, emboss::SniffModeCommandView::SizeInBytes()> buffer{
      // Opcode (LSB, MSB)
      0x03,
      0x08,
      // Parameter Total Size
      0x0A,
      // Connection Handle (LSB, MSB)
      0x04,
      0x00,
      // Sniff Max Interval (LSB, MSB)
      0x30,
      0x03,
      // Sniff Min Interval (LSB, MSB)
      0x90,
      0x01,
      // Sniff Attempt (LSB, MSB)
      0x04,
      0x00,
      // Sniff Timeout (LSB, MSB)
      0x01,
      0x00};
  emboss::SniffModeCommandView view = emboss::MakeSniffModeCommandView(&buffer);
  EXPECT_EQ(view.header().opcode().Read(), emboss::OpCode::SNIFF_MODE);
  EXPECT_TRUE(view.header().IsComplete());
  EXPECT_EQ(view.connection_handle().Read(), 0x0004);
  EXPECT_EQ(view.sniff_max_interval().Read(), 0x0330);
  EXPECT_EQ(view.sniff_min_interval().Read(), 0x0190);
  EXPECT_EQ(view.sniff_attempt().Read(), 0x0004);
  EXPECT_EQ(view.sniff_timeout().Read(), 0x0001);
}

TEST(EmbossTest, ReadRfcomm) {
  std::array<uint8_t,
             emboss::RfcommFrame::MinSizeInBytes() + /*credits*/ 1 +
                 /*payload*/ 3>
      buffer_with_credits = {// Address
                             0x19,
                             // UIH Poll/Final
                             0xFF,
                             // Information Length
                             0x07,
                             // Credits
                             0x0A,
                             // Payload/Information
                             0xAB,
                             0xCD,
                             0xEF,
                             // FCS
                             0x49};

  emboss::RfcommFrameView rfcomm =
      emboss::MakeRfcommFrameView(&buffer_with_credits);
  EXPECT_TRUE(rfcomm.Ok());
  EXPECT_EQ(rfcomm.credits().Read(), 10);

  EXPECT_EQ(rfcomm.information()[0].Read(), 0xAB);
  EXPECT_EQ(rfcomm.information()[1].Read(), 0xCD);
  EXPECT_EQ(rfcomm.information()[2].Read(), 0xEF);

  EXPECT_EQ(rfcomm.fcs().Read(), 0x49);

  std::array<uint8_t,
             emboss::RfcommFrame::MinSizeInBytes() +
                 /*payload*/ 3>
      buffer_without_credits = {// Address
                                0x19,
                                // UIH
                                0xEF,
                                // Information Length
                                0x07,
                                // Payload/Information
                                0xAB,
                                0xCD,
                                0xEF,
                                // FCS
                                0x55};

  rfcomm = emboss::MakeRfcommFrameView(&buffer_without_credits);
  EXPECT_TRUE(rfcomm.Ok());
  EXPECT_FALSE(rfcomm.has_credits().ValueOrDefault());
  EXPECT_EQ(rfcomm.information()[0].Read(), 0xAB);
  EXPECT_EQ(rfcomm.information()[1].Read(), 0xCD);
  EXPECT_EQ(rfcomm.information()[2].Read(), 0xEF);
  EXPECT_EQ(rfcomm.fcs().Read(), 0x55);
}

TEST(EmbossTest, ReadRfcommExtended) {
  constexpr size_t kMaxShortLength = 0x7f;
  std::array<uint8_t,
             emboss::RfcommFrame::MinSizeInBytes() + /*length_extended*/ 1 +
                 /*credits*/ 1 +
                 /*payload*/ (kMaxShortLength + 1)>
      buffer_extended_length_with_credits = {
          // Address
          0x19,
          // UIH Poll/Final
          0xFF,
          // Information Length
          0x00,
          0x01,
          // Credits
          0x0A,
          // Payload/Information
          0xAB,
          0xCD,
          0xEF,
  };

  // FCS
  buffer_extended_length_with_credits
      [buffer_extended_length_with_credits.size() - 1] = 0x49;

  emboss::RfcommFrameView rfcomm =
      emboss::MakeRfcommFrameView(&buffer_extended_length_with_credits);
  EXPECT_TRUE(rfcomm.Ok());
  EXPECT_TRUE(rfcomm.has_credits().ValueOrDefault());
  EXPECT_TRUE(rfcomm.has_length_extended().ValueOrDefault());
  EXPECT_EQ(rfcomm.information_length().Read(), 128);
  EXPECT_EQ(rfcomm.information()[0].Read(), 0xAB);
  EXPECT_EQ(rfcomm.information()[1].Read(), 0xCD);
  EXPECT_EQ(rfcomm.information()[2].Read(), 0xEF);
  EXPECT_EQ(rfcomm.fcs().Read(), 0x49);
}

TEST(EmbossTest, WriteRfcomm) {
  const std::array<uint8_t, 3> expected_payload = {0xAB, 0xCD, 0xEF};
  constexpr size_t kFrameSize = emboss::RfcommFrame::MinSizeInBytes() +
                                /*credits*/ 1 + expected_payload.size();
  std::array<uint8_t, kFrameSize> buffer{};

  emboss::RfcommFrameWriter rfcomm = emboss::MakeRfcommFrameView(&buffer);
  rfcomm.extended_address().Write(true);
  rfcomm.command_response().Write(false);
  rfcomm.direction().Write(false);
  rfcomm.channel().Write(3);
  rfcomm.control().Write(
      emboss::RfcommFrameType::
          UNNUMBERED_INFORMATION_WITH_HEADER_CHECK_AND_POLL_FINAL);

  rfcomm.length_extended_flag().Write(emboss::RfcommLengthExtended::NORMAL);
  rfcomm.length().Write(expected_payload.size());

  EXPECT_TRUE(rfcomm.has_credits().ValueOrDefault());
  rfcomm.credits().Write(10);

  std::memcpy(rfcomm.information().BackingStorage().data(),
              expected_payload.data(),
              expected_payload.size());
  rfcomm.fcs().Write(0x49);

  std::array<uint8_t, kFrameSize> expected{// Address
                                           0x19,
                                           // UIH Poll/Final
                                           0xFF,
                                           // Information Length
                                           0x07,
                                           // Credits
                                           0x0A,
                                           // Payload/Information
                                           0xAB,
                                           0xCD,
                                           0xEF,
                                           // FCS
                                           0x49};
  EXPECT_EQ(buffer, expected);
}

TEST(EmbossTest, WriteRfcommExtended) {
  const std::array<uint8_t, 128> expected_payload = {0xAB, 0xCD, 0xEF};
  constexpr size_t kFrameSize = emboss::RfcommFrame::MinSizeInBytes() +
                                /* length_extended */ 1 +
                                /*credits*/ 1 + expected_payload.size();
  std::array<uint8_t, kFrameSize> buffer{};

  emboss::RfcommFrameWriter rfcomm = emboss::MakeRfcommFrameView(&buffer);
  rfcomm.extended_address().Write(true);
  rfcomm.command_response().Write(false);
  rfcomm.direction().Write(false);
  rfcomm.channel().Write(3);
  rfcomm.control().Write(
      emboss::RfcommFrameType::
          UNNUMBERED_INFORMATION_WITH_HEADER_CHECK_AND_POLL_FINAL);

  rfcomm.length_extended_flag().Write(emboss::RfcommLengthExtended::EXTENDED);
  rfcomm.length_extended().Write(expected_payload.size());

  EXPECT_TRUE(rfcomm.has_credits().ValueOrDefault());
  rfcomm.credits().Write(10);

  std::memcpy(rfcomm.information().BackingStorage().data(),
              expected_payload.data(),
              expected_payload.size());
  rfcomm.fcs().Write(0x49);

  std::array<uint8_t, kFrameSize> expected{
      // Address
      0x19,
      // UIH Poll/Final
      0xFF,
      // Information Length
      0x00,
      0x01,
      // Credits
      0x0A,
      // Payload/Information
      0xAB,
      0xCD,
      0xEF,
  };
  // FCS
  expected[expected.size() - 1] = 0x49;

  EXPECT_EQ(expected[2], buffer[2]);
  EXPECT_EQ(expected[3], buffer[3]);

  EXPECT_EQ(buffer, expected);
}

TEST(EmbossTest, WriteSniffOffloadParametersZeroFields) {
  std::array<uint8_t,
             vendor::android_hci::WriteSniffOffloadParametersCommandWriter::
                 SizeInBytes()>
      buffer{};
  vendor::android_hci::WriteSniffOffloadParametersCommandWriter writer =
      vendor::android_hci::MakeWriteSniffOffloadParametersCommandView(&buffer);

  writer.header().opcode().Write(emboss::OpCode::UNSPECIFIED);
  writer.header().parameter_total_size().Write(
      vendor::android_hci::WriteSniffOffloadParametersCommandView::
          SizeInBytes() -
      emboss::CommandHeaderView::SizeInBytes());

  writer.connection_handle().Write(0x0004);
  writer.max_interval().Write(0x0000);
  writer.min_interval().Write(0x0000);
  writer.attempts().Write(0x0000);
  writer.sniff_timeout().Write(0x0000);
  writer.link_inactivity_timeout().Write(0x0000);
  writer.max_latency().Write(0x0000);
  writer.min_remote_timeout().Write(0x0000);
  writer.min_local_timeout().Write(0x0000);

  EXPECT_TRUE(writer.Ok());
  EXPECT_TRUE(writer.IsComplete());
}

TEST(EmbossTest, ReadWriteMaxSlotsChange) {
  std::array<uint8_t, emboss::MaxSlotsChangeEventView::SizeInBytes()> buffer{};
  auto writer = emboss::MakeMaxSlotsChangeEventView(&buffer);

  writer.header().event_code().Write(emboss::EventCode::MAX_SLOTS_CHANGE);
  writer.header().parameter_total_size().Write(
      emboss::MaxSlotsChangeEventView::SizeInBytes() -
      emboss::EventHeaderWriter::SizeInBytes());
  writer.connection_handle().Write(0x0123);
  writer.lmp_max_slots().Write(5);

  EXPECT_TRUE(writer.IsComplete());

  auto reader = emboss::MakeMaxSlotsChangeEventView(&buffer);
  EXPECT_TRUE(reader.Ok());
  EXPECT_EQ(reader.header().event_code().Read(),
            emboss::EventCode::MAX_SLOTS_CHANGE);
  EXPECT_EQ(reader.connection_handle().Read(), 0x0123);
  EXPECT_EQ(reader.lmp_max_slots().Read(), 5);
}

TEST(EmbossTest, ReadWriteConnectionPacketTypeChanged) {
  std::array<uint8_t,
             emboss::ConnectionPacketTypeChangedEventView::SizeInBytes()>
      buffer{};
  auto writer = emboss::MakeConnectionPacketTypeChangedEventView(&buffer);

  writer.header().event_code().Write(
      emboss::EventCode::CONNECTION_PACKET_TYPE_CHANGED);
  writer.header().parameter_total_size().Write(
      emboss::ConnectionPacketTypeChangedEventView::SizeInBytes() -
      emboss::EventHeaderWriter::SizeInBytes());
  writer.status().Write(emboss::StatusCode::SUCCESS);
  writer.connection_handle().Write(0x0123);
  writer.packet_type().BackingStorage().WriteUInt(0xcc18);

  EXPECT_TRUE(writer.IsComplete());

  auto reader = emboss::MakeConnectionPacketTypeChangedEventView(&buffer);
  EXPECT_TRUE(reader.Ok());
  EXPECT_EQ(reader.header().event_code().Read(),
            emboss::EventCode::CONNECTION_PACKET_TYPE_CHANGED);
  EXPECT_EQ(reader.status().Read(), emboss::StatusCode::SUCCESS);
  EXPECT_EQ(reader.connection_handle().Read(), 0x0123);
  EXPECT_EQ(reader.packet_type().BackingStorage().ReadUInt(), 0xcc18);
}

TEST(EmbossTest, AvrcpVolumeControlPacket) {
  // 1. SetAbsoluteVolume Command
  std::array<uint8_t, 14> volume_cmd = {
      0x00,  // Transaction Label (0) | Packet Type (0, Single) | C/R (0,
             // Command)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x00,  // AV/C Header: ctype (0, CONTROL)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x50,  // PDU ID (0x50, SetAbsoluteVolume)
      0x00,  // Packet Type (AVRCP fragmentation, usually 0)
      0x00,  // Parameter Length (MSB)
      0x01,  // Parameter Length (LSB)
      0x00   // Volume (0%)
  };

  auto view_vendor = emboss::MakeAvrcpVendorDependentPacketView(&volume_cmd);
  ASSERT_TRUE(view_vendor.Ok());
  EXPECT_TRUE(view_vendor.IsComplete());
  EXPECT_EQ(view_vendor.avrcp_header().pdu_id().Read(), 0x50);

  auto view1 = emboss::MakeAvrcpVolumeControlPacketView(&volume_cmd);
  ASSERT_TRUE(view1.Ok());
  EXPECT_TRUE(view1.IsComplete());
  EXPECT_EQ(view1.avctp_header().packet_type().Read(),
            emboss::AvctpPacketType::SINGLE_PACKET);
  EXPECT_FALSE(view1.avctp_header().cr().Read());
  EXPECT_FALSE(view1.avctp_header().ipid().Read());
  EXPECT_EQ(view1.avctp_header().transaction_label().Read(), 0u);
  EXPECT_EQ(view1.profile_id().Read(), 0x110E);
  EXPECT_EQ(view1.avc_header().ctype().Read(), emboss::AvcCtype::CONTROL);
  EXPECT_EQ(view1.avc_header().subunit_address().subunit_type().Read(), 9);
  EXPECT_EQ(view1.avc_header().subunit_address().subunit_id().Read(), 0);
  EXPECT_EQ(view1.avc_header().opcode().Read(), 0x00);
  EXPECT_EQ(view1.avrcp_header().company_id().Read(), 0x001958u);
  EXPECT_EQ(view1.avrcp_header().pdu_id().Read(), 0x50);
  EXPECT_EQ(view1.packet_type().Read(), 0);
  EXPECT_EQ(view1.parameter_length().Read(), 1);
  ASSERT_TRUE(view1.absolute_volume().Ok());
  EXPECT_EQ(view1.absolute_volume().Read(), 0);
  EXPECT_FALSE(view1.event_id().Ok());
  EXPECT_FALSE(view1.volume().Ok());

  // 2. SetAbsoluteVolume Response (ACCEPTED)
  std::array<uint8_t, 14> volume_resp = {
      0x22,  // Transaction Label (2) | Packet Type (0, Single) | C/R (1,
             // Response)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x09,  // AV/C Header: response (0x09, ACCEPTED)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x50,  // PDU ID (0x50, SetAbsoluteVolume)
      0x00,  // Packet Type
      0x00,  // Parameter Length (MSB)
      0x01,  // Parameter Length (LSB)
      0x3f   // Volume (50%)
  };

  auto view_resp = emboss::MakeAvrcpVolumeControlPacketView(&volume_resp);
  ASSERT_TRUE(view_resp.Ok());
  EXPECT_TRUE(view_resp.IsComplete());
  EXPECT_EQ(view_resp.avctp_header().packet_type().Read(),
            emboss::AvctpPacketType::SINGLE_PACKET);
  EXPECT_TRUE(view_resp.avctp_header().cr().Read());
  EXPECT_FALSE(view_resp.avctp_header().ipid().Read());
  EXPECT_EQ(view_resp.avctp_header().transaction_label().Read(), 2u);
  EXPECT_EQ(view_resp.profile_id().Read(), 0x110E);
  EXPECT_EQ(view_resp.avc_header().response().Read(),
            emboss::AvcResponseCode::ACCEPTED);
  EXPECT_EQ(view_resp.avrcp_header().pdu_id().Read(), 0x50);
  EXPECT_EQ(view_resp.parameter_length().Read(), 1);
  ASSERT_TRUE(view_resp.absolute_volume().Ok());
  EXPECT_EQ(view_resp.absolute_volume().Read(), 0x3f);
  EXPECT_FALSE(view_resp.event_id().Ok());

  // 3. RegisterNotification Command
  std::array<uint8_t, 18> volume_notify_cmd = {
      0x30,  // Transaction Label (3) | Packet Type (0, Single) | C/R (0,
             // Command)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x00,  // AV/C Header: ctype (0, CONTROL)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x31,  // PDU ID (0x31, RegisterNotification)
      0x00,  // Packet Type
      0x00,  // Parameter Length (MSB)
      0x05,  // Parameter Length (LSB)
      0x0d,  // Event ID (0x0d, VolumeChanged)
      0x00,  // Playback Interval (byte 1)
      0x00,  // Playback Interval (byte 2)
      0x00,  // Playback Interval (byte 3)
      0x00,  // Playback Interval (byte 4)
  };

  auto view2 = emboss::MakeAvrcpVolumeControlPacketView(&volume_notify_cmd);
  ASSERT_TRUE(view2.Ok());
  EXPECT_TRUE(view2.IsComplete());
  EXPECT_EQ(view2.avctp_header().packet_type().Read(),
            emboss::AvctpPacketType::SINGLE_PACKET);
  EXPECT_FALSE(view2.avctp_header().cr().Read());
  EXPECT_EQ(view2.avctp_header().transaction_label().Read(), 3u);
  EXPECT_EQ(view2.profile_id().Read(), 0x110E);
  EXPECT_EQ(view2.avc_header().opcode().Read(), 0x00);
  EXPECT_EQ(view2.avrcp_header().company_id().Read(), 0x001958u);
  EXPECT_EQ(view2.avrcp_header().pdu_id().Read(), 0x31);
  EXPECT_EQ(view2.packet_type().Read(), 0);
  EXPECT_EQ(view2.parameter_length().Read(), 5);
  ASSERT_TRUE(view2.event_id().Ok());
  EXPECT_EQ(view2.event_id().Read(), 0x0D);
  EXPECT_FALSE(view2.playback_interval().Ok());
  EXPECT_FALSE(view2.volume().Ok());
  EXPECT_FALSE(view2.absolute_volume().Ok());

  // 4. RegisterNotification Interim Response
  std::array<uint8_t, 15> volume_notify_interim_resp = {
      0x32,  // Transaction Label (3) | Packet Type (0, Single) | C/R (1,
             // Response)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x0f,  // AV/C Header: response (0x0f, INTERIM)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x31,  // PDU ID (0x31, RegisterNotification)
      0x00,  // Packet Type
      0x00,  // Parameter Length (MSB)
      0x02,  // Parameter Length (LSB)
      0x0d,  // Event ID (0x0d, VolumeChanged)
      0x40,  // Volume (0x40, 50%)
  };

  auto view_interim =
      emboss::MakeAvrcpVolumeControlPacketView(&volume_notify_interim_resp);
  ASSERT_TRUE(view_interim.Ok());
  EXPECT_TRUE(view_interim.IsComplete());
  EXPECT_EQ(view_interim.avctp_header().packet_type().Read(),
            emboss::AvctpPacketType::SINGLE_PACKET);
  EXPECT_TRUE(view_interim.avctp_header().cr().Read());
  EXPECT_EQ(view_interim.avctp_header().transaction_label().Read(), 3u);
  EXPECT_EQ(view_interim.profile_id().Read(), 0x110E);
  EXPECT_EQ(view_interim.avc_header().response().Read(),
            emboss::AvcResponseCode::INTERIM);
  EXPECT_EQ(view_interim.avrcp_header().pdu_id().Read(), 0x31);
  EXPECT_EQ(view_interim.packet_type().Read(), 0);
  EXPECT_EQ(view_interim.parameter_length().Read(), 2);
  ASSERT_TRUE(view_interim.event_id().Ok());
  EXPECT_EQ(view_interim.event_id().Read(), 0x0D);
  ASSERT_TRUE(view_interim.volume().Ok());
  EXPECT_EQ(view_interim.volume().Read(), 0x40);
  EXPECT_FALSE(view_interim.playback_interval().Ok());

  // 5. RegisterNotification Changed Response (Volume)
  std::array<uint8_t, 15> volume_notify_changed_resp = {
      0x32,  // Transaction Label (3) | Packet Type (0, Single) | C/R (1,
             // Response)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x0d,  // AV/C Header: response (0x0d, CHANGED)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x31,  // PDU ID (0x31, RegisterNotification)
      0x00,  // Packet Type
      0x00,  // Parameter Length (MSB)
      0x02,  // Parameter Length (LSB)
      0x0d,  // Event ID (0x0d, VolumeChanged)
      0x48,  // Volume (0x48, 56.5%)
  };

  auto view_changed =
      emboss::MakeAvrcpVolumeControlPacketView(&volume_notify_changed_resp);
  ASSERT_TRUE(view_changed.Ok());
  EXPECT_TRUE(view_changed.IsComplete());
  EXPECT_EQ(view_changed.avctp_header().packet_type().Read(),
            emboss::AvctpPacketType::SINGLE_PACKET);
  EXPECT_TRUE(view_changed.avctp_header().cr().Read());
  EXPECT_FALSE(view_changed.avctp_header().ipid().Read());
  EXPECT_EQ(view_changed.profile_id().Read(), 0x110E);
  EXPECT_EQ(view_changed.avc_header().response().Read(),
            emboss::AvcResponseCode::CHANGED);
  EXPECT_EQ(view_changed.avrcp_header().pdu_id().Read(), 0x31);
  EXPECT_EQ(view_changed.packet_type().Read(), 0);
  EXPECT_EQ(view_changed.parameter_length().Read(), 2);
  ASSERT_TRUE(view_changed.event_id().Ok());
  EXPECT_EQ(view_changed.event_id().Read(), 0x0D);
  ASSERT_TRUE(view_changed.volume().Ok());
  EXPECT_EQ(view_changed.volume().Read(), 0x48);

  // 6. RegisterNotification Changed Response (PlaybackStatus)
  std::array<uint8_t, 15> status_notify_changed_resp = {
      0x32,  // Transaction Label (3) | Packet Type (0, Single) | C/R (1,
             // Response)
      0x11,  // Profile ID (0x110E, AVRCP)
      0x0E,
      0x0d,  // AV/C Header: response (0x0d, CHANGED)
      0x48,  // Subunit type (9, Panel) & Subunit ID (0)
      0x00,  // Opcode (0x00, Vendor Dependent)
      0x00,  // Company ID (0x001958, Bluetooth SIG)
      0x19,
      0x58,
      0x31,  // PDU ID (0x31, RegisterNotification)
      0x00,  // Packet Type
      0x00,  // Parameter Length (MSB)
      0x02,  // Parameter Length (LSB)
      0x01,  // Event ID (0x01, PlaybackStatusChanged)
      0x01,  // Status (0x01, PLAYING)
  };

  auto view_status_changed =
      emboss::MakeAvrcpVolumeControlPacketView(&status_notify_changed_resp);
  ASSERT_TRUE(view_status_changed.Ok());
  EXPECT_TRUE(view_status_changed.IsComplete());
  EXPECT_EQ(view_status_changed.event_id().Read(), 0x01);
  EXPECT_FALSE(view_status_changed.volume().Ok());
  ASSERT_TRUE(view_status_changed.playback_status().Ok());
  EXPECT_EQ(view_status_changed.playback_status().Read(),
            emboss::AvrcpPlayStatus::PLAYING);

  // 7. Insufficient buffer size test
  std::array<uint8_t, 10> small_buffer = {
      0x00, 0x11, 0x0E, 0x00, 0x48, 0x00, 0x00, 0x19, 0x58, 0x31};
  auto view4 = emboss::MakeAvrcpVolumeControlPacketView(&small_buffer);
  EXPECT_FALSE(view4.Ok());
}

TEST(EmbossTest, ReadWriteLERemoveCIGCommandCompleteEvent) {
  std::array<uint8_t,
             emboss::LERemoveCIGCommandCompleteEventView::SizeInBytes()>
      buffer{};
  auto writer = emboss::MakeLERemoveCIGCommandCompleteEventView(&buffer);

  writer.command_complete().header().event_code().Write(
      emboss::EventCode::COMMAND_COMPLETE);
  writer.command_complete().header().parameter_total_size().Write(
      emboss::LERemoveCIGCommandCompleteEventView::SizeInBytes() -
      emboss::EventHeaderWriter::SizeInBytes());
  writer.command_complete().num_hci_command_packets().Write(1);
  writer.command_complete().command_opcode().Write(
      emboss::OpCode::LE_REMOVE_CIG);
  writer.status().Write(emboss::StatusCode::SUCCESS);
  writer.cig_id().Write(0x05);

  EXPECT_TRUE(writer.IsComplete());

  auto reader = emboss::MakeLERemoveCIGCommandCompleteEventView(&buffer);
  EXPECT_TRUE(reader.Ok());
  EXPECT_EQ(reader.status().Read(), emboss::StatusCode::SUCCESS);
  EXPECT_EQ(reader.cig_id().Read(), 0x05);
}

TEST(EmbossTest, CommandHeaderOpcodeUintAndLeSubEventCodes) {
  std::array<uint8_t, emboss::CommandHeaderView::SizeInBytes()> buffer{};
  auto writer = emboss::MakeCommandHeaderView(&buffer);

  // Vendor-specific opcode (OGF 0x3F, OCF 0x0155 -> 0xFD55) unknown to OpCode.
  writer.opcode_uint().Write(0xFD55);
  writer.parameter_total_size().Write(0);
  EXPECT_TRUE(writer.Ok());

  auto reader = emboss::MakeCommandHeaderView(&buffer);
  ASSERT_TRUE(reader.Ok());
  EXPECT_EQ(reader.opcode_uint().Read(), 0xFD55);
  EXPECT_EQ(reader.opcode_bits().ogf().Read(), 0x3F);
  EXPECT_EQ(reader.opcode_bits().ocf().Read(), 0x0155);

  EXPECT_EQ(cpp23::to_underlying(emboss::LeSubEventCode::CREATE_BIG_COMPLETE),
            0x1B);
  EXPECT_EQ(
      cpp23::to_underlying(emboss::LeSubEventCode::TERMINATE_BIG_COMPLETE),
      0x1C);
  EXPECT_EQ(cpp23::to_underlying(emboss::LeSubEventCode::CIS_ESTABLISHED_V2),
            0x2A);
}

TEST(EmbossTest, LERemoteConnectionParameterRequest) {
  std::array<
      uint8_t,
      emboss::LERemoteConnectionParameterRequestSubeventView::SizeInBytes()>
      event_buf{};
  auto event_writer =
      emboss::MakeLERemoteConnectionParameterRequestSubeventView(&event_buf);
  event_writer.le_meta_event().header().event_code().Write(
      emboss::EventCode::LE_META_EVENT);
  event_writer.le_meta_event().header().parameter_total_size().Write(
      emboss::LERemoteConnectionParameterRequestSubeventView::SizeInBytes() -
      emboss::EventHeaderView::SizeInBytes());
  event_writer.le_meta_event().subevent_code_enum().Write(
      emboss::LeSubEventCode::REMOTE_CONNECTION_PARAMETER_REQUEST);
  event_writer.connection_handle().Write(0x0001);
  event_writer.interval_min().Write(0x0006);
  event_writer.interval_max().Write(0x0018);
  event_writer.max_latency().Write(0x0000);
  event_writer.timeout().Write(0x00C8);
  EXPECT_TRUE(event_writer.Ok());

  std::array<
      uint8_t,
      emboss::LERemoteConnectionParameterRequestReplyCommandView::SizeInBytes()>
      reply_buf{};
  auto reply_writer =
      emboss::MakeLERemoteConnectionParameterRequestReplyCommandView(
          &reply_buf);
  reply_writer.header().opcode().Write(
      emboss::OpCode::LE_REMOTE_CONNECTION_PARAMETER_REQUEST_REPLY);
  reply_writer.header().parameter_total_size().Write(
      emboss::LERemoteConnectionParameterRequestReplyCommandView::
          SizeInBytes() -
      emboss::CommandHeaderView::SizeInBytes());
  reply_writer.connection_handle().Write(0x0001);
  reply_writer.interval_min().Write(0x0006);
  reply_writer.interval_max().Write(0x0018);
  reply_writer.max_latency().Write(0x0000);
  reply_writer.timeout().Write(0x00C8);
  reply_writer.min_connection_event_length().Write(0x0000);
  reply_writer.max_connection_event_length().Write(0x0000);
  EXPECT_TRUE(reply_writer.Ok());

  std::array<
      uint8_t,
      emboss::LERemoteConnectionParameterRequestNegativeReplyCommandView::
          SizeInBytes()>
      neg_reply_buf{};
  auto neg_reply_writer =
      emboss::MakeLERemoteConnectionParameterRequestNegativeReplyCommandView(
          &neg_reply_buf);
  neg_reply_writer.header().opcode().Write(
      emboss::OpCode::LE_REMOTE_CONNECTION_PARAMETER_REQUEST_NEGATIVE_REPLY);
  neg_reply_writer.header().parameter_total_size().Write(
      emboss::LERemoteConnectionParameterRequestNegativeReplyCommandView::
          SizeInBytes() -
      emboss::CommandHeaderView::SizeInBytes());
  neg_reply_writer.connection_handle().Write(0x0001);
  neg_reply_writer.reason().Write(
      emboss::StatusCode::UNACCEPTABLE_CONNECTION_PARAMETERS);
  EXPECT_TRUE(neg_reply_writer.Ok());
}

template <typename WriterT>
void VerifyLEConnectionCompleteErrorAllowsUnusedFields() {
  std::array<uint8_t, WriterT::SizeInBytes()> buffer{};
  WriterT writer(buffer.data(), buffer.size());

  // Non-SUCCESS error event with all-zero unused fields passes Ok().
  writer.status().Write(
      emboss::StatusCode::CONNECTION_FAILED_TO_BE_ESTABLISHED);
  EXPECT_TRUE(writer.Ok());

  // Non-SUCCESS error event with out-of-range unused fields passes Ok().
  writer.connection_handle().Write(0xFFFF);
  writer.connection_interval().Write(0xFFFF);
  writer.peripheral_latency().Write(0xFFFF);
  writer.supervision_timeout().Write(0xFFFF);
  EXPECT_TRUE(writer.Ok());
}

TEST(EmbossTest, LEConnectionCompleteErrorAllowsUnusedFields) {
  VerifyLEConnectionCompleteErrorAllowsUnusedFields<
      emboss::LEConnectionCompleteSubeventWriter>();
  VerifyLEConnectionCompleteErrorAllowsUnusedFields<
      emboss::LEEnhancedConnectionCompleteSubeventV1Writer>();
  VerifyLEConnectionCompleteErrorAllowsUnusedFields<
      emboss::LEEnhancedConnectionCompleteSubeventV2Writer>();
}

// Verifies a Command Complete event passes `Ok()` on `SUCCESS` once `set_valid`
// writes in-range return parameters, fails `Ok()` once `set_invalid` writes
// out-of-range parameters, and passes `Ok()` again when the status is an error.
template <typename WriterT, typename SetValidFn, typename SetInvalidFn>
void VerifyCommandCompleteErrorAllowsOutOfRange(SetValidFn set_valid,
                                                SetInvalidFn set_invalid) {
  std::array<uint8_t, WriterT::SizeInBytes()> buf{};
  WriterT writer(buf.data(), buf.size());
  writer.status().Write(emboss::StatusCode::SUCCESS);
  set_valid(writer);
  EXPECT_TRUE(writer.Ok());

  set_invalid(writer);
  EXPECT_FALSE(writer.Ok());

  writer.status().Write(emboss::StatusCode::UNSPECIFIED_ERROR);
  EXPECT_TRUE(writer.Ok());
}

// Same as above, for Command Complete events whose zero-initialized return
// parameters are already valid on `SUCCESS`, so no `set_valid` step is needed.
template <typename WriterT, typename SetInvalidFn>
void VerifyCommandCompleteErrorAllowsOutOfRange(SetInvalidFn set_invalid) {
  VerifyCommandCompleteErrorAllowsOutOfRange<WriterT>([](auto&) {},
                                                      set_invalid);
}

// Verifies BR/EDR Command Complete events enforce return-parameter ranges on
// `SUCCESS` while still passing `Ok()` on error status.
TEST(EmbossTest, BrEdrCommandCompleteErrorAllowsOutOfRangeFields) {
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::WriteLinkPolicySettingsCommandCompleteEventWriter>(
      [](auto& w) { w.connection_handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::WriteAutomaticFlushTimeoutCommandCompleteEventWriter>(
      [](auto& w) { w.connection_handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::WriteLinkSupervisionTimeoutCommandCompleteEventWriter>(
      [](auto& w) { w.handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::ReadInquiryResponseTransmitPowerLevelCommandCompleteEventWriter>(
      [](auto& w) { w.tx_power().Write(-71); });
}

// Verifies the `WriteLinkPolicySettingsCommand` link policy bits are written
// to the two octets after the connection handle.
TEST(EmbossTest, WriteLinkPolicySettingsCommandBitLayout) {
  std::array<uint8_t, emboss::WriteLinkPolicySettingsCommandView::SizeInBytes()>
      buf{};
  auto writer = emboss::MakeWriteLinkPolicySettingsCommandView(&buf);
  writer.connection_handle().Write(0x0123);
  writer.link_policy_settings().enable_role_switch().Write(true);
  writer.link_policy_settings().enable_sniff_mode().Write(true);
  ASSERT_TRUE(writer.Ok());

  // Header is left zeroed; only the parameters are checked.
  constexpr std::array<uint8_t, 7> kExpected{
      0x00, 0x00, 0x00, 0x23, 0x01, 0x05, 0x00};
  EXPECT_EQ(buf, kExpected);
}

// Command Complete event for HCI_Read_Local_Supported_Codecs [v1] with two
// standard codecs (CVSD, mSBC) and one vendor-specific codec.
// clang-format off
constexpr std::array<uint8_t, 14> kReadLocalSupportedCodecsV1Event{
    0x0E, 0x0C, 0x01, 0x0B, 0x10,  // Command Complete header
    0x00,                          // status
    0x02, 0x02, 0x05,              // standard codecs
    0x01, 0xE0, 0x00, 0x34, 0x12,  // vendor-specific codecs
};
// clang-format on

// Verifies `ReadLocalSupportedCodecsV1CommandCompleteEvent` reads the
// variable-length standard and vendor-specific codec lists at the right
// offsets.
TEST(EmbossTest, ReadLocalSupportedCodecsV1CommandCompleteEvent) {
  auto view = emboss::MakeReadLocalSupportedCodecsV1CommandCompleteEventView(
      kReadLocalSupportedCodecsV1Event.data(),
      kReadLocalSupportedCodecsV1Event.size());
  ASSERT_TRUE(view.Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            kReadLocalSupportedCodecsV1Event.size());
  ASSERT_EQ(view.num_supported_standard_codecs().Read(), 2);
  EXPECT_EQ(view.standard_codec_ids()[0].Read(), emboss::CodingFormat::CVSD);
  EXPECT_EQ(view.standard_codec_ids()[1].Read(), emboss::CodingFormat::MSBC);
  ASSERT_EQ(view.num_supported_vendor_specific_codecs().Read(), 1);
  EXPECT_EQ(view.vendor_specific_codec_ids()[0].company_id().Read(), 0x00E0);
  EXPECT_EQ(
      view.vendor_specific_codec_ids()[0].vendor_defined_codec_id().Read(),
      0x1234);
}

// Verifies `ReadLocalSupportedCodecsV1CommandCompleteEvent` fails `Ok()` when
// the buffer is missing the last octet of the vendor-specific codec list.
TEST(EmbossTest, ReadLocalSupportedCodecsV1CommandCompleteEventTruncated) {
  auto view = emboss::MakeReadLocalSupportedCodecsV1CommandCompleteEventView(
      kReadLocalSupportedCodecsV1Event.data(),
      kReadLocalSupportedCodecsV1Event.size() - 1);
  EXPECT_FALSE(view.Ok());
}

// Verifies `ReadLocalSupportedCodecsV1CommandCompleteEvent` handles empty
// standard and vendor-specific codec lists.
TEST(EmbossTest, ReadLocalSupportedCodecsV1CommandCompleteEventEmptyLists) {
  // clang-format off
  constexpr std::array<uint8_t, 8> kEvent{
      0x0E, 0x06, 0x01, 0x0B, 0x10,  // Command Complete header
      0x00,                          // status
      0x00,                          // standard codecs
      0x00,                          // vendor-specific codecs
  };
  // clang-format on
  auto view = emboss::MakeReadLocalSupportedCodecsV1CommandCompleteEventView(
      kEvent.data(), kEvent.size());
  ASSERT_TRUE(view.Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            kEvent.size());
}

// Verifies `ReadLocalSupportedCodecsV2CommandCompleteEvent` reads each codec
// ID together with the transport bits that follow it.
TEST(EmbossTest, ReadLocalSupportedCodecsV2CommandCompleteEvent) {
  // clang-format off
  constexpr std::array<uint8_t, 17> kEvent{
      0x0E, 0x0F, 0x01, 0x0D, 0x10,  // Command Complete header
      0x00,                          // status
      0x02,                          // number of standard codecs
      0x02, 0x03,                    // CVSD over BR/EDR ACL, SCO and eSCO
      0x06, 0x0C,                    // LC3 over LE CIS and BIS
      0x01,                          // number of vendor-specific codecs
      0xE0, 0x00, 0x34, 0x12, 0x04,  // vendor codec over LE CIS
  };
  // clang-format on
  auto view = emboss::MakeReadLocalSupportedCodecsV2CommandCompleteEventView(
      kEvent.data(), kEvent.size());
  ASSERT_TRUE(view.Ok());
  EXPECT_EQ(static_cast<size_t>(view.IntrinsicSizeInBytes().Read()),
            kEvent.size());

  ASSERT_EQ(view.num_supported_standard_codecs().Read(), 2);
  auto cvsd = view.standard_codecs()[0];
  EXPECT_EQ(cvsd.codec_id().Read(), emboss::CodingFormat::CVSD);
  EXPECT_TRUE(cvsd.transport().br_edr_acl().Read());
  EXPECT_TRUE(cvsd.transport().br_edr_sco_and_esco().Read());
  EXPECT_FALSE(cvsd.transport().le_cis().Read());
  EXPECT_FALSE(cvsd.transport().le_bis().Read());
  auto lc3 = view.standard_codecs()[1];
  EXPECT_EQ(lc3.codec_id().Read(), emboss::CodingFormat::LC3);
  EXPECT_FALSE(lc3.transport().br_edr_acl().Read());
  EXPECT_FALSE(lc3.transport().br_edr_sco_and_esco().Read());
  EXPECT_TRUE(lc3.transport().le_cis().Read());
  EXPECT_TRUE(lc3.transport().le_bis().Read());

  ASSERT_EQ(view.num_supported_vendor_specific_codecs().Read(), 1);
  auto vendor = view.vendor_specific_codecs()[0];
  EXPECT_EQ(vendor.codec_id().company_id().Read(), 0x00E0);
  EXPECT_EQ(vendor.codec_id().vendor_defined_codec_id().Read(), 0x1234);
  EXPECT_FALSE(vendor.transport().br_edr_acl().Read());
  EXPECT_TRUE(vendor.transport().le_cis().Read());
  EXPECT_FALSE(vendor.transport().le_bis().Read());
}

// Verifies the `LESetDefaultPHYCommand` All_PHYs, TX_PHYs, and RX_PHYs bits
// are written to the three octets after the command header.
TEST(EmbossTest, LESetDefaultPHYCommandBitLayout) {
  std::array<uint8_t, emboss::LESetDefaultPHYCommandView::SizeInBytes()> buf{};
  auto writer = emboss::MakeLESetDefaultPHYCommandView(&buf);
  writer.all_phys().no_rx_preference().Write(true);
  writer.tx_phys().le_1m().Write(true);
  writer.tx_phys().le_2m().Write(true);
  writer.tx_phys().le_hdt().Write(true);
  writer.rx_phys().le_coded().Write(true);
  ASSERT_TRUE(writer.Ok());

  // Header is left zeroed; only the parameters are checked.
  constexpr std::array<uint8_t, 6> kExpected{
      0x00, 0x00, 0x00, 0x02, 0x13, 0x04};
  EXPECT_EQ(buf, kExpected);
}

// Verifies `LESetDataLengthCommandV2` places the PHYS octet after the v1
// parameters.
TEST(EmbossTest, LESetDataLengthCommandV2Layout) {
  std::array<uint8_t, emboss::LESetDataLengthCommandV2View::SizeInBytes()>
      buf{};
  auto writer = emboss::MakeLESetDataLengthCommandV2View(&buf);
  writer.connection_handle().Write(0x0123);
  writer.tx_octets().Write(0x00FB);
  writer.tx_time().Write(0x0848);
  writer.phys().Write(emboss::LEDataLengthPHYs::LE_HDT_PHY);
  ASSERT_TRUE(writer.Ok());

  // Header is left zeroed; only the parameters are checked.
  constexpr std::array<uint8_t, 10> kExpected{
      0x00, 0x00, 0x00, 0x23, 0x01, 0xFB, 0x00, 0x48, 0x08, 0x01};
  EXPECT_EQ(buf, kExpected);
}

// Writes `LESetDefaultSubrateCommand` parameters that satisfy every
// cross-parameter constraint into `writer`.
template <typename WriterT>
void WriteValidLESetDefaultSubrate(WriterT& writer) {
  writer.subrate_min().Write(2);
  writer.subrate_max().Write(4);
  writer.max_latency().Write(5);
  writer.continuation_number().Write(1);
  writer.supervision_timeout().Write(0x00C8);
}

// Verifies `LESetDefaultSubrateCommand` requires `subrate_max` to be at least
// `subrate_min`.
TEST(EmbossTest, LESetDefaultSubrateCommandRequiresMaxAtLeastMin) {
  std::array<uint8_t, emboss::LESetDefaultSubrateCommandView::SizeInBytes()>
      buf{};
  auto writer = emboss::MakeLESetDefaultSubrateCommandView(&buf);
  WriteValidLESetDefaultSubrate(writer);
  writer.subrate_min().Write(4);
  EXPECT_TRUE(writer.Ok());
  writer.subrate_min().Write(5);
  EXPECT_FALSE(writer.Ok());
}

// Verifies `LESetDefaultSubrateCommand` requires `continuation_number` to be
// less than `subrate_max`.
TEST(EmbossTest, LESetDefaultSubrateCommandRequiresContinuationBelowMax) {
  std::array<uint8_t, emboss::LESetDefaultSubrateCommandView::SizeInBytes()>
      buf{};
  auto writer = emboss::MakeLESetDefaultSubrateCommandView(&buf);
  WriteValidLESetDefaultSubrate(writer);
  writer.continuation_number().Write(3);
  EXPECT_TRUE(writer.Ok());
  writer.continuation_number().Write(4);
  EXPECT_FALSE(writer.Ok());
}

// Verifies `LESetDefaultSubrateCommand` requires
// `subrate_max * (max_latency + 1)` to be at most 500.
TEST(EmbossTest, LESetDefaultSubrateCommandRequiresLatencyBudget) {
  std::array<uint8_t, emboss::LESetDefaultSubrateCommandView::SizeInBytes()>
      buf{};
  auto writer = emboss::MakeLESetDefaultSubrateCommandView(&buf);
  WriteValidLESetDefaultSubrate(writer);
  writer.subrate_max().Write(3);
  writer.max_latency().Write(165);  // 3 * 166 == 498
  EXPECT_TRUE(writer.Ok());
  writer.max_latency().Write(166);  // 3 * 167 == 501
  EXPECT_FALSE(writer.Ok());
}

// Verifies LE Command Complete events enforce return-parameter ranges on
// `SUCCESS` while still passing `Ok()` on error status.
TEST(EmbossTest, LECommandCompleteErrorAllowsOutOfRangeFields) {
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadFilterAcceptListSizeCommandCompleteEventWriter>(
      [](auto& w) { w.filter_accept_list_size().Write(1); },
      [](auto& w) { w.filter_accept_list_size().Write(0); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LELongTermKeyRequestNegativeReplyCommandCompleteEventWriter>(
      [](auto& w) { w.connection_handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LESetDataLengthV1CommandCompleteEventWriter>(
      [](auto& w) { w.connection_handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LESetDataLengthV2CommandCompleteEventWriter>(
      [](auto& w) { w.connection_handle().Write(0x0F00); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadSuggestedDefaultDataLengthV1CommandCompleteEventWriter>(
      [](auto& w) {
        w.suggested_max_tx_octets().Write(0x001B);
        w.suggested_max_tx_time().Write(0x0109);
      },
      [](auto& w) { w.suggested_max_tx_octets().Write(0); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadSuggestedDefaultDataLengthV2CommandCompleteEventWriter>(
      [](auto& w) {
        w.suggested_max_tx_octets().Write(0x001B);
        w.suggested_max_tx_time().Write(0x0109);
      },
      [](auto& w) { w.suggested_max_tx_octets().Write(0); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadMaximumDataLengthV1CommandCompleteEventWriter>(
      [](auto& w) {
        w.supported_max_tx_octets().Write(0x001B);
        w.supported_max_tx_time().Write(0x0109);
        w.supported_max_rx_octets().Write(0x001B);
        w.supported_max_rx_time().Write(0x0109);
      },
      [](auto& w) { w.supported_max_tx_octets().Write(0); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadPeriodicAdvertiserListSizeCommandCompleteEventWriter>(
      [](auto& w) { w.periodic_advertiser_list_size().Write(1); },
      [](auto& w) { w.periodic_advertiser_list_size().Write(0); });
  VerifyCommandCompleteErrorAllowsOutOfRange<
      emboss::LEReadAllLocalSupportedFeaturesCommandCompleteEventWriter>(
      [](auto& w) { w.max_page().Write(0x0B); });
}

}  // namespace
}  // namespace pw::bluetooth

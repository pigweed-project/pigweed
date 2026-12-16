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

#include "pw_bluetooth_sapphire/internal/host/testing/fake_l2cap.h"

#include <pw_bytes/endian.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "pw_bluetooth_sapphire/internal/host/common/packet_view.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_unit_test/framework.h"

namespace bt::testing {
namespace {

// Arbitrary distinct connection handles for testing per-link channel state.
constexpr hci_spec::ConnectionHandle kConnectionHandle = 0x0001;
constexpr hci_spec::ConnectionHandle kSecondConnectionHandle = 0x0002;

// Distinct dynamic channel IDs within the valid dynamic range (0x0040..0xFFFF)
// so tests distinguish local_cid from remote_cid.
constexpr l2cap::ChannelId kLocalCid = l2cap::kFirstDynamicChannelId;
constexpr l2cap::ChannelId kSecondLocalCid = l2cap::kFirstDynamicChannelId + 1;
constexpr l2cap::ChannelId kRemoteCid = 0x0050;
constexpr l2cap::ChannelId kSecondRemoteCid = 0x0051;

// Arbitrary 1-byte SDU payload ('#') used across packet routing tests.
constexpr uint8_t kSamplePayloadByte = 0x23;

DynamicByteBuffer CreateBFrame(l2cap::ChannelId cid,
                               const ByteBuffer& payload) {
  DynamicByteBuffer buffer(sizeof(l2cap::BasicHeader) + payload.size());
  MutablePacketView<l2cap::BasicHeader> bframe(&buffer, payload.size());
  bframe.mutable_header()->length = pw::bytes::ConvertOrderTo(
      cpp20::endian::little, static_cast<uint16_t>(payload.size()));
  bframe.mutable_header()->channel_id =
      pw::bytes::ConvertOrderTo(cpp20::endian::little, cid);
  bframe.mutable_payload_data().Write(payload);
  return buffer;
}

class FakeL2capTest : public ::testing::Test {
 public:
  FakeL2capTest() = default;
  ~FakeL2capTest() override = default;

  void SetUp() override {
    auto send_cb = [this](hci_spec::ConnectionHandle handle,
                          l2cap::ChannelId cid,
                          const ByteBuffer& buffer) {
      if (send_frame_callback_) {
        send_frame_callback_(handle, cid, buffer);
      }
    };
    fake_l2cap_ = std::make_unique<FakeL2cap>(std::move(send_cb));
  }

 protected:
  void set_send_frame_callback(FakeL2cap::SendFrameCallback cb) {
    send_frame_callback_ = std::move(cb);
  }
  FakeL2cap& fake_l2cap() { return *fake_l2cap_; }

 private:
  FakeL2cap::SendFrameCallback send_frame_callback_;
  std::unique_ptr<FakeL2cap> fake_l2cap_;
  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(FakeL2capTest);
};

TEST_F(FakeL2capTest, RegisterHandler) {
  size_t n_pdus = 0;
  const StaticByteBuffer kExpectedPayload(kSamplePayloadByte);
  auto cb = [&](hci_spec::ConnectionHandle handle, const ByteBuffer& buffer) {
    ++n_pdus;
    EXPECT_EQ(kConnectionHandle, handle);
    EXPECT_TRUE(ContainersEqual(kExpectedPayload, buffer));
  };

  fake_l2cap().RegisterHandler(l2cap::kSignalingChannelId, cb);
  DynamicByteBuffer sample_packet =
      CreateBFrame(l2cap::kSignalingChannelId, kExpectedPayload);
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(1u, n_pdus);
}

TEST_F(FakeL2capTest, OverwriteFixedChannelHandler) {
  size_t first_handler_calls = 0;
  size_t second_handler_calls = 0;
  fake_l2cap().RegisterHandler(
      l2cap::kSignalingChannelId,
      [&](hci_spec::ConnectionHandle, const ByteBuffer&) {
        ++first_handler_calls;
      });
  fake_l2cap().RegisterHandler(
      l2cap::kSignalingChannelId,
      [&](hci_spec::ConnectionHandle, const ByteBuffer&) {
        ++second_handler_calls;
      });

  DynamicByteBuffer sample_packet = CreateBFrame(
      l2cap::kSignalingChannelId, StaticByteBuffer(kSamplePayloadByte));
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(0u, first_handler_calls);
  EXPECT_EQ(1u, second_handler_calls);
}

TEST_F(FakeL2capTest, RegisterHandlerRejectsDynamicChannelId) {
  EXPECT_DEATH_IF_SUPPORTED(
      fake_l2cap().RegisterHandler(
          l2cap::kFirstDynamicChannelId,
          [](hci_spec::ConnectionHandle, const ByteBuffer&) {}),
      ".*");
}

TEST_F(FakeL2capTest, CallHandlerMultipleTimes) {
  size_t n_pdus = 0;
  const StaticByteBuffer kExpectedPayload(kSamplePayloadByte);
  auto cb = [&](hci_spec::ConnectionHandle, const ByteBuffer& buffer) {
    ++n_pdus;
    EXPECT_TRUE(ContainersEqual(kExpectedPayload, buffer));
  };

  fake_l2cap().RegisterHandler(l2cap::kSignalingChannelId, cb);
  DynamicByteBuffer sample_packet =
      CreateBFrame(l2cap::kSignalingChannelId, kExpectedPayload);
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(1u, n_pdus);
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(2u, n_pdus);
}

TEST_F(FakeL2capTest, CustomUnexpectedPacketHandler) {
  size_t n_pdus = 0;
  DynamicByteBuffer expected_pdu;
  auto unexpected_cb = [&](hci_spec::ConnectionHandle handle,
                           const ByteBuffer& buffer) {
    ++n_pdus;
    EXPECT_EQ(kConnectionHandle, handle);
    EXPECT_TRUE(ContainersEqual(expected_pdu, buffer));
  };
  auto send_cb =
      [](hci_spec::ConnectionHandle, l2cap::ChannelId, const ByteBuffer&) {};
  FakeL2cap fake_l2cap_custom_handler(
      send_cb, unexpected_cb, l2cap::kLastACLDynamicChannelId);

  // Unregistered fixed channel routes intact PDU to unexpected_cb.
  expected_pdu = CreateBFrame(l2cap::kSignalingChannelId,
                              StaticByteBuffer(kSamplePayloadByte));
  fake_l2cap_custom_handler.HandlePdu(kConnectionHandle, expected_pdu);
  EXPECT_EQ(1u, n_pdus);

  // Unregistered dynamic channel also routes intact PDU to unexpected_cb.
  expected_pdu = CreateBFrame(kLocalCid, StaticByteBuffer(kSamplePayloadByte));
  fake_l2cap_custom_handler.HandlePdu(kConnectionHandle, expected_pdu);
  EXPECT_EQ(2u, n_pdus);
}

TEST_F(FakeL2capTest, DefaultUnexpectedPacketHandler) {
  size_t n_pdus = 0;
  auto cb = [&](hci_spec::ConnectionHandle, const ByteBuffer&) { ++n_pdus; };
  fake_l2cap().RegisterHandler(l2cap::kConnectionlessChannelId, cb);
  DynamicByteBuffer sample_packet = CreateBFrame(
      l2cap::kSignalingChannelId, StaticByteBuffer(kSamplePayloadByte));
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);

  // As the ChannelIds of the registered handler and the received packet are
  // different, cb should not be called and n_pdus should still be 0 as the
  // default packet handler ignores unroutable packets.
  EXPECT_EQ(0u, n_pdus);
}

TEST_F(FakeL2capTest, HandlePduDropsMalformedPackets) {
  size_t handled_pdus = 0;
  size_t unexpected_pdus = 0;
  FakeL2cap custom_l2cap(
      [](hci_spec::ConnectionHandle, l2cap::ChannelId, const ByteBuffer&) {},
      [&](hci_spec::ConnectionHandle, const ByteBuffer&) {
        ++unexpected_pdus;
      });
  custom_l2cap.RegisterHandler(
      l2cap::kSignalingChannelId,
      [&](hci_spec::ConnectionHandle, const ByteBuffer&) { ++handled_pdus; });

  // Packet smaller than sizeof(l2cap::BasicHeader) (4 bytes).
  const StaticByteBuffer kTooShortPacket(0x01, 0x00, 0x01);
  custom_l2cap.HandlePdu(kConnectionHandle, kTooShortPacket);

  // Packet whose BasicHeader length (2 bytes) exceeds remaining payload (1
  // byte).
  const StaticByteBuffer kTruncatedPayloadPacket(
      0x02,
      0x00,
      LowerBits(l2cap::kSignalingChannelId),
      UpperBits(l2cap::kSignalingChannelId),
      kSamplePayloadByte);
  custom_l2cap.HandlePdu(kConnectionHandle, kTruncatedPayloadPacket);

  // Packet whose BasicHeader length (1 byte) is smaller than remaining payload
  // (2 bytes).
  const StaticByteBuffer kTrailingBytesPacket(
      0x01,
      0x00,
      LowerBits(l2cap::kSignalingChannelId),
      UpperBits(l2cap::kSignalingChannelId),
      kSamplePayloadByte,
      kSamplePayloadByte);
  custom_l2cap.HandlePdu(kConnectionHandle, kTrailingBytesPacket);

  EXPECT_EQ(0u, handled_pdus);
  EXPECT_EQ(0u, unexpected_pdus);
}

TEST_F(FakeL2capTest, PreconditionChecksRejectInvalidArguments) {
  auto noop_send =
      [](hci_spec::ConnectionHandle, l2cap::ChannelId, const ByteBuffer&) {};
  auto noop_unexpected = [](hci_spec::ConnectionHandle, const ByteBuffer&) {};
  EXPECT_DEATH_IF_SUPPORTED(FakeL2cap(nullptr), ".*");
  EXPECT_DEATH_IF_SUPPORTED(FakeL2cap(noop_send, nullptr), ".*");
  EXPECT_DEATH_IF_SUPPORTED(
      FakeL2cap(noop_send, noop_unexpected, l2cap::kSignalingChannelId), ".*");
  EXPECT_DEATH_IF_SUPPORTED(
      fake_l2cap().RegisterHandler(
          l2cap::kInvalidChannelId,
          [](hci_spec::ConnectionHandle, const ByteBuffer&) {}),
      ".*");
  EXPECT_DEATH_IF_SUPPORTED(
      fake_l2cap().RegisterHandler(l2cap::kSignalingChannelId, nullptr), ".*");
  EXPECT_DEATH_IF_SUPPORTED(fake_l2cap().RegisterService(l2cap::kSDP, nullptr),
                            ".*");
}

TEST_F(FakeL2capTest, ServiceRegistrationAndOverwrite) {
  EXPECT_FALSE(fake_l2cap().ServiceRegisteredForPsm(l2cap::kSDP));
  EXPECT_FALSE(fake_l2cap().ServiceRegisteredForPsm(l2cap::kAVDTP));

  size_t first_service_calls = 0;
  size_t second_service_calls = 0;
  fake_l2cap().RegisterService(
      l2cap::kSDP, [&](FakeDynamicChannel::WeakPtr) { ++first_service_calls; });
  EXPECT_TRUE(fake_l2cap().ServiceRegisteredForPsm(l2cap::kSDP));
  EXPECT_FALSE(fake_l2cap().ServiceRegisteredForPsm(l2cap::kAVDTP));

  // Overwriting the same PSM replaces the previous callback.
  fake_l2cap().RegisterService(l2cap::kSDP, [&](FakeDynamicChannel::WeakPtr) {
    ++second_service_calls;
  });
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(channel.is_alive());
  channel->set_opened();
  EXPECT_TRUE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));
  EXPECT_EQ(0u, first_service_calls);
  EXPECT_EQ(1u, second_service_calls);
}

TEST_F(FakeL2capTest, RegisterAndFindDynamicChannels) {
  // Cannot register a dynamic channel before its PSM has a registered service.
  EXPECT_FALSE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid)
                   .is_alive());

  fake_l2cap().RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});

  // Fixed channel IDs are invalid for dynamic channel registration.
  EXPECT_DEATH_IF_SUPPORTED(
      fake_l2cap().RegisterDynamicChannel(kConnectionHandle,
                                          l2cap::kSDP,
                                          l2cap::kSignalingChannelId,
                                          kRemoteCid),
      ".*");

  // Register first dynamic channel on kConnectionHandle.
  EXPECT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto first_by_local =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(first_by_local.is_alive());
  EXPECT_EQ(kConnectionHandle, first_by_local->handle());
  EXPECT_EQ(l2cap::kSDP, first_by_local->psm());
  EXPECT_EQ(kLocalCid, first_by_local->local_cid());
  EXPECT_EQ(kRemoteCid, first_by_local->remote_cid());
  EXPECT_FALSE(first_by_local->opened());

  auto first_by_remote =
      fake_l2cap().FindDynamicChannelByRemoteId(kConnectionHandle, kRemoteCid);
  ASSERT_TRUE(first_by_remote.is_alive());
  EXPECT_EQ(&first_by_local.get(), &first_by_remote.get());

  // Duplicate local_cid on the same connection is rejected without replacing
  // the existing channel.
  EXPECT_FALSE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kSecondRemoteCid));
  EXPECT_TRUE(first_by_local.is_alive());
  EXPECT_EQ(kRemoteCid, first_by_local->remote_cid());

  // A second distinct local_cid on the same connection succeeds.
  EXPECT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kSecondLocalCid, kSecondRemoteCid));
  auto second_by_local = fake_l2cap().FindDynamicChannelByLocalId(
      kConnectionHandle, kSecondLocalCid);
  ASSERT_TRUE(second_by_local.is_alive());
  EXPECT_EQ(kSecondRemoteCid, second_by_local->remote_cid());
  auto second_by_remote = fake_l2cap().FindDynamicChannelByRemoteId(
      kConnectionHandle, kSecondRemoteCid);
  ASSERT_TRUE(second_by_remote.is_alive());
  EXPECT_EQ(&second_by_local.get(), &second_by_remote.get());

  // Reusing kLocalCid on a different connection handle succeeds independently.
  EXPECT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kSecondConnectionHandle, l2cap::kSDP, kLocalCid, kSecondRemoteCid));
  auto other_conn_channel = fake_l2cap().FindDynamicChannelByLocalId(
      kSecondConnectionHandle, kLocalCid);
  ASSERT_TRUE(other_conn_channel.is_alive());
  EXPECT_NE(&first_by_local.get(), &other_conn_channel.get());

  // Lookups for unregistered connection handles or channel IDs return empty.
  constexpr hci_spec::ConnectionHandle kUnknownHandle = 0x00FF;
  constexpr l2cap::ChannelId kUnknownCid = 0x0099;
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByLocalId(kUnknownHandle, kLocalCid)
                   .is_alive());
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByLocalId(kConnectionHandle, kUnknownCid)
                   .is_alive());
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByRemoteId(kUnknownHandle, kRemoteCid)
                   .is_alive());
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByRemoteId(kConnectionHandle, kUnknownCid)
                   .is_alive());
}

TEST_F(FakeL2capTest, FindAvailableDynamicChannelIdAndBounds) {
  FakeL2cap bounded_l2cap(
      [](hci_spec::ConnectionHandle, l2cap::ChannelId, const ByteBuffer&) {},
      [](hci_spec::ConnectionHandle, const ByteBuffer&) {},
      kSecondLocalCid);
  bounded_l2cap.RegisterService(l2cap::kSDP,
                                [](FakeDynamicChannel::WeakPtr) {});

  // Rejects local_cid above largest_channel_id.
  constexpr l2cap::ChannelId kOutOfRangeCid = kSecondLocalCid + 1;
  EXPECT_FALSE(bounded_l2cap.RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kOutOfRangeCid, kRemoteCid));

  EXPECT_EQ(kLocalCid,
            bounded_l2cap.FindAvailableDynamicChannelId(kConnectionHandle));
  ASSERT_TRUE(bounded_l2cap.RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));

  EXPECT_EQ(kSecondLocalCid,
            bounded_l2cap.FindAvailableDynamicChannelId(kConnectionHandle));
  // Independent connection still starts at kFirstDynamicChannelId.
  EXPECT_EQ(
      kLocalCid,
      bounded_l2cap.FindAvailableDynamicChannelId(kSecondConnectionHandle));

  ASSERT_TRUE(bounded_l2cap.RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kSecondLocalCid, kSecondRemoteCid));
  EXPECT_EQ(l2cap::kInvalidChannelId,
            bounded_l2cap.FindAvailableDynamicChannelId(kConnectionHandle));
}

TEST_F(FakeL2capTest, ExhaustMaxAclDynamicChannelIdsDoesNotOverflow) {
  fake_l2cap().RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});
  for (uint32_t id = l2cap::kFirstDynamicChannelId;
       id <= l2cap::kLastACLDynamicChannelId;
       ++id) {
    auto cid = static_cast<l2cap::ChannelId>(id);
    ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
        kConnectionHandle, l2cap::kSDP, cid, cid));
  }
  EXPECT_EQ(l2cap::kInvalidChannelId,
            fake_l2cap().FindAvailableDynamicChannelId(kConnectionHandle));
}

TEST_F(FakeL2capTest, DeleteDynamicChannelByLocalId) {
  fake_l2cap().RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(channel.is_alive());
  channel->set_opened();

  // Deleting an unknown connection handle or unknown channel ID leaves the
  // registered channel intact.
  fake_l2cap().DeleteDynamicChannelByLocalId(kSecondConnectionHandle,
                                             kLocalCid);
  fake_l2cap().DeleteDynamicChannelByLocalId(kConnectionHandle,
                                             kSecondLocalCid);
  EXPECT_TRUE(channel.is_alive());

  bool deleted_cb_called = false;
  channel->set_channel_deleted_callback([&]() {
    deleted_cb_called = true;
    EXPECT_FALSE(channel->opened());
    EXPECT_FALSE(fake_l2cap()
                     .FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid)
                     .is_alive());
    EXPECT_EQ(kLocalCid,
              fake_l2cap().FindAvailableDynamicChannelId(kConnectionHandle));
  });

  fake_l2cap().DeleteDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  EXPECT_TRUE(deleted_cb_called);
  EXPECT_FALSE(channel.is_alive());
  EXPECT_FALSE(fake_l2cap()
                   .FindDynamicChannelByRemoteId(kConnectionHandle, kRemoteCid)
                   .is_alive());
  EXPECT_EQ(kLocalCid,
            fake_l2cap().FindAvailableDynamicChannelId(kConnectionHandle));
}

TEST_F(FakeL2capTest, DeleteDynamicChannelsForConnection) {
  fake_l2cap().RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kSecondLocalCid, kSecondRemoteCid));
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kSecondConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));

  auto ch1 =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  auto ch2 = fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle,
                                                      kSecondLocalCid);
  auto other = fake_l2cap().FindDynamicChannelByLocalId(kSecondConnectionHandle,
                                                        kLocalCid);
  ASSERT_TRUE(ch1.is_alive());
  ASSERT_TRUE(ch2.is_alive());
  ASSERT_TRUE(other.is_alive());
  ch1->set_opened();
  ch2->set_opened();
  other->set_opened();

  size_t deleted_callbacks = 0;
  ch1->set_channel_deleted_callback([&]() {
    ++deleted_callbacks;
    EXPECT_FALSE(ch1->opened());
    EXPECT_FALSE(fake_l2cap()
                     .FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid)
                     .is_alive());
  });
  ch2->set_channel_deleted_callback([&]() {
    ++deleted_callbacks;
    EXPECT_FALSE(ch2->opened());
  });

  // Deleting an unknown handle is a safe no-op.
  fake_l2cap().DeleteDynamicChannelsForConnection(0x00FF);
  EXPECT_EQ(0u, deleted_callbacks);

  fake_l2cap().DeleteDynamicChannelsForConnection(kConnectionHandle);
  EXPECT_EQ(2u, deleted_callbacks);
  EXPECT_FALSE(ch1.is_alive());
  EXPECT_FALSE(ch2.is_alive());
  EXPECT_EQ(kLocalCid,
            fake_l2cap().FindAvailableDynamicChannelId(kConnectionHandle));

  // Channels on unrelated connections remain open.
  EXPECT_TRUE(other.is_alive());
  EXPECT_TRUE(other->opened());
}

TEST_F(FakeL2capTest, DefaultSendPacketOnCustomChannel) {
  hci_spec::ConnectionHandle sent_handle = 0;
  l2cap::ChannelId sent_cid = l2cap::kInvalidChannelId;
  std::unique_ptr<ByteBuffer> received_packet;
  auto send_cb = [&](hci_spec::ConnectionHandle handle,
                     l2cap::ChannelId cid,
                     const ByteBuffer& buffer) {
    sent_handle = handle;
    sent_cid = cid;
    received_packet = std::make_unique<DynamicByteBuffer>(buffer);
  };
  set_send_frame_callback(send_cb);

  // Configure the FakeService to use FakeL2cap's SendFrameCallback.
  auto channel_cb = [](FakeDynamicChannel::WeakPtr channel) {
    auto handle_sdu = [channel](const ByteBuffer& request) {
      if (channel.is_alive()) {
        channel->send_packet_callback()(request);
      }
    };
    channel->set_packet_handler_callback(handle_sdu);
  };
  fake_l2cap().RegisterService(l2cap::kSDP, channel_cb);

  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(channel.is_alive());
  channel->set_opened();
  ASSERT_TRUE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));

  // Inbound frame addressed to kLocalCid triggers an outbound frame addressed
  // to the peer's endpoint (kRemoteCid).
  const StaticByteBuffer kExpectedPayload(kSamplePayloadByte);
  DynamicByteBuffer sample_packet = CreateBFrame(kLocalCid, kExpectedPayload);
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  ASSERT_NE(nullptr, received_packet);
  EXPECT_EQ(kConnectionHandle, sent_handle);
  EXPECT_EQ(kRemoteCid, sent_cid);
  EXPECT_TRUE(ContainersEqual(kExpectedPayload, *received_packet));
}

TEST_F(FakeL2capTest, RegisterDynamicChannelWithPsmEdgeCases) {
  // Unknown connection or channel returns false.
  EXPECT_FALSE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));

  bool custom_send_called = false;
  fake_l2cap().RegisterService(
      l2cap::kSDP, [&](FakeDynamicChannel::WeakPtr channel) {
        channel->set_send_packet_callback(
            [&](const ByteBuffer&) { custom_send_called = true; });
        channel->set_packet_handler_callback([channel](const ByteBuffer& sdu) {
          if (channel.is_alive()) {
            channel->send_packet_callback()(sdu);
          }
        });
      });

  size_t default_send_calls = 0;
  set_send_frame_callback([&](hci_spec::ConnectionHandle,
                              l2cap::ChannelId,
                              const ByteBuffer&) { ++default_send_calls; });

  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(channel.is_alive());

  // Channel must be open before registering with the PSM service.
  EXPECT_DEATH_IF_SUPPORTED(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid),
      ".*");

  channel->set_opened();
  ASSERT_TRUE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));

  // Service-provided send_packet_callback is preserved instead of overwritten.
  DynamicByteBuffer sample_packet =
      CreateBFrame(kLocalCid, StaticByteBuffer(kSamplePayloadByte));
  fake_l2cap().HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_TRUE(custom_send_called);
  EXPECT_EQ(0u, default_send_calls);
}

TEST_F(FakeL2capTest, DynamicChannelPduBeforeOpenRoutesToUnexpectedHandler) {
  size_t unexpected_pdus = 0;
  size_t handled_pdus = 0;
  FakeL2cap custom_l2cap(
      [](hci_spec::ConnectionHandle, l2cap::ChannelId, const ByteBuffer&) {},
      [&](hci_spec::ConnectionHandle, const ByteBuffer&) {
        ++unexpected_pdus;
      });
  custom_l2cap.RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});
  ASSERT_TRUE(custom_l2cap.RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));

  auto channel =
      custom_l2cap.FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(channel.is_alive());

  DynamicByteBuffer sample_packet =
      CreateBFrame(kLocalCid, StaticByteBuffer(kSamplePayloadByte));

  // Open channel with no packet_handler_callback routes to unexpected_cb
  // rather than invoking an empty callback.
  channel->set_opened();
  custom_l2cap.HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(1u, unexpected_pdus);

  // Closed channel with a packet_handler_callback still routes to
  // unexpected_cb without invoking the handler.
  channel->set_closed();
  channel->set_packet_handler_callback(
      [&](const ByteBuffer&) { ++handled_pdus; });
  custom_l2cap.HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(0u, handled_pdus);
  EXPECT_EQ(2u, unexpected_pdus);

  // Once opened, the same packet_handler_callback receives the SDU.
  channel->set_opened();
  custom_l2cap.HandlePdu(kConnectionHandle, sample_packet);
  EXPECT_EQ(1u, handled_pdus);
  EXPECT_EQ(2u, unexpected_pdus);
}

TEST_F(FakeL2capTest, ChannelDeletedDuringPsmRegistrationAndSendAfterDelete) {
  size_t sent_frames = 0;
  set_send_frame_callback([&](hci_spec::ConnectionHandle handle,
                              l2cap::ChannelId cid,
                              const ByteBuffer& buffer) {
    ++sent_frames;
    EXPECT_EQ(kConnectionHandle, handle);
    EXPECT_EQ(kRemoteCid, cid);
    EXPECT_TRUE(ContainersEqual(StaticByteBuffer(kSamplePayloadByte), buffer));
  });
  fake_l2cap().send_frame_callback()(
      kConnectionHandle, kRemoteCid, StaticByteBuffer(kSamplePayloadByte));
  EXPECT_EQ(1u, sent_frames);

  // Service callback that deletes the channel during registration causes
  // RegisterDynamicChannelWithPsm to return false safely.
  fake_l2cap().RegisterService(l2cap::kAVDTP,
                               [this](FakeDynamicChannel::WeakPtr chan) {
                                 fake_l2cap().DeleteDynamicChannelByLocalId(
                                     chan->handle(), chan->local_cid());
                               });
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kAVDTP, kLocalCid, kRemoteCid));
  auto avdtp_channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(avdtp_channel.is_alive());
  avdtp_channel->set_opened();
  EXPECT_FALSE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));
  EXPECT_FALSE(avdtp_channel.is_alive());

  // Invoking a retained default send_packet_callback after set_closed(), inside
  // ChannelDeletedCallback, or after channel deletion is a safe no-op.
  fake_l2cap().RegisterService(l2cap::kSDP, [](FakeDynamicChannel::WeakPtr) {});
  ASSERT_TRUE(fake_l2cap().RegisterDynamicChannel(
      kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
  auto sdp_channel =
      fake_l2cap().FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_TRUE(sdp_channel.is_alive());
  sdp_channel->set_opened();
  ASSERT_TRUE(
      fake_l2cap().RegisterDynamicChannelWithPsm(kConnectionHandle, kLocalCid));

  FakeDynamicChannel::SendPacketCallback saved_send_cb =
      std::move(sdp_channel->send_packet_callback());
  sdp_channel->set_closed();
  saved_send_cb(StaticByteBuffer(kSamplePayloadByte));
  EXPECT_EQ(1u, sent_frames);

  sdp_channel->set_opened();
  sdp_channel->set_channel_deleted_callback(
      [&]() { saved_send_cb(StaticByteBuffer(kSamplePayloadByte)); });
  fake_l2cap().DeleteDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
  ASSERT_FALSE(sdp_channel.is_alive());
  saved_send_cb(StaticByteBuffer(kSamplePayloadByte));
  EXPECT_EQ(1u, sent_frames);
}

TEST_F(FakeL2capTest, DestructorClosesAndDetachesDynamicChannels) {
  size_t sent_frames = 0;
  bool deleted_cb_called = false;
  FakeDynamicChannel::WeakPtr channel;
  {
    FakeL2cap local_l2cap([&](hci_spec::ConnectionHandle,
                              l2cap::ChannelId,
                              const ByteBuffer&) { ++sent_frames; });
    local_l2cap.RegisterService(l2cap::kSDP,
                                [](FakeDynamicChannel::WeakPtr) {});
    ASSERT_TRUE(local_l2cap.RegisterDynamicChannel(
        kConnectionHandle, l2cap::kSDP, kLocalCid, kRemoteCid));
    channel =
        local_l2cap.FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid);
    ASSERT_TRUE(channel.is_alive());
    channel->set_opened();
    ASSERT_TRUE(local_l2cap.RegisterDynamicChannelWithPsm(kConnectionHandle,
                                                          kLocalCid));

    channel->set_channel_deleted_callback([&]() {
      deleted_cb_called = true;
      EXPECT_FALSE(channel->opened());
      EXPECT_FALSE(
          local_l2cap.FindDynamicChannelByLocalId(kConnectionHandle, kLocalCid)
              .is_alive());
      EXPECT_EQ(kLocalCid,
                local_l2cap.FindAvailableDynamicChannelId(kConnectionHandle));
      // Default send_packet_callback must not transmit once closed during
      // teardown.
      channel->send_packet_callback()(StaticByteBuffer(kSamplePayloadByte));
    });
  }
  EXPECT_TRUE(deleted_cb_called);
  EXPECT_FALSE(channel.is_alive());
  EXPECT_EQ(0u, sent_frames);
}

}  // namespace
}  // namespace bt::testing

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

#include "pw_bluetooth_sapphire/internal/host/l2cap/logical_link.h"

#include <memory>
#include <optional>

#include "pw_bluetooth_sapphire/fake_lease_provider.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/protocol.h"
#include "pw_bluetooth_sapphire/internal/host/hci/connection.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/channel.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/l2cap_defs.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/logical_link.h"
#include "pw_bluetooth_sapphire/internal/host/l2cap/test_packets.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/mock_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"
#include "pw_bluetooth_sapphire/internal/host/transport/acl_data_channel.h"
#include "pw_bluetooth_sapphire/internal/host/transport/link_type.h"

namespace bt::l2cap::internal {
namespace {
using Conn = hci::Connection;

using TestingBase =
    bt::testing::FakeDispatcherControllerTest<bt::testing::MockController>;

const hci_spec::ConnectionHandle kConnHandle = 0x0001;

class LogicalLinkTest : public TestingBase {
 public:
  LogicalLinkTest() = default;
  ~LogicalLinkTest() override = default;
  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(LogicalLinkTest);

 protected:
  void SetUp() override {
    TestingBase::SetUp();
    InitializeACLDataChannel();

    NewLogicalLink();
  }
  void TearDown() override {
    if (link_) {
      link_->Close();
      link_ = nullptr;
    }

    a2dp_offload_manager_ = nullptr;

    TestingBase::TearDown();
  }
  void NewLogicalLink(
      bt::LinkType type = bt::LinkType::kLE,
      bool random_channel_ids = true,
      LogicalLink::QueryServiceCallback query_service_cb =
          [](bt::LinkType, Psm) { return std::nullopt; }) {
    const size_t kMaxPayload = kDefaultMTU;
    a2dp_offload_manager_ = std::make_unique<A2dpOffloadManager>(
        transport()->command_channel()->GetWeakPtr());
    link_ = std::make_unique<LogicalLink>(
        kConnHandle,
        type,
        pw::bluetooth::emboss::ConnectionRole::CENTRAL,
        kMaxPayload,
        std::move(query_service_cb),
        transport()->acl_data_channel(),
        transport()->command_channel(),
        random_channel_ids,
        *a2dp_offload_manager_,
        dispatcher(),
        lease_provider_);
  }
  void ResetAndCreateNewLogicalLink(
      LinkType type = LinkType::kACL,
      bool random_channel_ids = true,
      LogicalLink::QueryServiceCallback query_service_cb =
          [](bt::LinkType, Psm) { return std::nullopt; }) {
    link()->Close();
    DeleteLink();
    NewLogicalLink(type, random_channel_ids, std::move(query_service_cb));
  }

  LogicalLink* link() const { return link_.get(); }
  void DeleteLink() { link_ = nullptr; }

  // Completes BR/EDR signaling info exchange and opens a single dynamic channel
  // on |kFirstDynamicChannelId| -> |remote_cid|. Must be called on a fresh ACL
  // link created with random_channel_ids = false.
  Channel::WeakPtr OpenFirstBrEdrDynamicChannel(Psm psm, ChannelId remote_cid) {
    transport()->acl_data_channel()->SetDataRxHandler(
        fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

    constexpr ChannelParameters kParams;
    const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
        1, kConnHandle, l2cap::kExtendedFeaturesBitEnhancedRetransmission);
    EXPECT_ACL_PACKET_OUT(test_device(),
                          l2cap::testing::AclExtFeaturesInfoReq(1, kConnHandle),
                          &kExtFeaturesRsp);
    const auto kFixedChannelsRsp =
        l2cap::testing::AclFixedChannelsSupportedInfoRsp(
            2,
            kConnHandle,
            kFixedChannelsSupportedBitSignaling | kFixedChannelsSupportedBitSM);
    EXPECT_ACL_PACKET_OUT(
        test_device(),
        l2cap::testing::AclFixedChannelsSupportedInfoReq(2, kConnHandle),
        &kFixedChannelsRsp);
    RunUntilIdle();

    const auto kConnRsp = l2cap::testing::AclConnectionRsp(
        3, kConnHandle, kFirstDynamicChannelId, remote_cid);
    EXPECT_ACL_PACKET_OUT(test_device(),
                          l2cap::testing::AclConnectionReq(
                              3, kConnHandle, kFirstDynamicChannelId, psm),
                          &kConnRsp);
    const auto kPeerConfigRsp = l2cap::testing::AclConfigRsp(
        4, kConnHandle, kFirstDynamicChannelId, kParams);
    const auto kPeerConfigReq = l2cap::testing::AclConfigReq(
        1, kConnHandle, kFirstDynamicChannelId, kParams);
    EXPECT_ACL_PACKET_OUT(
        test_device(),
        l2cap::testing::AclConfigReq(4, kConnHandle, remote_cid, kParams),
        &kPeerConfigRsp,
        &kPeerConfigReq);
    EXPECT_ACL_PACKET_OUT(
        test_device(),
        l2cap::testing::AclConfigRsp(1, kConnHandle, remote_cid, kParams));

    Channel::WeakPtr dyn_chan;
    link()->OpenChannel(psm, kParams, [&](Channel::WeakPtr chan) {
      dyn_chan = std::move(chan);
    });
    RunUntilIdle();
    return dyn_chan;
  }

 private:
  pw::bluetooth_sapphire::testing::FakeLeaseProvider lease_provider_;
  std::unique_ptr<LogicalLink> link_;
  std::unique_ptr<A2dpOffloadManager> a2dp_offload_manager_;
};

struct QueueAclConnectionRetVal {
  l2cap::CommandId extended_features_id;
  l2cap::CommandId fixed_channels_supported_id;
};

static constexpr l2cap::ExtendedFeatures kExtendedFeatures =
    l2cap::kExtendedFeaturesBitEnhancedRetransmission;

using LogicalLinkDeathTest = LogicalLinkTest;

TEST_F(LogicalLinkDeathTest, DestructedWithoutClosingDies) {
  // Deleting the link without calling `Close` on it should trigger an
  // assertion.
  ASSERT_DEATH_IF_SUPPORTED(DeleteLink(), ".*closed.*");
}

TEST_F(LogicalLinkTest, FixedChannelHasCorrectMtu) {
  Channel::WeakPtr fixed_chan = link()->OpenFixedChannel(kATTChannelId);
  ASSERT_TRUE(fixed_chan.is_alive());
  EXPECT_EQ(kMaxMTU, fixed_chan->max_rx_sdu_size());
  EXPECT_EQ(kMaxMTU, fixed_chan->max_tx_sdu_size());
}

TEST_F(LogicalLinkTest, DropsBroadcastPackets) {
  ResetAndCreateNewLogicalLink();

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle));

  Channel::WeakPtr smp_chan = link()->OpenFixedChannel(kSMPChannelId);
  ASSERT_TRUE(smp_chan.is_alive());

  size_t rx_count = 0;
  bool activated =
      smp_chan->Activate([&](ByteBufferPtr) { rx_count++; }, []() {});
  ASSERT_TRUE(activated);

  StaticByteBuffer group_frame(0x0A,
                               0x00,  // Length (PSM + info = 10)
                               0x07,
                               0x00,  // SMP data channel
                               0xF0,
                               0x0F,  // PSM
                               'S',
                               'a',
                               'p',
                               'p',
                               'h',
                               'i',
                               'r',
                               'e'  // Info Payload
  );
  hci::ACLDataPacketPtr packet = hci::ACLDataPacket::New(
      kConnHandle,
      hci_spec::ACLPacketBoundaryFlag::kCompletePDU,
      hci_spec::ACLBroadcastFlag::kActivePeripheralBroadcast,
      static_cast<uint16_t>(group_frame.size()));
  ASSERT_TRUE(packet);
  packet->mutable_view()->mutable_payload_data().Write(group_frame);

  link()->HandleRxPacket(std::move(packet));

  // Should be dropped.
  EXPECT_EQ(0u, rx_count);
}

// LE links are unsupported, so result should be an error. No command should be
// sent.
TEST_F(LogicalLinkTest, SetBrEdrAutomaticFlushTimeoutFailsForLELink) {
  constexpr std::chrono::milliseconds kTimeout(100);
  ResetAndCreateNewLogicalLink(LinkType::kLE);

  bool cb_called = false;
  link()->SetBrEdrAutomaticFlushTimeout(kTimeout, [&](auto result) {
    cb_called = true;
    ASSERT_TRUE(result.is_error());
    EXPECT_EQ(
        ToResult(
            pw::bluetooth::emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS),
        result.error_value());
  });
  EXPECT_TRUE(cb_called);
}

TEST_F(LogicalLinkTest, SetAutomaticFlushTimeoutSuccess) {
  ResetAndCreateNewLogicalLink();

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle));

  std::optional<hci::Result<>> cb_status;
  auto result_cb = [&](auto status) { cb_status = status; };

  // Test command complete error
  const auto kCommandCompleteError = bt::testing::CommandCompletePacket(
      hci_spec::kWriteAutomaticFlushTimeout,
      pw::bluetooth::emboss::StatusCode::UNKNOWN_CONNECTION_ID);
  EXPECT_CMD_PACKET_OUT(
      test_device(),
      bt::testing::WriteAutomaticFlushTimeoutPacket(link()->handle(), 0),
      &kCommandCompleteError);
  link()->SetBrEdrAutomaticFlushTimeout(
      pw::chrono::SystemClock::duration::max(), result_cb);
  RunUntilIdle();
  ASSERT_TRUE(cb_status.has_value());
  ASSERT_TRUE(cb_status->is_error());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::UNKNOWN_CONNECTION_ID),
            *cb_status);
  cb_status.reset();

  // Test flush timeout = 0 (no command should be sent)
  link()->SetBrEdrAutomaticFlushTimeout(std::chrono::milliseconds(0),
                                        result_cb);
  RunUntilIdle();
  ASSERT_TRUE(cb_status.has_value());
  EXPECT_TRUE(cb_status->is_error());
  EXPECT_EQ(
      ToResult(
          pw::bluetooth::emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS),
      *cb_status);

  // Test infinite flush timeout (flush timeout of 0 should be sent).
  const auto kCommandComplete = bt::testing::CommandCompletePacket(
      hci_spec::kWriteAutomaticFlushTimeout,
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_CMD_PACKET_OUT(
      test_device(),
      bt::testing::WriteAutomaticFlushTimeoutPacket(link()->handle(), 0),
      &kCommandComplete);
  link()->SetBrEdrAutomaticFlushTimeout(
      pw::chrono::SystemClock::duration::max(), result_cb);
  RunUntilIdle();
  ASSERT_TRUE(cb_status.has_value());
  EXPECT_EQ(fit::ok(), *cb_status);
  cb_status.reset();

  // Test msec to parameter conversion
  // (hci_spec::kMaxAutomaticFlushTimeoutDuration(1279) * conversion_factor(1.6)
  // = 2046).
  EXPECT_CMD_PACKET_OUT(
      test_device(),
      bt::testing::WriteAutomaticFlushTimeoutPacket(link()->handle(), 2046),
      &kCommandComplete);
  link()->SetBrEdrAutomaticFlushTimeout(
      hci_spec::kMaxAutomaticFlushTimeoutDuration, result_cb);
  RunUntilIdle();
  ASSERT_TRUE(cb_status.has_value());
  EXPECT_EQ(fit::ok(), *cb_status);
  cb_status.reset();

  // Test too large flush timeout (no command should be sent).
  link()->SetBrEdrAutomaticFlushTimeout(
      hci_spec::kMaxAutomaticFlushTimeoutDuration +
          std::chrono::milliseconds(1),
      result_cb);
  RunUntilIdle();
  ASSERT_TRUE(cb_status.has_value());
  EXPECT_TRUE(cb_status->is_error());
  EXPECT_EQ(
      ToResult(
          pw::bluetooth::emboss::StatusCode::INVALID_HCI_COMMAND_PARAMETERS),
      *cb_status);
}

TEST_F(LogicalLinkTest, OpensLeDynamicChannel) {
  ResetAndCreateNewLogicalLink(LinkType::kLE, false);
  static constexpr uint16_t kPsm = 0x015;
  static constexpr ChannelParameters kParams{
      .mode = CreditBasedFlowControlMode::kLeCreditBasedFlowControl,
      .max_rx_sdu_size = std::nullopt,
      .flush_timeout = std::nullopt,
  };

  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  const auto req = l2cap::testing::AclLeCreditBasedConnectionReq(
      1,
      kConnHandle,
      kPsm,
      kFirstDynamicChannelId,
      kDefaultMTU,
      kMaxInboundPduPayloadSize,
      /*credits=*/kLocalRxCredits);
  const auto rsp = l2cap::testing::AclLeCreditBasedConnectionRsp(
      /*id=*/1,
      /*link_handle=*/kConnHandle,
      /*cid=*/kFirstDynamicChannelId,
      /*mtu=*/64,
      /*mps=*/32,
      /*credits=*/1,
      /*result=*/LECreditBasedConnectionResult::kSuccess);
  EXPECT_ACL_PACKET_OUT(test_device(), req, &rsp);

  WeakPtr<Channel> channel;
  link()->OpenChannel(
      kPsm, kParams, [&](auto result) { channel = std::move(result); });
  RunUntilIdle();
  ASSERT_TRUE(channel.is_alive());
  channel->Activate([](auto) {}, []() {});

  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclKFrame(
          kConnHandle, channel->remote_id(), StaticByteBuffer(0x08)));
  channel->Send(NewBuffer(0x08));
  channel->Send(NewBuffer(0x09));
  RunUntilIdle();

  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclKFrame(
          kConnHandle, channel->remote_id(), StaticByteBuffer(0x09)));
  test_device()->SendACLDataChannelPacket(
      l2cap::testing::AclFlowControlCreditInd(
          1, kConnHandle, channel->remote_id(), /*credits=*/1));
  RunUntilIdle();
}

TEST_F(LogicalLinkTest, OpenFixedChannelsAsync) {
  ResetAndCreateNewLogicalLink();
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle));
  const auto kFixedChannelsRsp =
      l2cap::testing::AclFixedChannelsSupportedInfoRsp(
          cmd_ids.fixed_channels_supported_id,
          kConnHandle,
          kFixedChannelsSupportedBitSM);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kFixedChannelsRsp);

  std::optional<Channel::WeakPtr> sm_channel;
  link()->OpenFixedChannelAsync(
      kSMPChannelId,
      [&sm_channel](Channel::WeakPtr chan) { sm_channel = std::move(chan); });
  EXPECT_FALSE(sm_channel.has_value());
  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  ASSERT_TRUE(sm_channel.has_value());
  ASSERT_TRUE(sm_channel.value().is_alive());
}

TEST_F(LogicalLinkTest, OpenFixedChannelAsyncFailureNotSupported) {
  ResetAndCreateNewLogicalLink();
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);
  const auto kFixedChannelsRsp =
      l2cap::testing::AclFixedChannelsSupportedInfoRsp(
          cmd_ids.fixed_channels_supported_id,
          kConnHandle,
          kFixedChannelsSupportedBitSignaling);  // SM not supported
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kFixedChannelsRsp);

  std::optional<Channel::WeakPtr> channel;
  link()->OpenFixedChannelAsync(
      kSMPChannelId,
      [&channel](Channel::WeakPtr chan) { channel = std::move(chan); });
  EXPECT_FALSE(channel.has_value());
  RunUntilIdle();
  ASSERT_TRUE(channel.has_value());
  ASSERT_FALSE(channel.value().is_alive());
}

TEST_F(LogicalLinkTest, SignalCreditsAvailable) {
  constexpr ChannelId kExpectedCid = 0x4321;
  constexpr uint16_t kExpectedCredits = 0x3141;
  ResetAndCreateNewLogicalLink(LinkType::kLE, false);

  const auto cmd = l2cap::testing::AclFlowControlCreditInd(
      1, kConnHandle, kExpectedCid, kExpectedCredits);
  EXPECT_ACL_PACKET_OUT(test_device(), cmd);
  link()->SignalCreditsAvailable(kExpectedCid, kExpectedCredits);
  RunUntilIdle();
}

TEST_F(LogicalLinkTest, AutoSniffDisabledOnLELink) {
  ResetAndCreateNewLogicalLink(LinkType::kLE);
  // Autosniff is enabled on ACL links.
  ASSERT_FALSE(link()->AutosniffEnabled());
}

TEST_F(LogicalLinkTest, GoesIntoSniffModeWhenInactive) {
  ResetAndCreateNewLogicalLink(LinkType::kACL);

  // Autosniff is enabled on ACL links.
  ASSERT_TRUE(link()->AutosniffEnabled());

  // ==== Stage 0: General setup =====
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;
  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);

  const auto kFixedChannelsRsp =
      l2cap::testing::AclFixedChannelsSupportedInfoRsp(
          cmd_ids.fixed_channels_supported_id,
          kConnHandle,
          kFixedChannelsSupportedBitSignaling);  // SM not supported

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kFixedChannelsRsp);

  RunUntilIdle();

  // ==== Stage 1: Idle link leads to request sniff mode  =====
  const auto kEnterSniffCmdComplete = bt::testing::CommandCompletePacket(
      hci_spec::kSniffMode, pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Now we run for a bit to generate an idle autosniff trigger
  const auto enter_sniff_cmd =
      StaticByteBuffer(LowerBits(hci_spec::kSniffMode),
                       UpperBits(hci_spec::kSniffMode),
                       0x0a,  // parameter_total_size (10 byte payload)
                       LowerBits(kConnHandle),
                       UpperBits(kConnHandle),
                       // Max interval (816)
                       0x30,
                       0x03,
                       // Min interval (400)
                       0x90,
                       0x01,
                       // sniff attempt (4)
                       0x04,
                       0x00,
                       // Sniff timeout (1)
                       0x01,
                       0x00);

  // ==== Stage 1: Idle link leads to request sniff mode  =====
  // Autosniff code should trigger this command
  EXPECT_CMD_PACKET_OUT(
      test_device(), enter_sniff_cmd, &kEnterSniffCmdComplete);

  // Run for at least the autosniff timeout + a bit.
  RunFor(LogicalLink::kAutosniffTimeout + std::chrono::milliseconds(1));

  EXPECT_TRUE(test_device()->AllExpectedCommandPacketsSent());

  // ==== Stage 2: Send the link into sniff mode =====

  // Mock the event to go into sniff mode
  auto into_sniff_event =
      hci::EventPacket::New<pw::bluetooth::emboss::ModeChangeEventWriter>(
          hci_spec::kModeChangeEventCode);
  into_sniff_event.view_t().status().Write(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  into_sniff_event.view_t().connection_handle().Write(kConnHandle);
  into_sniff_event.view_t().current_mode().Write(
      pw::bluetooth::emboss::AclConnectionMode::SNIFF);

  test_device()->SendCommandChannelPacket(into_sniff_event.data());

  RunUntilIdle();

  // Hopefully now we should be in sniff mode
  ASSERT_EQ(link()->AutosniffMode(),
            pw::bluetooth::emboss::AclConnectionMode::SNIFF);

  bt_log(INFO, "logical_link_test", "Entered sniff mode while idle");

  // Run any pending tasks.
  RunUntilIdle();

  // ==== Stage 3: Send data packet on link to come off sniff mode ====

  const auto kExitSniffCommandComplete = bt::testing::CommandCompletePacket(
      hci_spec::kExitSniffMode, pw::bluetooth::emboss::StatusCode::SUCCESS);
  // Autosniff code should send the following command
  auto exit_sniff_cmd =
      StaticByteBuffer(LowerBits(hci_spec::kExitSniffMode),
                       UpperBits(hci_spec::kExitSniffMode),
                       0x02,  // parameter_total_size (10 byte payload)
                       LowerBits(kConnHandle),
                       UpperBits(kConnHandle));
  EXPECT_CMD_PACKET_OUT(
      test_device(), exit_sniff_cmd, &kExitSniffCommandComplete);

  test_device()->SendACLDataChannelPacket(
      l2cap::testing::AclFlowControlCreditInd(
          1, kConnHandle, 1, /*credits=*/1));

  RunUntilIdle();

  // ==== Stage 4: Switch link into ACTIVE mode ====

  // Mock the mode change back into active.
  auto into_active_event =
      hci::EventPacket::New<pw::bluetooth::emboss::ModeChangeEventWriter>(
          hci_spec::kModeChangeEventCode);
  into_active_event.view_t().status().Write(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  into_active_event.view_t().connection_handle().Write(kConnHandle);
  into_active_event.view_t().current_mode().Write(
      pw::bluetooth::emboss::AclConnectionMode::ACTIVE);

  test_device()->SendCommandChannelPacket(into_active_event.data());

  RunUntilIdle();
  // Should be back to active mode
  ASSERT_EQ(link()->AutosniffMode(),
            pw::bluetooth::emboss::AclConnectionMode::ACTIVE);

  // ==== Stage 5: Goes back into sniff mode after timer expiring again ====

  // Run for at least the autosniff timeout + a bit.
  EXPECT_CMD_PACKET_OUT(
      test_device(), enter_sniff_cmd, &kEnterSniffCmdComplete);
  RunFor(LogicalLink::kAutosniffTimeout + std::chrono::milliseconds(1));
  RunUntilIdle();
}

TEST_F(LogicalLinkTest, SniffSuppression) {
  ResetAndCreateNewLogicalLink(LinkType::kACL);

  // Autosniff is enabled on ACL links.
  ASSERT_TRUE(link()->AutosniffEnabled());

  // ==== Stage 0: General setup =====
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;
  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);

  const auto kFixedChannelsRsp =
      l2cap::testing::AclFixedChannelsSupportedInfoRsp(
          cmd_ids.fixed_channels_supported_id,
          kConnHandle,
          kFixedChannelsSupportedBitSignaling);  // SM not supported

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kFixedChannelsRsp);

  RunUntilIdle();

  // ==== Stage 1: Idle link leads to request sniff mode  =====
  const auto kEnterSniffCmdComplete = bt::testing::CommandCompletePacket(
      hci_spec::kSniffMode, pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Now we run for a bit to generate an idle autosniff trigger
  const auto enter_sniff_cmd =
      StaticByteBuffer(LowerBits(hci_spec::kSniffMode),
                       UpperBits(hci_spec::kSniffMode),
                       0x0a,  // parameter_total_size (10 byte payload)
                       LowerBits(kConnHandle),
                       UpperBits(kConnHandle),
                       // Max interval (816)
                       0x30,
                       0x03,
                       // Min interval (400)
                       0x90,
                       0x01,
                       // sniff attempt (4)
                       0x04,
                       0x00,
                       // Sniff timeout (1)
                       0x01,
                       0x00);

  // ==== Stage 1: Idle link leads to request sniff mode  =====
  // Autosniff code should trigger this command
  EXPECT_CMD_PACKET_OUT(
      test_device(), enter_sniff_cmd, &kEnterSniffCmdComplete);

  // Run for at least the autosniff timeout + a bit.
  RunFor(LogicalLink::kAutosniffTimeout + std::chrono::milliseconds(1));

  // ==== Stage 2: Send the link into sniff mode =====

  // Mock the event to go into sniff mode
  auto into_sniff_event =
      hci::EventPacket::New<pw::bluetooth::emboss::ModeChangeEventWriter>(
          hci_spec::kModeChangeEventCode);
  into_sniff_event.view_t().status().Write(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  into_sniff_event.view_t().connection_handle().Write(kConnHandle);
  into_sniff_event.view_t().current_mode().Write(
      pw::bluetooth::emboss::AclConnectionMode::SNIFF);

  test_device()->SendCommandChannelPacket(into_sniff_event.data());

  RunUntilIdle();

  // Hopefully now we should be in sniff mode
  ASSERT_EQ(link()->AutosniffMode(),
            pw::bluetooth::emboss::AclConnectionMode::SNIFF);

  bt_log(INFO, "logical_link_test", "Entered sniff mode while idle");

  // Run any pending tasks.
  RunUntilIdle();

  // ==== Stage 3: Suppress sniff mode, which should disable sniff.
  const auto kExitSniffCommandComplete = bt::testing::CommandCompletePacket(
      hci_spec::kExitSniffMode, pw::bluetooth::emboss::StatusCode::SUCCESS);
  // Autosniff code should send the following command
  auto exit_sniff_cmd =
      StaticByteBuffer(LowerBits(hci_spec::kExitSniffMode),
                       UpperBits(hci_spec::kExitSniffMode),
                       0x02,  // parameter_total_size (10 byte payload)
                       LowerBits(kConnHandle),
                       UpperBits(kConnHandle));
  EXPECT_CMD_PACKET_OUT(
      test_device(), exit_sniff_cmd, &kExitSniffCommandComplete);

  auto suppression = link()->SuppressAutosniff("testing");

  RunUntilIdle();

  // ==== Stage 4: Switch link into ACTIVE mode ====

  // Mock the mode change back into active.
  auto into_active_event =
      hci::EventPacket::New<pw::bluetooth::emboss::ModeChangeEventWriter>(
          hci_spec::kModeChangeEventCode);
  into_active_event.view_t().status().Write(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  into_active_event.view_t().connection_handle().Write(kConnHandle);
  into_active_event.view_t().current_mode().Write(
      pw::bluetooth::emboss::AclConnectionMode::ACTIVE);

  test_device()->SendCommandChannelPacket(into_active_event.data());

  RunUntilIdle();
  // Should be back to active mode
  ASSERT_EQ(link()->AutosniffMode(),
            pw::bluetooth::emboss::AclConnectionMode::ACTIVE);

  auto suppression2 = link()->SuppressAutosniff("second testing");

  // ==== Stage 5: an idle link will NOT cause sniff to happen.
  RunFor(LogicalLink::kAutosniffTimeout + std::chrono::milliseconds(1));

  // ==== Stage 5a: Dropping one interest doesn't re-enable sniff
  suppression.reset();

  // ==== Stage 6: Back into sniff mode after last suppression
  suppression2.reset();

  // Run for at least the autosniff timeout + a bit.
  EXPECT_CMD_PACKET_OUT(
      test_device(), enter_sniff_cmd, &kEnterSniffCmdComplete);
  RunFor(LogicalLink::kAutosniffTimeout + std::chrono::milliseconds(1));
  RunUntilIdle();
}

TEST_F(LogicalLinkTest, SignalErrorDestroysLogicalLink) {
  Channel::WeakPtr att_chan = link()->OpenFixedChannel(kATTChannelId);
  ASSERT_TRUE(att_chan.is_alive());
  bool activated = att_chan->Activate([](auto) {}, []() {});
  ASSERT_TRUE(activated);

  bool error_called = false;
  link()->set_error_callback([this, &error_called]() {
    error_called = true;
    link()->Close();
    DeleteLink();
  });

  // Trigger SignalError via the activated channel.
  att_chan->SignalLinkError();

  // The error callback is posted asynchronously, so it shouldn't have run yet.
  EXPECT_FALSE(error_called);
  EXPECT_NE(nullptr, link());

  // Run the loop to execute the error callback.
  RunUntilIdle();

  EXPECT_TRUE(error_called);
  EXPECT_EQ(nullptr, link());
}

TEST_F(LogicalLinkTest, SignalErrorSynchronousDestructionLEFixedChannelOnly) {
  // Set up LE link
  ResetAndCreateNewLogicalLink(LinkType::kLE);

  // Open a fixed channel (ATT)
  Channel::WeakPtr att_chan = link()->OpenFixedChannel(kATTChannelId);
  ASSERT_TRUE(att_chan.is_alive());

  // Activate channel with a closed callback that synchronously destroys the
  // link.
  bool closed_called = false;
  bool activated = att_chan->Activate([](auto) {},
                                      [this, &closed_called]() {
                                        closed_called = true;
                                        link()->Close();
                                        DeleteLink();
                                      });
  ASSERT_TRUE(activated);

  // Trigger SignalError via the activated channel.
  // This will call SignalError() which will call OnClosed() on att_chan,
  // triggering the closed callback and destroying the link synchronously.
  att_chan->SignalLinkError();

  // The link should be synchronously destroyed without crashing/UAF.
  EXPECT_TRUE(closed_called);
  EXPECT_EQ(nullptr, link());
}

TEST_F(LogicalLinkTest, ConnectionlessChannelNotSupported) {
  ResetAndCreateNewLogicalLink();
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  // Setup standard ACL connection handshake expectations to avoid unexpected
  // drops
  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);
  // We don't immediately respond to FixedChannelsSupportedInfoReq to leave
  // channels unopened
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle));

  RunUntilIdle();

  EXPECT_EQ(0u, link()->pending_pdus_size_for_testing());

  // Send a packet to Connectionless channel (0x0002)
  StaticByteBuffer payload('h', 'e', 'l', 'l', 'o');
  test_device()->SendACLDataChannelPacket(l2cap::testing::AclBFrame(
      kConnHandle, kConnectionlessChannelId, payload));
  RunUntilIdle();

  // Since CID 0x0002 is not in the allowlist, it should be dropped immediately.
  EXPECT_EQ(0u,
            link()->pending_pdus_size_for_testing(kConnectionlessChannelId));

  // Send another packet
  test_device()->SendACLDataChannelPacket(l2cap::testing::AclBFrame(
      kConnHandle, kConnectionlessChannelId, payload));
  RunUntilIdle();

  EXPECT_EQ(0u,
            link()->pending_pdus_size_for_testing(kConnectionlessChannelId));
}

TEST_F(LogicalLinkTest, SMPChannelStallLeak) {
  ResetAndCreateNewLogicalLink();
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);

  // Respond with Not Supported to trigger inquiry failure
  const auto kNotSupportedRsp =
      l2cap::testing::AclNotSupportedInformationResponse(
          cmd_ids.fixed_channels_supported_id, kConnHandle);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kNotSupportedRsp);

  // Trigger opening of SMP channel. It will send the request and get Not
  // Supported.
  std::optional<Channel::WeakPtr> smp_chan;
  link()->OpenFixedChannelAsync(kSMPChannelId,
                                [&](auto chan) { smp_chan = std::move(chan); });

  RunUntilIdle();

  // Callback should be resolved with empty pointer due to failure drain.
  ASSERT_TRUE(smp_chan.has_value());
  EXPECT_FALSE(smp_chan.value().is_alive());
  EXPECT_EQ(0u, link()->pending_pdus_size_for_testing(kSMPChannelId));

  // Send packets to SMP channel (0x0007) up to the cap of
  // kMaxPendingPdusPerChannel
  StaticByteBuffer payload('s', 'm', 'p');
  for (size_t i = 0; i < LogicalLink::kMaxPendingPdusPerChannel; ++i) {
    test_device()->SendACLDataChannelPacket(
        l2cap::testing::AclBFrame(kConnHandle, kSMPChannelId, payload));
  }
  RunUntilIdle();

  // Pending queue should contain kMaxPendingPdusPerChannel packets
  EXPECT_EQ(LogicalLink::kMaxPendingPdusPerChannel,
            link()->pending_pdus_size_for_testing(kSMPChannelId));
}

TEST_F(LogicalLinkTest, SMPChannelStallTriggersSignalError) {
  ResetAndCreateNewLogicalLink();
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;

  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);

  // Respond with Not Supported to trigger inquiry failure
  const auto kNotSupportedRsp =
      l2cap::testing::AclNotSupportedInformationResponse(
          cmd_ids.fixed_channels_supported_id, kConnHandle);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle),
                        &kNotSupportedRsp);

  bool error_called = false;
  link()->set_error_callback([this, &error_called]() {
    error_called = true;
    link()->Close();
    DeleteLink();
  });

  // Trigger opening of SMP channel. It will send the request and get Not
  // Supported.
  std::optional<Channel::WeakPtr> smp_chan;
  link()->OpenFixedChannelAsync(kSMPChannelId,
                                [&](auto chan) { smp_chan = std::move(chan); });

  RunUntilIdle();

  // Callback should be resolved with empty pointer due to failure drain.
  ASSERT_TRUE(smp_chan.has_value());
  EXPECT_FALSE(smp_chan.value().is_alive());
  EXPECT_EQ(0u, link()->pending_pdus_size_for_testing(kSMPChannelId));

  // Send packets to SMP channel (0x0007) exceeding the cap of
  // kMaxPendingPdusPerChannel
  StaticByteBuffer payload('s', 'm', 'p');
  for (size_t i = 0; i < LogicalLink::kMaxPendingPdusPerChannel + 1; ++i) {
    test_device()->SendACLDataChannelPacket(
        l2cap::testing::AclBFrame(kConnHandle, kSMPChannelId, payload));
  }
  RunUntilIdle();

  EXPECT_TRUE(error_called);
  EXPECT_EQ(nullptr, link());
}

TEST_F(LogicalLinkTest, AutosniffModeChangeUndersizedEvent) {
  ResetAndCreateNewLogicalLink(LinkType::kACL);
  ASSERT_TRUE(link()->AutosniffEnabled());

  QueueAclConnectionRetVal cmd_ids;
  cmd_ids.extended_features_id = 1;
  cmd_ids.fixed_channels_supported_id = 2;
  const auto kExtFeaturesRsp = l2cap::testing::AclExtFeaturesInfoRsp(
      cmd_ids.extended_features_id, kConnHandle, kExtendedFeatures);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(
                            cmd_ids.extended_features_id, kConnHandle),
                        &kExtFeaturesRsp);
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclFixedChannelsSupportedInfoReq(
                            cmd_ids.fixed_channels_supported_id, kConnHandle));

  // Construct an undersized Mode Change event.
  StaticByteBuffer undersized_event(hci_spec::kModeChangeEventCode,
                                    0x01,  // parameter_total_size
                                    0x00   // placeholder parameter
  );
  // This packet should be dropped without causing a crash.
  test_device()->SendCommandChannelPacket(undersized_event);
  RunUntilIdle();
}

TEST_F(LogicalLinkTest, CloseCompletesPendingOutboundBrEdrDynamicChannel) {
  ResetAndCreateNewLogicalLink(LinkType::kACL, /*random_channel_ids=*/false);

  constexpr Psm kPsm = 0x0015;
  constexpr ChannelParameters kParams;

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(1, kConnHandle));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclFixedChannelsSupportedInfoReq(2, kConnHandle));
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclConnectionReq(
                            3, kConnHandle, kFirstDynamicChannelId, kPsm));

  int open_cb_count = 0;
  Channel::WeakPtr opened_chan;
  link()->OpenChannel(kPsm, kParams, [&](Channel::WeakPtr chan) {
    open_cb_count++;
    opened_chan = std::move(chan);
  });

  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  EXPECT_EQ(0, open_cb_count);

  // Closing the link while the outbound dynamic channel is still pending should
  // invoke the open callback with a null Channel::WeakPtr and send no
  // Disconnection Request.
  link()->Close();
  DeleteLink();

  EXPECT_EQ(1, open_cb_count);
  EXPECT_FALSE(opened_chan.is_alive());
}

TEST_F(LogicalLinkTest,
       CloseCompletesConnectedPendingOutboundBrEdrDynamicChannel) {
  ResetAndCreateNewLogicalLink(LinkType::kACL, /*random_channel_ids=*/false);
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  constexpr Psm kPsm = 0x0015;
  constexpr ChannelId kRemoteCid = 0x0041;
  constexpr ChannelParameters kParams;

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(1, kConnHandle));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclFixedChannelsSupportedInfoReq(2, kConnHandle));
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclConnectionReq(
                            3, kConnHandle, kFirstDynamicChannelId, kPsm));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclConfigReq(4, kConnHandle, kRemoteCid, kParams));

  int open_cb_count = 0;
  Channel::WeakPtr opened_chan;
  link()->OpenChannel(kPsm, kParams, [&](Channel::WeakPtr chan) {
    open_cb_count++;
    opened_chan = std::move(chan);
  });

  RunUntilIdle();
  // Advance to IsConnected() && !IsOpen() by delivering Connection Response and
  // leaving configuration incomplete.
  test_device()->SendACLDataChannelPacket(l2cap::testing::AclConnectionRsp(
      3, kConnHandle, kFirstDynamicChannelId, kRemoteCid));
  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  EXPECT_EQ(0, open_cb_count);

  // Closing the link while connected but not yet open should invoke the open
  // callback with a null Channel::WeakPtr and send no Disconnection Request.
  link()->Close();
  DeleteLink();

  EXPECT_EQ(1, open_cb_count);
  EXPECT_FALSE(opened_chan.is_alive());
}

TEST_F(LogicalLinkTest, CloseCompletesPendingOutboundLeDynamicChannel) {
  ResetAndCreateNewLogicalLink(LinkType::kLE, /*random_channel_ids=*/false);

  constexpr Psm kPsm = 0x0015;
  constexpr ChannelParameters kParams{
      .mode = CreditBasedFlowControlMode::kLeCreditBasedFlowControl,
      .max_rx_sdu_size = std::nullopt,
      .flush_timeout = std::nullopt,
  };

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclLeCreditBasedConnectionReq(
                            1,
                            kConnHandle,
                            kPsm,
                            kFirstDynamicChannelId,
                            kDefaultMTU,
                            kMaxInboundPduPayloadSize,
                            /*credits=*/kLocalRxCredits));

  int open_cb_count = 0;
  Channel::WeakPtr opened_chan;
  link()->OpenChannel(kPsm, kParams, [&](Channel::WeakPtr chan) {
    open_cb_count++;
    opened_chan = std::move(chan);
  });

  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  EXPECT_EQ(0, open_cb_count);

  link()->Close();
  DeleteLink();

  EXPECT_EQ(1, open_cb_count);
  EXPECT_FALSE(opened_chan.is_alive());
}

TEST_F(LogicalLinkTest,
       CloseDoesNotInvokePendingInboundBrEdrDynamicChannelCallback) {
  constexpr Psm kPsm = 0x0015;
  constexpr ChannelId kRemoteCid = 0x0041;
  constexpr ChannelParameters kParams;

  int inbound_open_cb_count = 0;
  auto query_service_cb =
      [&](bt::LinkType, Psm psm) -> std::optional<ChannelManager::ServiceInfo> {
    if (psm != kPsm) {
      return std::nullopt;
    }
    return ChannelManager::ServiceInfo{
        kParams,
        [&](Channel::WeakPtr) { inbound_open_cb_count++; },
        sm::SecurityLevel::kNoSecurity};
  };

  ResetAndCreateNewLogicalLink(LinkType::kACL,
                               /*random_channel_ids=*/false,
                               std::move(query_service_cb));
  transport()->acl_data_channel()->SetDataRxHandler(
      fit::bind_member<&LogicalLink::HandleRxPacket>(link()));

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclExtFeaturesInfoReq(1, kConnHandle));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclFixedChannelsSupportedInfoReq(2, kConnHandle));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclConnectionRsp(
          1, kConnHandle, kRemoteCid, kFirstDynamicChannelId));
  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclConfigReq(3, kConnHandle, kRemoteCid, kParams));

  // Receive inbound Connection Request; leave configuration incomplete.
  test_device()->SendACLDataChannelPacket(
      l2cap::testing::AclConnectionReq(1, kConnHandle, kRemoteCid, kPsm));
  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  EXPECT_EQ(0, inbound_open_cb_count);

  // Closing the link must not invoke the pending inbound channel callback and
  // must not send a Disconnection Request.
  link()->Close();
  DeleteLink();

  EXPECT_EQ(0, inbound_open_cb_count);
}

TEST_F(LogicalLinkTest,
       ClosePendingOutboundDynamicChannelCallbackDestroysLink) {
  ResetAndCreateNewLogicalLink(LinkType::kLE, /*random_channel_ids=*/false);

  constexpr Psm kPsm = 0x0015;
  constexpr ChannelParameters kParams{
      .mode = CreditBasedFlowControlMode::kLeCreditBasedFlowControl,
      .max_rx_sdu_size = std::nullopt,
      .flush_timeout = std::nullopt,
  };

  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclLeCreditBasedConnectionReq(
                            1,
                            kConnHandle,
                            kPsm,
                            kFirstDynamicChannelId,
                            kDefaultMTU,
                            kMaxInboundPduPayloadSize,
                            /*credits=*/kLocalRxCredits));
  EXPECT_ACL_PACKET_OUT(test_device(),
                        l2cap::testing::AclLeCreditBasedConnectionReq(
                            2,
                            kConnHandle,
                            kPsm,
                            kFirstDynamicChannelId + 1,
                            kDefaultMTU,
                            kMaxInboundPduPayloadSize,
                            /*credits=*/kLocalRxCredits));

  int cb1_count = 0;
  int cb2_count = 0;
  link()->OpenChannel(kPsm, kParams, [&](Channel::WeakPtr chan) {
    cb1_count++;
    EXPECT_FALSE(chan.is_alive());
    DeleteLink();
  });
  link()->OpenChannel(kPsm, kParams, [&](Channel::WeakPtr chan) {
    cb2_count++;
    EXPECT_FALSE(chan.is_alive());
    DeleteLink();
  });

  RunUntilIdle();
  EXPECT_TRUE(test_device()->AllExpectedDataPacketsSent());
  EXPECT_EQ(0, cb1_count);
  EXPECT_EQ(0, cb2_count);

  // Destroying the link from inside the first pending open callback must not
  // cause a use-after-free when notifying the remaining pending open callback.
  link()->Close();

  EXPECT_EQ(1, cb1_count);
  EXPECT_EQ(1, cb2_count);
  EXPECT_EQ(nullptr, link());
}

TEST_F(LogicalLinkTest,
       SignalErrorSurvivesReentrantDestructionFromDynamicChannelClosedCb) {
  ResetAndCreateNewLogicalLink(LinkType::kACL, /*random_channel_ids=*/false);

  constexpr ChannelId kRemoteCid = 0x0041;
  bool link_error_called = false;
  link()->set_error_callback(
      [&link_error_called] { link_error_called = true; });

  Channel::WeakPtr dyn_chan = OpenFirstBrEdrDynamicChannel(kAVDTP, kRemoteCid);
  ASSERT_TRUE(dyn_chan.is_alive());

  bool dyn_closed = false;
  ASSERT_TRUE(dyn_chan->Activate([](ByteBufferPtr) {},
                                 [this, &dyn_closed] {
                                   dyn_closed = true;
                                   if (link()) {
                                     link()->Close();
                                     DeleteLink();
                                   }
                                 }));

  Channel::WeakPtr smp_chan = link()->OpenFixedChannel(kSMPChannelId);
  ASSERT_TRUE(smp_chan.is_alive());
  ASSERT_TRUE(smp_chan->Activate([](ByteBufferPtr) {}, [] {}));

  smp_chan->SignalLinkError();
  RunUntilIdle();

  EXPECT_TRUE(dyn_closed);
  EXPECT_EQ(nullptr, link());
  EXPECT_FALSE(link_error_called);
}

TEST_F(LogicalLinkTest, SignalErrorDoesNotInvokeErrorCallbackAfterClose) {
  bool link_error_called = false;
  link()->set_error_callback(
      [&link_error_called] { link_error_called = true; });

  Channel::WeakPtr att_chan = link()->OpenFixedChannel(kATTChannelId);
  ASSERT_TRUE(att_chan.is_alive());
  ASSERT_TRUE(att_chan->Activate([](ByteBufferPtr) {}, [] {}));

  // Fixed channel removal completes synchronously and posts NotifyError().
  // Closing the link before the posted task runs (while LogicalLink is still
  // alive) must prevent link_error_cb_ from running.
  att_chan->SignalLinkError();
  link()->Close();
  RunUntilIdle();

  EXPECT_FALSE(link_error_called);
  DeleteLink();
}

TEST_F(LogicalLinkTest,
       SignalErrorNotifiesLinkErrorWhenClosedCbDeactivatesSibling) {
  int link_error_count = 0;
  link()->set_error_callback([&link_error_count] { link_error_count++; });

  Channel::WeakPtr att_chan = link()->OpenFixedChannel(kATTChannelId);
  ASSERT_TRUE(att_chan.is_alive());
  Channel::WeakPtr smp_chan = link()->OpenFixedChannel(kLESMPChannelId);
  ASSERT_TRUE(smp_chan.is_alive());

  // Whichever channel closes first deactivates the sibling (as in
  // ScopedChannel teardown), removing it from channels_ before SignalError()
  // visits it.
  bool att_closed = false;
  bool smp_closed = false;
  ASSERT_TRUE(att_chan->Activate([](ByteBufferPtr) {},
                                 [&att_closed, smp_chan] {
                                   att_closed = true;
                                   if (smp_chan.is_alive()) {
                                     smp_chan->Deactivate();
                                   }
                                 }));
  ASSERT_TRUE(smp_chan->Activate([](ByteBufferPtr) {},
                                 [&smp_closed, att_chan] {
                                   smp_closed = true;
                                   if (att_chan.is_alive()) {
                                     att_chan->Deactivate();
                                   }
                                 }));

  att_chan->SignalLinkError();
  RunUntilIdle();

  EXPECT_NE(att_closed, smp_closed);
  EXPECT_FALSE(att_chan.is_alive());
  EXPECT_FALSE(smp_chan.is_alive());
  EXPECT_EQ(1, link_error_count);
}

TEST_F(LogicalLinkTest,
       SignalErrorIgnoresSecondCallWhileDynamicChannelDisconnectPending) {
  ResetAndCreateNewLogicalLink(LinkType::kACL, /*random_channel_ids=*/false);

  constexpr ChannelId kRemoteCid = 0x0041;
  int link_error_count = 0;
  link()->set_error_callback([&link_error_count] { link_error_count++; });

  Channel::WeakPtr dyn_chan = OpenFirstBrEdrDynamicChannel(kAVDTP, kRemoteCid);
  ASSERT_TRUE(dyn_chan.is_alive());

  bool dyn_closed = false;
  ASSERT_TRUE(dyn_chan->Activate([](ByteBufferPtr) {},
                                 [&dyn_closed] { dyn_closed = true; }));

  Channel::WeakPtr smp_chan = link()->OpenFixedChannel(kSMPChannelId);
  ASSERT_TRUE(smp_chan.is_alive());
  ASSERT_TRUE(smp_chan->Activate([](ByteBufferPtr) {}, [] {}));

  // Replenish controller ACL TX credits consumed by the 5 setup packets so the
  // Disconnection Request below can be transmitted.
  test_device()->SendCommandChannelPacket(
      bt::testing::NumberOfCompletedPacketsPacket(kConnHandle, 5));
  RunUntilIdle();

  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclDisconnectionReq(
          5, kConnHandle, kFirstDynamicChannelId, kRemoteCid));

  smp_chan->SignalLinkError();
  RunUntilIdle();
  EXPECT_TRUE(dyn_closed);
  EXPECT_EQ(0, link_error_count);

  // A second SignalError() (triggered via the pending-PDU limit on
  // kSMPChannelId after smp_chan was removed) while the dynamic channel
  // disconnect response is still pending must be ignored instead of firing
  // link_error_cb_ early or twice.
  StaticByteBuffer payload('s', 'm', 'p');
  for (size_t i = 0; i < LogicalLink::kMaxPendingPdusPerChannel + 1; ++i) {
    test_device()->SendACLDataChannelPacket(
        l2cap::testing::AclBFrame(kConnHandle, kSMPChannelId, payload));
  }
  RunUntilIdle();
  EXPECT_EQ(0, link_error_count);

  test_device()->SendACLDataChannelPacket(l2cap::testing::AclDisconnectionRsp(
      5, kConnHandle, kFirstDynamicChannelId, kRemoteCid));
  RunUntilIdle();
  EXPECT_EQ(1, link_error_count);
}

TEST_F(LogicalLinkTest, SignalErrorIgnoresReentrantCallFromChannelClosedCb) {
  ResetAndCreateNewLogicalLink(LinkType::kACL, /*random_channel_ids=*/false);

  constexpr ChannelId kRemoteCid = 0x0041;
  int link_error_count = 0;
  link()->set_error_callback([&link_error_count] { link_error_count++; });

  Channel::WeakPtr dyn_chan = OpenFirstBrEdrDynamicChannel(kAVDTP, kRemoteCid);
  ASSERT_TRUE(dyn_chan.is_alive());

  Channel::WeakPtr smp_chan = link()->OpenFixedChannel(kSMPChannelId);
  ASSERT_TRUE(smp_chan.is_alive());

  // Whichever channel closes first triggers SignalLinkError() on the other
  // while that sibling is still active, reentering LogicalLink::SignalError().
  bool dyn_closed = false;
  bool smp_closed = false;
  bool reentrant_call_attempted = false;
  ASSERT_TRUE(dyn_chan->Activate(
      [](ByteBufferPtr) {},
      [&dyn_closed, &smp_closed, &reentrant_call_attempted, smp_chan] {
        dyn_closed = true;
        if (smp_chan.is_alive()) {
          reentrant_call_attempted = true;
          smp_chan->SignalLinkError();
          EXPECT_FALSE(smp_closed);
          EXPECT_TRUE(smp_chan.is_alive());
        }
      }));
  ASSERT_TRUE(smp_chan->Activate(
      [](ByteBufferPtr) {},
      [&smp_closed, &dyn_closed, &reentrant_call_attempted, dyn_chan] {
        smp_closed = true;
        if (dyn_chan.is_alive()) {
          reentrant_call_attempted = true;
          dyn_chan->SignalLinkError();
          EXPECT_FALSE(dyn_closed);
          EXPECT_TRUE(dyn_chan.is_alive());
        }
      }));

  test_device()->SendCommandChannelPacket(
      bt::testing::NumberOfCompletedPacketsPacket(kConnHandle, 5));
  RunUntilIdle();

  EXPECT_ACL_PACKET_OUT(
      test_device(),
      l2cap::testing::AclDisconnectionReq(
          5, kConnHandle, kFirstDynamicChannelId, kRemoteCid));

  smp_chan->SignalLinkError();
  RunUntilIdle();
  EXPECT_TRUE(reentrant_call_attempted);
  EXPECT_TRUE(dyn_closed);
  EXPECT_TRUE(smp_closed);
  EXPECT_EQ(0, link_error_count);

  test_device()->SendACLDataChannelPacket(l2cap::testing::AclDisconnectionRsp(
      5, kConnHandle, kFirstDynamicChannelId, kRemoteCid));
  RunUntilIdle();
  EXPECT_EQ(1, link_error_count);
}

}  // namespace
}  // namespace bt::l2cap::internal

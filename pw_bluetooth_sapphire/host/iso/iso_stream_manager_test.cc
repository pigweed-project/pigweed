// Copyright 2024 The Pigweed Authors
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

#include "pw_bluetooth_sapphire/internal/host/iso/iso_stream_manager.h"

#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/mock_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"

namespace bt::iso {

// Connection handles, must be in the range [0x0000, 0x0eff]
constexpr hci_spec::ConnectionHandle kAclConnectionHandleId1 = 0x123;
constexpr hci_spec::ConnectionHandle kAclConnectionHandleId2 = 0x222;
constexpr hci_spec::ConnectionHandle kCisHandleId = 0xe09;

constexpr hci_spec::CigIdentifier kCigId = 0x11;
constexpr hci_spec::CisIdentifier kCisId = 0x18;
const bt::iso::CigCisIdentifier kCigCisId(kCigId, kCisId);

using MockControllerTestBase =
    bt::testing::FakeDispatcherControllerTest<bt::testing::MockController>;

class IsoStreamManagerTest : public MockControllerTestBase {
 public:
  IsoStreamManagerTest() = default;
  ~IsoStreamManagerTest() override = default;

  IsoStreamManager* iso_stream_manager() { return iso_stream_manager_.get(); }

  void SetUp() override {
    MockControllerTestBase::SetUp(
        pw::bluetooth::Controller::FeaturesBits::kHciIso);
    hci::DataBufferInfo iso_buffer_info(/*max_data_length=*/100,
                                        /*max_num_packets=*/5);
    transport()->InitializeIsoDataChannel(iso_buffer_info);
    iso_stream_manager_ =
        IsoStreamManager::CreatePeripheral(kAclConnectionHandleId1,
                                           transport()->GetWeakPtr(),
                                           dispatcher(),
                                           lease_provider());
  }

  void TearDown() override {
    RunUntilIdle();
    iso_stream_manager_.reset();
  }

  AcceptCisStatus CallAcceptCis(CigCisIdentifier id,
                                bool* cb_invoked = nullptr) {
    AcceptCisStatus status;
    if (cb_invoked) {
      *cb_invoked = false;
    }
    status = iso_stream_manager_->AcceptCis(
        id,
        [id, cb_invoked, this](
            pw::bluetooth::emboss::StatusCode,
            std::optional<WeakSelf<IsoStream>::WeakPtr> iso_weak_ptr,
            const std::optional<CisEstablishedParameters>&) {
          if (cb_invoked) {
            *cb_invoked = true;
          }
          if (iso_weak_ptr.has_value()) {
            iso_streams_[id] = (*iso_weak_ptr);
          }
        });
    return status;
  }

 protected:
  std::unordered_map<bt::iso::CigCisIdentifier, WeakSelf<IsoStream>::WeakPtr>
      iso_streams_;

 private:
  std::unique_ptr<IsoStreamManager> iso_stream_manager_;
};

// Verify that we ignore a CIS request whose ACL connection handle doesn't match
// ours.
TEST_F(IsoStreamManagerTest, IgnoreIncomingWrongConnection) {
  DynamicByteBuffer request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId2, kCisHandleId, kCigId, kCisId);
  test_device()->SendCommandChannelPacket(request_packet);
}

// Verify that we reject a CIS request whose ACL connection handle matches ours,
// but that we are not waiting for.
TEST_F(IsoStreamManagerTest, RejectIncomingConnection) {
  const auto le_reject_cis_packet = testing::LERejectCisRequestCommandPacket(
      kCisHandleId, pw::bluetooth::emboss::StatusCode::UNSPECIFIED_ERROR);
  EXPECT_CMD_PACKET_OUT(test_device(), le_reject_cis_packet);

  DynamicByteBuffer request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kCisHandleId, kCigId, kCisId);
  test_device()->SendCommandChannelPacket(request_packet);
}

static DynamicByteBuffer LECisEstablishedPacketWithStatus(
    pw::bluetooth::emboss::StatusCode status,
    hci_spec::ConnectionHandle connection_handle) {
  return testing::LECisEstablishedEventPacket(
      status,
      connection_handle,
      /*cig_sync_delay_us=*/0x123456,  // Must be in [0x0000ea, 0x7fffff]
      /*cis_sync_delay_us=*/0x7890ab,  // Must be in [0x0000ea, 0x7fffff]
      /*transport_latency_c_to_p_us=*/0x654321,  // Must be in [0x0000ea,
                                                 // 0x7fffff]
      /*transport_latency_p_to_c_us=*/0x0fedcb,  // Must be in [0x0000ea,
                                                 // 0x7fffff]
      /*phy_c_to_p=*/pw::bluetooth::emboss::IsoPhyType::LE_2M,
      /*phy_c_to_p=*/pw::bluetooth::emboss::IsoPhyType::LE_CODED,
      /*nse=*/0x10,               // Must be in [0x01, 0x1f]
      /*bn_c_to_p=*/0x05,         // Must be in [0x00, 0x0f]
      /*bn_p_to_c=*/0x0f,         // Must be in [0x00, 0x0f]
      /*ft_c_to_p=*/0x01,         // Must be in [0x01, 0xff]
      /*ft_p_to_c=*/0xff,         // Must be in [0x01, 0xff]
      /*max_pdu_c_to_p=*/0x0042,  // Must be in [0x0000, 0x00fb]
      /*max_pdu_p_to_c=*/0x00fb,  // Must be in [0x0000, 0x00fb]
      /*iso_interval=*/0x0222     // Must be in [0x0004, 0x0c80]
  );
}

static DynamicByteBuffer LECisEstablishedPacketWithDefaultValues(
    hci_spec::ConnectionHandle connection_handle) {
  return LECisEstablishedPacketWithStatus(
      pw::bluetooth::emboss::StatusCode::SUCCESS, connection_handle);
}

// We should be able to wait on multiple CIS requests simultaneously, as long as
// they do not have the identical CIG/CIS values.
TEST_F(IsoStreamManagerTest, MultipleCISAcceptRequests) {
  const CigCisIdentifier kId1(0x14, 0x04);
  const CigCisIdentifier kId2(0x14, 0x05);

  // We should not be waiting on these connections
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId1));
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId2));

  // Start waiting
  bool cb1_invoked, cb2_invoked;
  EXPECT_EQ(CallAcceptCis(kId1, &cb1_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId1));
  EXPECT_EQ(CallAcceptCis(kId2, &cb2_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId2));

  // When a duplicate request comes in, we should decline it but continue to
  // wait
  EXPECT_EQ(CallAcceptCis(kId1), AcceptCisStatus::kAlreadyExists);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId1));

  // When a matching request arrives (for kId2), we should accept it and stop
  // waiting on it
  auto le_accept_cis_packet =
      testing::LEAcceptCisRequestCommandPacket(kCisHandleId);
  auto le_accept_cis_complete_packet = testing::CommandCompletePacket(
      hci_spec::kLEAcceptCISRequest,
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_CMD_PACKET_OUT(
      test_device(), le_accept_cis_packet, &le_accept_cis_complete_packet);
  DynamicByteBuffer request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kCisHandleId, kId2.cig_id(), kId2.cis_id());
  test_device()->SendCommandChannelPacket(request_packet);
  RunUntilIdle();
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId1));
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId2));

  // Matching request arrives for kId1, accept it and stop waiting on it
  const hci_spec::ConnectionHandle kAltCisHandleId = kCisHandleId + 1;
  le_accept_cis_packet =
      testing::LEAcceptCisRequestCommandPacket(kAltCisHandleId);
  EXPECT_CMD_PACKET_OUT(
      test_device(), le_accept_cis_packet, &le_accept_cis_complete_packet);
  request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kAltCisHandleId, kId1.cig_id(), kId1.cis_id());
  test_device()->SendCommandChannelPacket(request_packet);
  RunUntilIdle();
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId1));

  // Establish the stream and make sure the correct callback is invoked
  DynamicByteBuffer le_cis_established_packet =
      LECisEstablishedPacketWithDefaultValues(kCisHandleId);
  test_device()->SendCommandChannelPacket(le_cis_established_packet);
  RunUntilIdle();
  EXPECT_FALSE(cb1_invoked);
  EXPECT_TRUE(cb2_invoked);

  // Establish the stream and make sure the correct callback is invoked
  le_cis_established_packet =
      LECisEstablishedPacketWithDefaultValues(kAltCisHandleId);
  test_device()->SendCommandChannelPacket(le_cis_established_packet);
  RunUntilIdle();
  EXPECT_TRUE(cb1_invoked);

  // Because we've already accepted the request, we should disallow any requests
  // that have the same CIG/CIS as an existing stream
  EXPECT_EQ(CallAcceptCis(kId1), AcceptCisStatus::kAlreadyExists);
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId1));
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId2));

  // If we close out the stream associated with kId1, we should now be able to
  // start waiting again
  ASSERT_EQ(iso_streams_.count(kId1), 1u);
  EXPECT_CMD_PACKET_OUT(test_device(),
                        testing::DisconnectPacket(kAltCisHandleId));
  iso_streams_[kId1]->Close();
  test_device()->SendCommandChannelPacket(
      testing::DisconnectionCompletePacket(kAltCisHandleId));
  RunUntilIdle();
  EXPECT_EQ(CallAcceptCis(kId1), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId1));
}

// We should be able to process channel disconnects, and detach the connection
// from the stream.
TEST_F(IsoStreamManagerTest, DisconnectCIS) {
  // A disconnect event outside of any CIS doesn't affect us.
  auto disconnect_packet = testing::DisconnectionCompletePacket(0x01);
  test_device()->SendCommandChannelPacket(disconnect_packet);
  RunUntilIdle();

  const CigCisIdentifier kId1(0x14, 0x04);

  // Set up an existing connection.
  auto le_accept_cis_complete_packet = testing::CommandCompletePacket(
      hci_spec::kLEAcceptCISRequest,
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  bool cb1_invoked;
  EXPECT_EQ(CallAcceptCis(kId1, &cb1_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId1));
  // Matching request arrives for kId1, accept it and stop waiting on it
  const hci_spec::ConnectionHandle kAltCisHandleId = kCisHandleId + 1;
  auto le_accept_cis_packet =
      testing::LEAcceptCisRequestCommandPacket(kAltCisHandleId);
  EXPECT_CMD_PACKET_OUT(
      test_device(), le_accept_cis_packet, &le_accept_cis_complete_packet);
  auto request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kAltCisHandleId, kId1.cig_id(), kId1.cis_id());
  test_device()->SendCommandChannelPacket(request_packet);
  RunUntilIdle();
  ASSERT_FALSE(iso_stream_manager()->HandlerRegistered(kId1));
  // Establish the stream and make sure the correct callback is invoked
  auto le_cis_established_packet =
      LECisEstablishedPacketWithDefaultValues(kAltCisHandleId);
  test_device()->SendCommandChannelPacket(le_cis_established_packet);
  RunUntilIdle();
  EXPECT_TRUE(cb1_invoked);

  // Disconnecting a non-CIS stream at this point is also harmless.
  test_device()->SendCommandChannelPacket(disconnect_packet);
  RunUntilIdle();

  // Disconnecting the CIS we have connected should have an effect.
  auto disconnect_cis_packet =
      testing::DisconnectionCompletePacket(kAltCisHandleId);
  test_device()->SendCommandChannelPacket(disconnect_cis_packet);
  RunUntilIdle();

  // Since we received a disconnect, the stream should not be alive anymore (it
  // was closed)
  ASSERT_EQ(iso_streams_.count(kId1), 1u);
  ASSERT_FALSE(iso_streams_[kId1].is_alive());

  // Disconnecting again is harmless as well, even if it's a repeat of the CIS
  // handle.
  test_device()->SendCommandChannelPacket(disconnect_cis_packet);
  RunUntilIdle();
}

TEST_F(IsoStreamManagerTest, CreateCisConfiguration) {
  const CigCisIdentifier kId(0x14, 0x04);
  const hci_spec::ConnectionHandle kCisHandle = 0x123;

  bool on_established_cb_called = false;
  bool on_closed_cb_called = false;

  IsoStream::WeakPtr stream = iso_stream_manager()->CreateCisConfiguration(
      kId,
      kCisHandle,
      [&](pw::bluetooth::emboss::StatusCode status,
          std::optional<WeakSelf<IsoStream>::WeakPtr> iso_weak_ptr,
          const std::optional<CisEstablishedParameters>& params) {
        on_established_cb_called = true;
        EXPECT_EQ(status, pw::bluetooth::emboss::StatusCode::SUCCESS);
        EXPECT_TRUE(iso_weak_ptr.has_value());
        EXPECT_TRUE(params.has_value());
      },
      [&]() { on_closed_cb_called = true; });

  ASSERT_TRUE(stream.is_alive());
  EXPECT_EQ(stream->cis_handle(), kCisHandle);

  DynamicByteBuffer le_cis_established_packet =
      LECisEstablishedPacketWithDefaultValues(kCisHandle);
  test_device()->SendCommandChannelPacket(le_cis_established_packet);
  RunUntilIdle();

  EXPECT_TRUE(on_established_cb_called);
  EXPECT_FALSE(on_closed_cb_called);
}

TEST_F(IsoStreamManagerTest,
       CentralCisConfigurationRegistersAndUnregistersWithIsoDataChannel) {
  const CigCisIdentifier kId(0x14, 0x04);
  const hci_spec::ConnectionHandle kCisHandle = 0x123;

  bool on_established_cb_called = false;
  bool on_closed_cb_called = false;

  IsoStream::WeakPtr stream = iso_stream_manager()->CreateCisConfiguration(
      kId,
      kCisHandle,
      [&](pw::bluetooth::emboss::StatusCode status,
          std::optional<WeakSelf<IsoStream>::WeakPtr> iso_weak_ptr,
          const std::optional<CisEstablishedParameters>& params) {
        on_established_cb_called = true;
        EXPECT_EQ(status, pw::bluetooth::emboss::StatusCode::SUCCESS);
        EXPECT_TRUE(iso_weak_ptr.has_value());
        EXPECT_TRUE(params.has_value());
      },
      [&]() { on_closed_cb_called = true; });

  ASSERT_TRUE(stream.is_alive());
  EXPECT_EQ(stream->cis_handle(), kCisHandle);

  // Prior to successful establishment, the connection should NOT be registered
  // with IsoDataChannel.
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());

  // Establish the stream
  DynamicByteBuffer le_cis_established_packet =
      LECisEstablishedPacketWithDefaultValues(kCisHandle);
  test_device()->SendCommandChannelPacket(le_cis_established_packet);
  RunUntilIdle();

  EXPECT_TRUE(on_established_cb_called);
  EXPECT_FALSE(on_closed_cb_called);

  // Now that the CIS is successfully established, the connection MUST be
  // registered.
  EXPECT_TRUE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_EQ(iso_stream_manager()->registered_handles().count(kCisHandle), 1u);

  // Close the stream (which will trigger a Disconnect command to the mock
  // controller)
  EXPECT_CMD_PACKET_OUT(test_device(), testing::DisconnectPacket(kCisHandle));
  stream->Close();
  test_device()->SendCommandChannelPacket(
      testing::DisconnectionCompletePacket(kCisHandle));
  RunUntilIdle();

  EXPECT_TRUE(on_closed_cb_called);

  // Since the stream has been closed, the connection should have been
  // unregistered.
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());
}

TEST_F(IsoStreamManagerTest,
       CentralCisConfigurationDoesNotRegisterOnEstablishmentFailure) {
  const CigCisIdentifier kId(0x14, 0x04);
  const hci_spec::ConnectionHandle kCisHandle = 0x123;

  bool on_established_cb_called = false;
  bool on_closed_cb_called = false;

  IsoStream::WeakPtr stream = iso_stream_manager()->CreateCisConfiguration(
      kId,
      kCisHandle,
      [&](pw::bluetooth::emboss::StatusCode status,
          std::optional<WeakSelf<IsoStream>::WeakPtr> iso_weak_ptr,
          const std::optional<CisEstablishedParameters>& params) {
        on_established_cb_called = true;
        EXPECT_EQ(status,
                  pw::bluetooth::emboss::StatusCode::
                      CONNECTION_FAILED_TO_BE_ESTABLISHED);
        EXPECT_FALSE(iso_weak_ptr.has_value());
        EXPECT_FALSE(params.has_value());
      },
      [&]() { on_closed_cb_called = true; });

  ASSERT_TRUE(stream.is_alive());
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());

  // Establish failed
  DynamicByteBuffer packet = LECisEstablishedPacketWithStatus(
      pw::bluetooth::emboss::StatusCode::CONNECTION_FAILED_TO_BE_ESTABLISHED,
      kCisHandle);
  test_device()->SendCommandChannelPacket(packet);
  RunUntilIdle();

  EXPECT_TRUE(on_established_cb_called);
  EXPECT_TRUE(on_closed_cb_called);

  // Connection was never registered.
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());
}

TEST_F(IsoStreamManagerTest,
       CentralCisConfigurationClosedBeforeEstablishmentDoesNotUnregister) {
  const CigCisIdentifier kId(0x14, 0x04);
  const hci_spec::ConnectionHandle kCisHandle = 0x123;

  bool on_established_cb_called = false;
  bool on_closed_cb_called = false;

  IsoStream::WeakPtr stream = iso_stream_manager()->CreateCisConfiguration(
      kId,
      kCisHandle,
      [&](pw::bluetooth::emboss::StatusCode,
          std::optional<WeakSelf<IsoStream>::WeakPtr>,
          const std::optional<CisEstablishedParameters>&) {
        on_established_cb_called = true;
      },
      [&]() { on_closed_cb_called = true; });

  ASSERT_TRUE(stream.is_alive());
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());

  // Close before establishment
  stream->Close();
  RunUntilIdle();

  EXPECT_FALSE(on_established_cb_called);
  EXPECT_TRUE(on_closed_cb_called);

  // Connection was never registered.
  EXPECT_FALSE(iso_stream_manager()->IsConnectionRegistered(kCisHandle));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());
}

TEST_F(IsoStreamManagerTest, AcceptCisFailsWhenNotPeripheral) {
  // Create an IsoStreamManager without an ACL connection handle (Central role)
  auto central_manager = IsoStreamManager::CreateCentral(
      transport()->GetWeakPtr(), dispatcher(), lease_provider());

  const CigCisIdentifier kId(0x14, 0x04);

  // AcceptCis should fail immediately with kNotPeripheral
  AcceptCisStatus status = central_manager->AcceptCis(
      kId,
      [](pw::bluetooth::emboss::StatusCode,
         std::optional<WeakSelf<IsoStream>::WeakPtr>,
         const std::optional<CisEstablishedParameters>&) {});

  EXPECT_EQ(status, AcceptCisStatus::kNotPeripheral);
}

TEST_F(IsoStreamManagerTest,
       CisEstablishedFailureBeforeCommandResponseDoesNotCrash) {
  const CigCisIdentifier kId(0x14, 0x04);

  bool cb_invoked = false;
  EXPECT_EQ(CallAcceptCis(kId, &cb_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kId));

  auto le_accept_cis_packet =
      testing::LEAcceptCisRequestCommandPacket(kCisHandleId);
  auto le_cis_established_fail_packet = LECisEstablishedPacketWithStatus(
      pw::bluetooth::emboss::StatusCode::UNSPECIFIED_ERROR, kCisHandleId);
  auto le_accept_cis_status_packet =
      testing::CommandStatusPacket(hci_spec::kLEAcceptCISRequest,
                                   pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Controller sends failed CIS established subevent BEFORE command status.
  EXPECT_CMD_PACKET_OUT(test_device(),
                        le_accept_cis_packet,
                        &le_cis_established_fail_packet,
                        &le_accept_cis_status_packet);

  DynamicByteBuffer request_packet = testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kCisHandleId, kId.cig_id(), kId.cis_id());
  test_device()->SendCommandChannelPacket(request_packet);
  RunUntilIdle();

  EXPECT_TRUE(cb_invoked);
}

TEST_F(IsoStreamManagerTest, TruncatedCisRequestIgnored) {
  bool cb_invoked = false;
  EXPECT_EQ(CallAcceptCis(kCigCisId, &cb_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kCigCisId));

  // Truncated HCI_LE_CIS_Request event: contains the subevent code but is
  // shorter than LECISRequestSubeventView::SizeInBytes().
  const StaticByteBuffer kTruncatedEvent(
      hci_spec::kLEMetaEventCode,
      0x02,  // parameter_total_size (truncated; expected 7)
      hci_spec::kLECISRequestSubeventCode,
      0x00);
  test_device()->SendCommandChannelPacket(kTruncatedEvent);
  RunUntilIdle();

  EXPECT_FALSE(cb_invoked);
  EXPECT_TRUE(iso_stream_manager()->HandlerRegistered(kCigCisId));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());
}

TEST_F(IsoStreamManagerTest, OutOfRangeCisRequestFieldsIgnored) {
  bool cb_invoked = false;
  EXPECT_EQ(CallAcceptCis(kCigCisId, &cb_invoked), AcceptCisStatus::kSuccess);
  ASSERT_TRUE(iso_stream_manager()->HandlerRegistered(kCigCisId));

  // None of these malformed events should crash or trigger
  // LE_Accept_CIS_Request or LE_Reject_CIS_Request commands on the mock
  // controller.

  // Out-of-range ACL_Connection_Handle (> 0x0EFF).
  test_device()->SendCommandChannelPacket(testing::LECisRequestEventPacket(
      /*acl_connection_handle=*/0x0F00, kCisHandleId, kCigId, kCisId));
  RunUntilIdle();

  // Out-of-range CIS_Connection_Handle (> 0x0EFF) matching a registered
  // handler.
  test_device()->SendCommandChannelPacket(
      testing::LECisRequestEventPacket(kAclConnectionHandleId1,
                                       /*cis_connection_handle=*/0x0F00,
                                       kCigId,
                                       kCisId));
  RunUntilIdle();

  // Out-of-range CIS_Connection_Handle (> 0x0EFF) with no registered handler
  // (would otherwise trigger LE_Reject_CIS_Request).
  test_device()->SendCommandChannelPacket(
      testing::LECisRequestEventPacket(kAclConnectionHandleId1,
                                       /*cis_connection_handle=*/0x0F00,
                                       kCigId,
                                       kCisId + 1));
  RunUntilIdle();

  // Out-of-range CIG_ID (> 0xEF).
  test_device()->SendCommandChannelPacket(testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kCisHandleId, /*cig_id=*/0xF0, kCisId));
  RunUntilIdle();

  // Out-of-range CIS_ID (> 0xEF).
  test_device()->SendCommandChannelPacket(testing::LECisRequestEventPacket(
      kAclConnectionHandleId1, kCisHandleId, kCigId, /*cis_id=*/0xF0));
  RunUntilIdle();

  EXPECT_FALSE(cb_invoked);
  EXPECT_TRUE(iso_stream_manager()->HandlerRegistered(kCigCisId));
  EXPECT_TRUE(iso_stream_manager()->registered_handles().empty());
}

}  // namespace bt::iso

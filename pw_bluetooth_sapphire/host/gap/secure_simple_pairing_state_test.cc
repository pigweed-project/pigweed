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

// inclusive-language: disable

#include "pw_bluetooth_sapphire/internal/host/gap/secure_simple_pairing_state.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "pw_bluetooth_sapphire/internal/host/gap/fake_pairing_delegate.h"
#include "pw_bluetooth_sapphire/internal/host/gap/peer_cache.h"
#include "pw_bluetooth_sapphire/internal/host/hci/fake_bredr_connection.h"
#include "pw_bluetooth_sapphire/internal/host/sm/test_security_manager.h"
#include "pw_bluetooth_sapphire/internal/host/sm/types.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_peer.h"
#include "pw_bluetooth_sapphire/internal/host/testing/gtest_helpers.h"
#include "pw_bluetooth_sapphire/internal/host/testing/inspect.h"
#include "pw_bluetooth_sapphire/internal/host/testing/inspect_util.h"
#include "pw_bluetooth_sapphire/internal/host/testing/mock_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"
#include "pw_bluetooth_sapphire/internal/host/transport/error.h"

namespace bt::gap {
namespace {

using namespace inspect::testing;

using hci::testing::FakeBrEdrConnection;
using hci_spec::kUserConfirmationRequestEventCode;
using hci_spec::kUserPasskeyNotificationEventCode;
using hci_spec::kUserPasskeyRequestEventCode;
using pw::bluetooth::emboss::AuthenticationRequirements;
using pw::bluetooth::emboss::IoCapability;

const DeviceAddress kLEIdentityAddress(DeviceAddress::Type::kLEPublic,
                                       {0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA});
const UInt128 kIrk = UInt128::FromLittleEndian(
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15});
const bt::sm::LTK kLtk(sm::SecurityProperties(/*encrypted=*/true,
                                              /*authenticated=*/true,
                                              /*secure_connections=*/true,
                                              sm::kMaxEncryptionKeySize),
                       hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));

const hci_spec::ConnectionHandle kTestHandle(0x0A0B);
const DeviceAddress kLocalAddress(DeviceAddress::Type::kBREDR,
                                  {0x22, 0x11, 0x00, 0xCC, 0xBB, 0xAA});
const DeviceAddress kPeerAddress(DeviceAddress::Type::kBREDR,
                                 {0x99, 0x88, 0x77, 0xFF, 0xEE, 0xDD});
const auto kTestLocalIoCap = sm::IOCapability::kDisplayYesNo;
const auto kTestPeerIoCap = IoCapability::DISPLAY_ONLY;
const uint32_t kTestPasskey = 123456;
const auto kTestLinkKeyValue = UInt128::FromLittleEndian({0x00,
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
                                                          0x01});
const hci_spec::LinkKey kTestLinkKey(kTestLinkKeyValue, 0, 0);
const auto kTestUnauthenticatedLinkKeyType192 =
    hci_spec::LinkKeyType::kUnauthenticatedCombination192;
const auto kTestAuthenticatedLinkKeyType192 =
    hci_spec::LinkKeyType::kAuthenticatedCombination192;
const auto kTestUnauthenticatedLinkKeyType256 =
    hci_spec::LinkKeyType::kUnauthenticatedCombination256;
const auto kTestLegacyLinkKeyType = hci_spec::LinkKeyType::kCombination;
const auto kTestChangedLinkKeyType = hci_spec::LinkKeyType::kChangedCombination;
const BrEdrSecurityRequirements kNoSecurityRequirements{
    .authentication = false, .secure_connections = false};
const StaticByteBuffer kTestReadEncryptionKeySizeCmd(0x08,
                                                     0x14,  // opcode
                                                     0x02,  // parameter size
                                                     0x0B,
                                                     0x0A  // handle: 0x0A0B
);
const StaticByteBuffer kTestKeySizeComplete(0x0E,  // Command Complete
                                            0x07,  // parameters total size
                                            0xFF,  // num command packets
                                            0x08,
                                            0x14,  // opcode
                                            0x00,  // status: SUCCESS
                                            0x0B,
                                            0x0A,  // handle: 0x0A0B
                                            sm::kMaxEncryptionKeySize);

void NoOpStatusCallback(hci_spec::ConnectionHandle, hci::Result<>) {}
void NoOpUserConfirmationCallback(bool) {}
void NoOpUserPasskeyCallback(std::optional<uint32_t>) {}

class NoOpPairingDelegate final : public PairingDelegate {
 public:
  NoOpPairingDelegate(sm::IOCapability io_capability)
      : io_capability_(io_capability), weak_self_(this) {}

  PairingDelegate::WeakPtr GetWeakPtr() { return weak_self_.GetWeakPtr(); }

  // PairingDelegate overrides that do nothing.
  ~NoOpPairingDelegate() override = default;
  sm::IOCapability io_capability() const override { return io_capability_; }
  void CompletePairing(PeerId, sm::Result<>) override {}
  void ConfirmPairing(PeerId, ConfirmCallback) override {}
  void DisplayPasskey(PeerId,
                      uint32_t,
                      DisplayMethod,
                      ConfirmCallback) override {}
  void RequestPasskey(PeerId, PasskeyResponseCallback) override {}

 private:
  const sm::IOCapability io_capability_;
  WeakSelf<PairingDelegate> weak_self_;
};

using TestBase = testing::FakeDispatcherControllerTest<testing::MockController>;
class PairingStateTest : public TestBase, public hci::LocalAddressDelegate {
 public:
  PairingStateTest() = default;
  ~PairingStateTest() override = default;

  void SetUp() override {
    TestBase::SetUp();
    InitializeACLDataChannel();

    peer_cache_ = std::make_unique<PeerCache>(dispatcher());
    peer_ = peer_cache_->NewPeer(kPeerAddress, /*connectable=*/true);

    auth_request_count_ = 0;
    send_auth_request_callback_ = [this]() { auth_request_count_++; };

    connection_ = MakeFakeConnection();
  }

  void TearDown() override {
    peer_ = nullptr;
    peer_cache_ = nullptr;

    EXPECT_CMD_PACKET_OUT(test_device(),
                          testing::DisconnectPacket(kTestHandle));
    connection_.reset();

    TestBase::TearDown();
  }

  fit::closure MakeAuthRequestCallback() {
    return send_auth_request_callback_.share();
  }

  std::unique_ptr<FakeBrEdrConnection> MakeFakeConnection() {
    return std::make_unique<FakeBrEdrConnection>(
        kTestHandle,
        kLocalAddress,
        kPeerAddress,
        pw::bluetooth::emboss::ConnectionRole::CENTRAL,
        transport()->GetWeakPtr(),
        dispatcher());
  }

  FakeBrEdrConnection* connection() const { return connection_.get(); }
  PeerCache* peer_cache() const { return peer_cache_.get(); }
  Peer* peer() const { return peer_; }
  size_t auth_request_count() const { return auth_request_count_; }
  sm::testing::TestSecurityManagerFactory* sm_factory() {
    return &security_manager_factory_;
  }
  sm::BrEdrSecurityManagerFactory sm_factory_func() {
    return fit::bind_member<
        &sm::testing::TestSecurityManagerFactory::CreateBrEdr>(sm_factory());
  }

 private:
  // LocalAddressDelegate overrides:
  std::optional<UInt128> irk() const override { return kIrk; }
  DeviceAddress identity_address() const override { return kLEIdentityAddress; }
  std::optional<DeviceAddress> CurrentLocalAddress(
      std::optional<DeviceAddress::Type>) const override {
    ADD_FAILURE();
    return std::nullopt;
  }
  void EnsureLocalAddress(std::optional<DeviceAddress::Type>,
                          AddressCallback) override {
    ADD_FAILURE();
  }

  std::unique_ptr<PeerCache> peer_cache_;
  Peer* peer_;
  size_t auth_request_count_;
  fit::closure send_auth_request_callback_;
  sm::testing::TestSecurityManagerFactory security_manager_factory_;
  std::unique_ptr<FakeBrEdrConnection> connection_;
};

class PairingStateDeathTest : public PairingStateTest {};

TEST_F(PairingStateTest, PairingStateStartsAsResponder) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(PairingStateTest, PairingStateRemainsResponderAfterPeerIoCapResponse) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_EQ(0u, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(PairingStateTest,
       PairingStateBecomesInitiatorAfterLocalPairingInitiated) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(1u, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PairingStateSendsAuthenticationRequestOnceForDuplicateRequest) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(1u, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(1u, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());
}

TEST_F(
    PairingStateTest,
    PairingStateRemainsResponderIfPairingInitiatedWhileResponderPairingInProgress) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
  ASSERT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(0u, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(PairingStateTest, StatusCallbackMayDestroyPairingState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  std::unique_ptr<SecureSimplePairingState> pairing_state;
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the SecureSimplePairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_cb,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Unexpected event that should cause the status callback to be called with an
  // error.
  pairing_state->OnUserPasskeyNotification(kTestPasskey);

  EXPECT_TRUE(cb_called);
}

TEST_F(PairingStateTest, InitiatorCallbackMayDestroyPairingState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  std::unique_ptr<SecureSimplePairingState> pairing_state =
      std::make_unique<SecureSimplePairingState>(
          peer()->GetWeakPtr(),
          pairing_delegate.GetWeakPtr(),
          connection()->GetWeakPtr(),
          /*outgoing_connection=*/false,
          MakeAuthRequestCallback(),
          NoOpStatusCallback,
          /*low_energy_address_delegate=*/this,
          /*controller_remote_public_key_validation_supported=*/true,
          sm_factory_func(),
          dispatcher());
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the SecureSimplePairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };
  pairing_state->InitiatePairing(kNoSecurityRequirements, status_cb);

  // Unexpected event that should cause the status callback to be called with an
  // error.
  pairing_state->OnUserPasskeyNotification(kTestPasskey);

  EXPECT_TRUE(cb_called);
}

class StartEncryptionFailsConnection : public hci::BrEdrConnection {
 public:
  StartEncryptionFailsConnection(hci_spec::ConnectionHandle handle,
                                 const DeviceAddress& local_address,
                                 const DeviceAddress& peer_address,
                                 pw::bluetooth::emboss::ConnectionRole role,
                                 const hci::Transport::WeakPtr& hci,
                                 pw::async::Dispatcher& dispatcher)
      : BrEdrConnection(
            handle, local_address, peer_address, role, hci, dispatcher) {}
  bool StartEncryption() override { return false; }
};

// This test was failing with ASAN (see b/512561259).
TEST_F(PairingStateTest, EnableEncryptionFailureMayDestroyPairingState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  auto fail_connection = std::make_unique<StartEncryptionFailsConnection>(
      kTestHandle,
      kLocalAddress,
      kPeerAddress,
      pw::bluetooth::emboss::ConnectionRole::CENTRAL,
      transport()->GetWeakPtr(),
      dispatcher());

  std::unique_ptr<SecureSimplePairingState> pairing_state;
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the SecureSimplePairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      fail_connection->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_cb,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine as pairing responder.
  pairing_state->OnIoCapabilityResponse(kTestPeerIoCap);
  static_cast<void>(pairing_state->OnIoCapabilityRequest());
  pairing_state->OnUserConfirmationRequest(kTestPasskey,
                                           NoOpUserConfirmationCallback);
  pairing_state->OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Failure to enable encryption during link key notification should make
  // status callback get called with an error.
  EXPECT_FALSE(pairing_state->OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

  EXPECT_TRUE(cb_called);
}

// Test helper to inspect StatusCallback invocations.
class TestStatusHandler final {
 public:
  auto MakeStatusCallback() {
    return [this](hci_spec::ConnectionHandle handle, hci::Result<> status) {
      call_count_++;
      handle_ = handle;
      status_ = status;
    };
  }

  auto call_count() const { return call_count_; }

  // Returns std::nullopt if |call_count() < 1|, otherwise values from the most
  // recent callback invocation.
  auto& handle() const { return handle_; }
  auto& status() const { return status_; }

 private:
  int call_count_ = 0;
  std::optional<hci_spec::ConnectionHandle> handle_;
  std::optional<hci::Result<>> status_;
};

TEST_F(PairingStateTest, TestStatusHandlerTracksStatusCallbackInvocations) {
  TestStatusHandler handler;
  EXPECT_EQ(0, handler.call_count());
  EXPECT_FALSE(handler.status());

  SecureSimplePairingState::StatusCallback status_cb =
      handler.MakeStatusCallback();
  EXPECT_EQ(0, handler.call_count());
  EXPECT_FALSE(handler.status());

  status_cb(hci_spec::ConnectionHandle(0x0A0B),
            ToResult(pw::bluetooth::emboss::StatusCode::PAIRING_NOT_ALLOWED));
  EXPECT_EQ(1, handler.call_count());
  ASSERT_TRUE(handler.handle());
  EXPECT_EQ(hci_spec::ConnectionHandle(0x0A0B), *handler.handle());
  ASSERT_TRUE(handler.status());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PAIRING_NOT_ALLOWED),
            *handler.status());
}

TEST_F(PairingStateTest,
       InitiatingPairingAfterErrorTriggersStatusCallbackWithError) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler link_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Unexpected event that should cause the status callback to be called with an
  // error.
  pairing_state.OnUserPasskeyNotification(kTestPasskey);

  EXPECT_EQ(1, link_status_handler.call_count());
  ASSERT_TRUE(link_status_handler.handle());
  EXPECT_EQ(kTestHandle, *link_status_handler.handle());
  ASSERT_TRUE(link_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *link_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  // Try to initiate pairing again.
  TestStatusHandler pairing_status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                pairing_status_handler.MakeStatusCallback());

  // The status callback for pairing attempts made after a pairing failure
  // should be rejected as canceled.
  EXPECT_EQ(1, pairing_status_handler.call_count());
  ASSERT_TRUE(pairing_status_handler.handle());
  EXPECT_EQ(kTestHandle, *pairing_status_handler.handle());
  ASSERT_TRUE(pairing_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kCanceled), *pairing_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       UnexpectedEncryptionChangeDoesNotTriggerStatusCallback) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);

  ASSERT_EQ(0, connection()->start_encryption_count());
  ASSERT_EQ(0, status_handler.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest, PeerMayNotChangeLinkKeyWithoutCurrentKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  ASSERT_FALSE(connection()->ltk().has_value());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, PeerMayChangeLinkKeyWhenInIdleState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  connection()->set_link_key(hci_spec::LinkKey(UInt128(), 0, 0),
                             kTestAuthenticatedLinkKeyType192);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk().value().value());
  // The link keeps the type of the replaced key.
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestAuthenticatedLinkKeyType192, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PeerMayNotChangeNonSecureConnectionsLinkKeyInSecureConnectionsOnlyMode) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  const UInt128 kCurrentKey = UInt128::FromLittleEndian({0x01});
  connection()->set_link_key(hci_spec::LinkKey(kCurrentKey, 0, 0),
                             kTestAuthenticatedLinkKeyType192);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kCurrentKey, connection()->ltk().value().value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest,
       PeerMayChangeSecureConnectionsLinkKeyInSecureConnectionsOnlyMode) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  connection()->set_link_key(
      hci_spec::LinkKey(UInt128(), 0, 0),
      hci_spec::LinkKeyType::kAuthenticatedCombination256);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk().value().value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(hci_spec::LinkKeyType::kAuthenticatedCombination256,
            connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest, PeerMayNotChangeLinkKeyDuringPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance to kWaitLinkKey as responder.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, PeerMayChangeLinkKeyWhileWaitingForLePairing) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;
  TestStatusHandler request_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  connection()->set_link_key(hci_spec::LinkKey(UInt128(), 0, 0),
                             kTestAuthenticatedLinkKeyType192);

  // With no encryption key size known, the request is queued behind the
  // in-progress LE pairing.
  std::optional<Peer::PairingToken> le_token =
      peer()->MutLe().RegisterPairing();
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                request_status_handler.MakeStatusCallback());
  RunUntilIdle();
  ASSERT_EQ(0u, auth_request_count());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk().value().value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestAuthenticatedLinkKeyType192, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(0, request_status_handler.call_count());

  // The queued request still starts once LE pairing completes.
  le_token.reset();
  EXPECT_EQ(1u, auth_request_count());
}

TEST_F(PairingStateTest, PeerMayNotChangeLinkKeyInFailedState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  const UInt128 kCurrentKey = UInt128::FromLittleEndian({0x01});
  connection()->set_link_key(hci_spec::LinkKey(kCurrentKey, 0, 0),
                             kTestAuthenticatedLinkKeyType192);

  // A Debug Combination key moves the pairing state to kFailed.
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, hci_spec::LinkKeyType::kDebugCombination));
  ASSERT_EQ(1, status_handler.call_count());

  // Not pairing, but not idle either, so the key change is unexpected.
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kCurrentKey, connection()->ltk().value().value());
  EXPECT_EQ(2, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *status_handler.status());
}

// Inject events that occur during the course of a successful pairing as an
// initiator, but not including enabling link encryption.
void AdvanceToEncryptionAsInitiator(SecureSimplePairingState* pairing_state) {
  static_cast<void>(pairing_state->OnLinkKeyRequest());
  static_cast<void>(pairing_state->OnIoCapabilityRequest());
  pairing_state->OnIoCapabilityResponse(kTestPeerIoCap);
  pairing_state->OnUserConfirmationRequest(kTestPasskey,
                                           NoOpUserConfirmationCallback);
  pairing_state->OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state->OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  pairing_state->OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
}

TEST_F(PairingStateTest,
       PeerMayChangeLinkKeyWhileWaitingForEncryptionOnBondedReconnect) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  const UInt128 kOriginalKeyValue = UInt128::FromLittleEndian({0xAA});
  const UInt128 kChangedKeyValue = UInt128::FromLittleEndian({0xBB});
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestAuthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              hci_spec::LinkKey(kOriginalKeyValue, 0, 0))));

  // As responder, reply to the peer's Link Key Request with the recalled key
  // and wait for the peer to enable encryption.
  ASSERT_EQ(hci_spec::LinkKey(kOriginalKeyValue, 0, 0),
            pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, connection()->start_encryption_count());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  // The peer changes the link key after authenticating with the recalled
  // key, but before encryption is enabled.
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kChangedKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kChangedKeyValue, connection()->ltk().value().value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestAuthenticatedLinkKeyType192, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // The peer enables encryption, which completes pairing.
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PeerMayChangeLinkKeyWhileWaitingForEncryptionAfterFreshPairing) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  const UInt128 kOriginalKeyValue = UInt128::FromLittleEndian({0xAA});
  const UInt128 kChangedKeyValue = UInt128::FromLittleEndian({0xBB});

  // As responder, complete Simple Pairing and enable encryption after the new
  // link key arrives.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_TRUE(pairing_state.OnLinkKeyNotification(
      kOriginalKeyValue, kTestAuthenticatedLinkKeyType192));
  ASSERT_EQ(1, connection()->start_encryption_count());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  // The peer changes the link key after pairing, but before encryption is
  // enabled.
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kChangedKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kChangedKeyValue, connection()->ltk().value().value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestAuthenticatedLinkKeyType192, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // Encryption that we requested after pairing is enabled, which completes
  // pairing.
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest, SuccessfulEncryptionChangeTriggersStatusCallback) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  AdvanceToEncryptionAsInitiator(&pairing_state);

  ASSERT_EQ(0, status_handler.call_count());

  EXPECT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest, EncryptionChangeErrorTriggersStatusCallbackWithError) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  static_cast<void>(pairing_state.InitiatePairing(kNoSecurityRequirements,
                                                  NoOpStatusCallback));
  AdvanceToEncryptionAsInitiator(&pairing_state);

  ASSERT_EQ(0, status_handler.call_count());

  EXPECT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(
      fit::error(Error(HostError::kInsufficientSecurity)));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest,
       EncryptionChangeToDisabledTriggersStatusCallbackWithError) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  AdvanceToEncryptionAsInitiator(&pairing_state);

  ASSERT_EQ(0, status_handler.call_count());

  EXPECT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(fit::ok(false));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(PairingStateTest, EncryptionChangeToEnableCallsInitiatorCallbacks) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  TestStatusHandler status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_TRUE(pairing_state.initiator());

  // Try to initiate pairing while pairing is in progress.
  TestStatusHandler status_handler_1;
  static_cast<void>(pairing_state.InitiatePairing(
      kNoSecurityRequirements, status_handler_1.MakeStatusCallback()));

  EXPECT_TRUE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler_0.call_count());
  ASSERT_EQ(0, status_handler_1.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler_0.call_count());
  EXPECT_EQ(1, status_handler_1.call_count());
  ASSERT_TRUE(status_handler_0.handle());
  EXPECT_EQ(kTestHandle, *status_handler_0.handle());
  ASSERT_TRUE(status_handler_0.status());
  EXPECT_EQ(fit::ok(), *status_handler_0.status());
  ASSERT_TRUE(status_handler_1.handle());
  EXPECT_EQ(kTestHandle, *status_handler_1.handle());
  ASSERT_TRUE(status_handler_1.status());
  EXPECT_EQ(fit::ok(), *status_handler_1.status());

  // Errors for a new pairing shouldn't invoke the initiators' callbacks.
  pairing_state.OnUserPasskeyNotification(kTestPasskey);
  EXPECT_EQ(1, status_handler_0.call_count());
  EXPECT_EQ(1, status_handler_1.call_count());
}

TEST_F(PairingStateTest, InitiatingPairingOnResponderWaitsForPairingToFinish) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine as pairing responder.
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);

  // Try to initiate pairing while pairing is in progress.
  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  // Keep advancing state machine.
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

  EXPECT_FALSE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler.call_count());

  // The attempt to initiate pairing should have its status callback notified.
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  // Errors for a new pairing shouldn't invoke the attempted initiator's
  // callback.
  pairing_state.OnUserPasskeyNotification(kTestPasskey);
  EXPECT_EQ(1, status_handler.call_count());
}

TEST_F(PairingStateTest, UnresolvedPairingCallbackIsCalledOnDestruction) {
  TestStatusHandler overall_status, request_status;
  {
    NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

    SecureSimplePairingState pairing_state(
        peer()->GetWeakPtr(),
        pairing_delegate.GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/false,
        MakeAuthRequestCallback(),
        overall_status.MakeStatusCallback(),
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());

    // Advance state machine as pairing responder.
    pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
    ASSERT_FALSE(pairing_state.initiator());
    static_cast<void>(pairing_state.OnIoCapabilityRequest());
    pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);

    // Try to initiate pairing while pairing is in progress.
    pairing_state.InitiatePairing(kNoSecurityRequirements,
                                  request_status.MakeStatusCallback());
    EXPECT_FALSE(pairing_state.initiator());

    // Keep advancing state machine.
    pairing_state.OnSimplePairingComplete(
        pw::bluetooth::emboss::StatusCode::SUCCESS);
    EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
        kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

    // as pairing_state falls out of scope, we expect additional pairing
    // callbacks to be called
    ASSERT_EQ(0, overall_status.call_count());
    ASSERT_EQ(0, request_status.call_count());
  }

  ASSERT_EQ(0, overall_status.call_count());

  ASSERT_EQ(1, request_status.call_count());
  ASSERT_TRUE(request_status.handle());
  EXPECT_EQ(kTestHandle, *request_status.handle());
  EXPECT_EQ(ToResult(HostError::kLinkDisconnected), *request_status.status());
}

TEST_F(PairingStateTest,
       InitiatorPairingStateRejectsIoCapReqWithoutPairingDelegate) {
  TestStatusHandler owner_status_handler;
  TestStatusHandler initiator_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      PairingDelegate::WeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      owner_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine to Initiator Waiting IOCap Request
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_TRUE(pairing_state.initiator());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
  // We should permit the pairing state machine to continue even without a
  // PairingDelegate, as we may have an existing bond to restore, which can be
  // done without a PairingDelegate.
  EXPECT_EQ(0, owner_status_handler.call_count());
  EXPECT_EQ(0, initiator_status_handler.call_count());
  // We will only start the pairing process if there is no stored bond
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  // We expect to be notified that there are no IOCapabilities, as there is no
  // PairingDelegate to provide them
  EXPECT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
  // All callbacks should be notified of pairing failure
  EXPECT_EQ(1, owner_status_handler.call_count());
  EXPECT_EQ(1, initiator_status_handler.call_count());
  ASSERT_TRUE(initiator_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kNotReady), *initiator_status_handler.status());
  EXPECT_EQ(initiator_status_handler.status(), owner_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       ResponderPairingStateRejectsIoCapReqWithoutPairingDelegate) {
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      PairingDelegate::WeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine to Responder Waiting IOCap Request
  pairing_state.OnIoCapabilityResponse(
      pw::bluetooth::emboss::IoCapability::DISPLAY_YES_NO);
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // We expect to be notified that there are no IOCapabilities, as there is no
  // PairingDelegate to provide them.
  EXPECT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
  // All callbacks should be notified of pairing failure
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest, UnexpectedLinkKeyAuthenticationRaisesError) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Provide an authenticated link key when this should have resulted in an
  // unauthenticated link key
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, LegacyPairingLinkKeyRaisesError) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Provide a legacy pairing link key type.
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestLegacyLinkKeyType));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, PairingSetsConnectionLinkKey) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  ASSERT_FALSE(connection()->ltk());
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  ASSERT_TRUE(connection()->ltk());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       SecureConnectionsRequiresSecureConnectionsLinkKeySuccess) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Set peer lmp_features: Secure Connections (Host Support)
  peer()->SetFeaturePage(
      1u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsHostSupport));

  // Set peer lmp_features: Secure Connections (Controller Support)
  peer()->SetFeaturePage(
      2u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsControllerSupport));

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // Ensure that P-256 authenticated link key was provided
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      kTestUnauthenticatedLinkKeyType256,
      /*local_secure_connections_supported=*/true));

  ASSERT_TRUE(connection()->ltk());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());

  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SecureConnectionsRequiresSecureConnectionsLinkKeyFail) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Set peer lmp_features: Secure Connections (Host Support)
  peer()->SetFeaturePage(
      1u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsHostSupport));

  // Set peer lmp_features: Secure Connections (Controller Support)
  peer()->SetFeaturePage(
      2u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsControllerSupport));

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Provide P-192 authenticated link key when this should have resulted in an
  // P-256 link key
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      kTestUnauthenticatedLinkKeyType192,
      /*local_secure_connections_supported=*/true));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest,
       NumericComparisonPairingComparesPasskeyOnInitiatorDisplayYesNoSide) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);

  pairing_delegate.SetDisplayPasskeyCallback(
      [this](PeerId peer_id,
             uint32_t value,
             PairingDelegate::DisplayMethod method,
             auto cb) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(kTestPasskey, value);
        EXPECT_EQ(PairingDelegate::DisplayMethod::kComparison, method);
        ASSERT_TRUE(cb);
        cb(true);
      });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       NumericComparisonPairingComparesPasskeyOnResponderDisplayYesNoSide) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetDisplayPasskeyCallback(
      [this](PeerId peer_id,
             uint32_t value,
             PairingDelegate::DisplayMethod method,
             auto cb) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(kTestPasskey, value);
        EXPECT_EQ(PairingDelegate::DisplayMethod::kComparison, method);
        ASSERT_TRUE(cb);
        cb(true);
      });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

// Core Spec v5.0, Vol 3, Part C, Section 5.2.2.6 calls this "Numeric Comparison
// with automatic confirmation on device B only and Yes/No confirmation on
// whether to pair on device A. Device A does not show the confirmation value."
// and it should result in user consent.
TEST_F(PairingStateTest,
       NumericComparisonWithoutValueRequestsConsentFromDisplayYesNoSide) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(true);
  });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest, PasskeyEntryPairingDisplaysPasskeyToDisplayOnlySide) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::KEYBOARD_ONLY);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::DISPLAY_ONLY, *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetDisplayPasskeyCallback(
      [this](PeerId peer_id,
             uint32_t value,
             PairingDelegate::DisplayMethod method,
             auto cb) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(kTestPasskey, value);
        EXPECT_EQ(PairingDelegate::DisplayMethod::kPeerEntry, method);
        EXPECT_TRUE(cb);
      });
  pairing_state.OnUserPasskeyNotification(kTestPasskey);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       PasskeyEntryPairingRequestsPasskeyFromKeyboardOnlySide) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY,
            *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestPasskey);
  });
  bool cb_called = false;
  std::optional<uint32_t> passkey;
  auto passkey_cb = [&cb_called,
                     &passkey](std::optional<uint32_t> pairing_state_passkey) {
    cb_called = true;
    passkey = pairing_state_passkey;
  };

  pairing_state.OnUserPasskeyRequest(std::move(passkey_cb));
  EXPECT_TRUE(cb_called);
  ASSERT_TRUE(passkey);
  EXPECT_EQ(kTestPasskey, *passkey);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       JustWorksPairingOutgoingConnectDoesNotRequestUserActionInitiator) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler owner_status_handler;
  TestStatusHandler initiator_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      owner_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine to Initiator Waiting IOCap Request
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_TRUE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, owner_status_handler.call_count());
  EXPECT_EQ(0, initiator_status_handler.call_count());
}

TEST_F(PairingStateTest,
       JustWorksPairingOutgoingConnectDoesNotRequestUserActionResponder) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       JustWorksPairingIncomingConnectRequiresConfirmationRejectedResponder) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(false);
  });
  bool confirmed = true;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_FALSE(confirmed);

  // Eventually the controller sends a SimplePairingComplete indicating the
  // failure.
  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_TRUE(status.is_error());
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
}

TEST_F(PairingStateTest,
       JustWorksPairingIncomingConnectRequiresConfirmationRejectedInitiator) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler owner_status_handler;
  TestStatusHandler initiator_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      owner_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine to Initiator Waiting IOCap Request
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_TRUE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);

  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(false);
  });
  bool confirmed = true;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_FALSE(confirmed);

  // Eventually the controller sends a SimplePairingComplete indicating the
  // failure.
  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_TRUE(status.is_error());
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);

  EXPECT_EQ(1, owner_status_handler.call_count());
  ASSERT_TRUE(owner_status_handler.status());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *owner_status_handler.status());
  EXPECT_EQ(1, initiator_status_handler.call_count());
  ASSERT_TRUE(initiator_status_handler.status());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *initiator_status_handler.status());
}

TEST_F(PairingStateTest,
       JustWorksPairingIncomingConnectRequiresConfirmationAcceptedResponder) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_FALSE(pairing_state.initiator());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(true);
  });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       JustWorksPairingIncomingConnectRequiresConfirmationAcceptedInitiator) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler owner_status_handler;
  TestStatusHandler initiator_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      owner_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine to Initiator Waiting IOCap Request
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_TRUE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);

  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(true);
  });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, owner_status_handler.call_count());
  EXPECT_EQ(0, initiator_status_handler.call_count());
}

// Event injectors. Return values are necessarily ignored in order to make types
// match, so don't use these functions to test return values. Likewise,
// arguments have been filled with test defaults for a successful pairing flow.
void LinkKeyRequest(SecureSimplePairingState* pairing_state) {
  static_cast<void>(pairing_state->OnLinkKeyRequest());
}
void IoCapabilityRequest(SecureSimplePairingState* pairing_state) {
  static_cast<void>(pairing_state->OnIoCapabilityRequest());
}
void IoCapabilityResponse(SecureSimplePairingState* pairing_state) {
  pairing_state->OnIoCapabilityResponse(kTestPeerIoCap);
}
void UserConfirmationRequest(SecureSimplePairingState* pairing_state) {
  pairing_state->OnUserConfirmationRequest(kTestPasskey,
                                           NoOpUserConfirmationCallback);
}
void UserPasskeyRequest(SecureSimplePairingState* pairing_state) {
  pairing_state->OnUserPasskeyRequest(NoOpUserPasskeyCallback);
}
void UserPasskeyNotification(SecureSimplePairingState* pairing_state) {
  pairing_state->OnUserPasskeyNotification(kTestPasskey);
}
void SimplePairingComplete(SecureSimplePairingState* pairing_state) {
  pairing_state->OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
}
void LinkKeyNotification(SecureSimplePairingState* pairing_state) {
  // The result depends on the state under test (a key of this type is only
  // accepted in kWaitLinkKey), so HandlesEvent tests check the outcome via the
  // status handler instead.
  static_cast<void>(pairing_state->OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
}
void AuthenticationComplete(SecureSimplePairingState* pairing_state) {
  pairing_state->OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
}

// Test suite fixture that genericizes an injected pairing state event. The
// event being tested should be retrieved with the GetParam method, which
// returns a default event injector. For example:
//
//   SecureSimplePairingState pairing_state;
//   GetParam()(&pairing_state);
//
// This is named so that the instantiated test description looks correct:
//
//   PairingStateTest/HandlesEvent.<test case>/<index of event>
class HandlesEvent : public PairingStateTest,
                     public ::testing::WithParamInterface<void (*)(
                         SecureSimplePairingState*)> {
 public:
  void SetUp() override {
    PairingStateTest::SetUp();

    pairing_delegate_ = std::make_unique<NoOpPairingDelegate>(kTestLocalIoCap);
    pairing_state_ = std::make_unique<SecureSimplePairingState>(
        peer()->GetWeakPtr(),
        pairing_delegate_->GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/false,
        MakeAuthRequestCallback(),
        status_handler_.MakeStatusCallback(),
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());
  }

  void TearDown() override {
    pairing_state_.reset();
    PairingStateTest::TearDown();
  }

  const TestStatusHandler& status_handler() const { return status_handler_; }
  SecureSimplePairingState& pairing_state() { return *pairing_state_; }

  // Returns an event injector that was passed to INSTANTIATE_TEST_SUITE_P.
  auto* event() const { return GetParam(); }

  void InjectEvent() { event()(&pairing_state()); }

 private:
  TestStatusHandler status_handler_;
  std::unique_ptr<NoOpPairingDelegate> pairing_delegate_;
  std::unique_ptr<SecureSimplePairingState> pairing_state_;
};

// The tests here exercise that SecureSimplePairingState can be successfully
// advances through the expected pairing flow and generates errors when the
// pairing flow occurs out of order. This is intended to cover its internal
// state machine transitions and not the side effects.
INSTANTIATE_TEST_SUITE_P(PairingStateTest,
                         HandlesEvent,
                         ::testing::Values(LinkKeyRequest,
                                           IoCapabilityRequest,
                                           IoCapabilityResponse,
                                           UserConfirmationRequest,
                                           UserPasskeyRequest,
                                           UserPasskeyNotification,
                                           SimplePairingComplete,
                                           LinkKeyNotification,
                                           AuthenticationComplete));

TEST_P(HandlesEvent, InIdleState) {
  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest || event() == IoCapabilityResponse) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().handle());
    EXPECT_EQ(kTestHandle, *status_handler().handle());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InInitiatorWaitLinkKeyRequestState) {
  // Advance state machine.
  static_cast<void>(pairing_state().InitiatePairing(kNoSecurityRequirements,
                                                    NoOpStatusCallback));

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InInitiatorWaitIoCapRequest) {
  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == IoCapabilityRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InInitiatorWaitAuthCompleteSkippingSimplePairing) {
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_NE(std::nullopt, pairing_state().OnLinkKeyRequest());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == AuthenticationComplete) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InInitiatorWaitIoCapResponseState) {
  // Advance state machine.
  static_cast<void>(pairing_state().InitiatePairing(kNoSecurityRequirements,
                                                    NoOpStatusCallback));
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == IoCapabilityResponse) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InResponderWaitIoCapRequestState) {
  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);

  RETURN_IF_FATAL(InjectEvent());
  if (event() == IoCapabilityRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InResponderRejectingIoCapRequestState) {
  Peer::PairingToken le_token = peer()->MutLe().RegisterPairing();
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == IoCapabilityRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitRejectedPairingCompleteState) {
  Peer::PairingToken le_token = peer()->MutLe().RegisterPairing();
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_FALSE(pairing_state().OnIoCapabilityRequest().has_value());
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
}

TEST_P(HandlesEvent,
       InErrorStateAfterIoCapRequestRejectedWithoutPairingDelegate) {
  // Clear the default pairing delegate set by the fixture.
  pairing_state().SetPairingDelegate(PairingDelegate::WeakPtr());

  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_FALSE(pairing_state().OnIoCapabilityRequest());

  // SecureSimplePairingState no longer accepts events because being not ready
  // to pair has raised an error.
  RETURN_IF_FATAL(InjectEvent());
  EXPECT_LE(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  if (event() == LinkKeyRequest || event() == IoCapabilityResponse) {
    // Peer attempted to pair again, which raises an additional "not ready"
    // error.
    EXPECT_EQ(ToResult(HostError::kNotReady), status_handler().status());
  } else {
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitUserConfirmationStateAsInitiator) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_TRUE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserConfirmationRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitUserPasskeyRequestStateAsInitiator) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  ASSERT_TRUE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserPasskeyRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitUserPasskeyNotificationStateAsInitiator) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(IoCapability::KEYBOARD_ONLY);
  ASSERT_TRUE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserPasskeyNotification) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

// TODO(xow): Split into three tests depending on the pairing event expected.
TEST_P(HandlesEvent, InWaitUserConfirmationStateAsResponder) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  ASSERT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserConfirmationRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitUserPasskeyRequestStateAsResponder) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  ASSERT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserPasskeyRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitUserNotificationStateAsResponder) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  pairing_state().SetPairingDelegate(pairing_delegate.GetWeakPtr());

  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(IoCapability::KEYBOARD_ONLY);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  ASSERT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == UserPasskeyNotification) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitPairingCompleteState) {
  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);

  RETURN_IF_FATAL(InjectEvent());
  if (event() == SimplePairingComplete) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitLinkKeyState) {
  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, connection()->start_encryption_count());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyNotification) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InInitiatorWaitAuthCompleteStateAfterSimplePairing) {
  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  ASSERT_TRUE(pairing_state().initiator());
  EXPECT_EQ(0, connection()->start_encryption_count());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == AuthenticationComplete) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitEncryptionStateAsInitiator) {
  // Advance state machine.
  pairing_state().InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_TRUE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());

  if (event() == IoCapabilityResponse) {
    // Restarting the pairing is allowed in this state.
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    // Should not receive anything else other than OnEncryptionChange.
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitEncryptionStateAsResponder) {
  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  ASSERT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());

  if (event() == IoCapabilityResponse) {
    // Restarting the pairing is allowed in this state.
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    // Should not receive anything else other than OnEncryptionChange.
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InWaitEncryptionStateAsResponderForBonded) {
  // We are previously bonded.
  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  // Advance state machine.
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  ASSERT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());

  if (event() == IoCapabilityResponse) {
    // This re-starts the pairing as a responder.
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    // Should not receive anything else other than OnEncryptionChange, receiving
    // anything else is a failure.
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InIdleStateAfterOnePairing) {
  // Advance state machine.
  static_cast<void>(pairing_state().InitiatePairing(kNoSecurityRequirements,
                                                    NoOpStatusCallback));
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_TRUE(pairing_state().initiator());

  // Successfully enabling encryption should allow pairing to start again.
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(fit::ok(), *status_handler().status());
  EXPECT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest || event() == IoCapabilityResponse) {
    EXPECT_EQ(1, status_handler().call_count());
  } else {
    EXPECT_EQ(2, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
  }
}

TEST_P(HandlesEvent, InFailedStateAfterPairingFailed) {
  // Advance state machine.
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);

  // Inject failure status.
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_FALSE(status_handler().status()->is_ok());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(2, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
}

TEST_P(HandlesEvent, InFailedStateAfterAuthenticationFailed) {
  // Advance state machine.
  static_cast<void>(pairing_state().InitiatePairing(kNoSecurityRequirements,
                                                    NoOpStatusCallback));
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  static_cast<void>(pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(kTestPeerIoCap);
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

  // Inject failure status.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_FALSE(status_handler().status()->is_ok());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(2, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kNotSupported), status_handler().status());
}

// PairingAction expected answers are inferred from "device A" Authentication
// Stage 1 specs in Core Spec v5.0, Vol 3, Part C, Section 5.2.2.6 (Table 5.7).
TEST_F(PairingStateTest, GetInitiatorPairingAction) {
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetInitiatorPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetInitiatorPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kComparePasskey,
            GetInitiatorPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetInitiatorPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetInitiatorPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kGetConsent,
            GetInitiatorPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetInitiatorPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetInitiatorPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetInitiatorPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetInitiatorPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::NO_INPUT_NO_OUTPUT));
}

// Ibid., but for "device B."
TEST_F(PairingStateTest, GetResponderPairingAction) {
  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kComparePasskey,
            GetResponderPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetResponderPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::DISPLAY_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetResponderPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kComparePasskey,
            GetResponderPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetResponderPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetResponderPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kDisplayPasskey,
            GetResponderPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kRequestPasskey,
            GetResponderPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(PairingAction::kGetConsent,
            GetResponderPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(PairingAction::kGetConsent,
            GetResponderPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(PairingAction::kAutomatic,
            GetResponderPairingAction(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::NO_INPUT_NO_OUTPUT));
}

// Events are obtained from ibid. association models, mapped to HCI sequences in
// Core Spec v5.0, Vol 2, Part F, Sections 4.2.10–4.2.15.
TEST_F(PairingStateTest, GetExpectedEvent) {
  EXPECT_EQ(
      kUserConfirmationRequestEventCode,
      GetExpectedEvent(IoCapability::DISPLAY_ONLY, IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_ONLY,
                             IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(kUserPasskeyNotificationEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_ONLY,
                             IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_ONLY,
                             IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_YES_NO,
                             IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_YES_NO,
                             IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(kUserPasskeyNotificationEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_YES_NO,
                             IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::DISPLAY_YES_NO,
                             IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(kUserPasskeyRequestEventCode,
            GetExpectedEvent(IoCapability::KEYBOARD_ONLY,
                             IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(kUserPasskeyRequestEventCode,
            GetExpectedEvent(IoCapability::KEYBOARD_ONLY,
                             IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(kUserPasskeyRequestEventCode,
            GetExpectedEvent(IoCapability::KEYBOARD_ONLY,
                             IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::KEYBOARD_ONLY,
                             IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::NO_INPUT_NO_OUTPUT,
                             IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::NO_INPUT_NO_OUTPUT,
                             IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::NO_INPUT_NO_OUTPUT,
                             IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(kUserConfirmationRequestEventCode,
            GetExpectedEvent(IoCapability::NO_INPUT_NO_OUTPUT,
                             IoCapability::NO_INPUT_NO_OUTPUT));
}

// Level of authentication from ibid. table.
TEST_F(PairingStateTest, IsPairingAuthenticated) {
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::DISPLAY_ONLY,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::DISPLAY_ONLY,
                                     IoCapability::KEYBOARD_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::DISPLAY_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::DISPLAY_YES_NO,
                                     IoCapability::DISPLAY_YES_NO));
  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::DISPLAY_YES_NO,
                                     IoCapability::KEYBOARD_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::DISPLAY_YES_NO,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::KEYBOARD_ONLY,
                                     IoCapability::DISPLAY_ONLY));
  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::KEYBOARD_ONLY,
                                     IoCapability::DISPLAY_YES_NO));
  EXPECT_TRUE(IsPairingAuthenticated(IoCapability::KEYBOARD_ONLY,
                                     IoCapability::KEYBOARD_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::KEYBOARD_ONLY,
                                      IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::DISPLAY_YES_NO));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::KEYBOARD_ONLY));
  EXPECT_FALSE(IsPairingAuthenticated(IoCapability::NO_INPUT_NO_OUTPUT,
                                      IoCapability::NO_INPUT_NO_OUTPUT));
}

TEST_F(PairingStateTest, GetInitiatorAuthenticationRequirements) {
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetInitiatorAuthenticationRequirements(IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(
      AuthenticationRequirements::MITM_GENERAL_BONDING,
      GetInitiatorAuthenticationRequirements(IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(
      AuthenticationRequirements::MITM_GENERAL_BONDING,
      GetInitiatorAuthenticationRequirements(IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(
      AuthenticationRequirements::GENERAL_BONDING,
      GetInitiatorAuthenticationRequirements(IoCapability::NO_INPUT_NO_OUTPUT));
}

TEST_F(PairingStateTest, GetResponderAuthenticationRequirements) {
  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(IoCapability::DISPLAY_ONLY,
                                                   IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::DISPLAY_ONLY, IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::DISPLAY_ONLY, IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::DISPLAY_ONLY, IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(IoCapability::DISPLAY_YES_NO,
                                                   IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::DISPLAY_YES_NO, IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::DISPLAY_YES_NO, IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(
      AuthenticationRequirements::GENERAL_BONDING,
      GetResponderAuthenticationRequirements(IoCapability::DISPLAY_YES_NO,
                                             IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(IoCapability::KEYBOARD_ONLY,
                                                   IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::KEYBOARD_ONLY, IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(AuthenticationRequirements::MITM_GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::KEYBOARD_ONLY, IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::KEYBOARD_ONLY, IoCapability::NO_INPUT_NO_OUTPUT));

  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::NO_INPUT_NO_OUTPUT, IoCapability::DISPLAY_ONLY));
  EXPECT_EQ(
      AuthenticationRequirements::GENERAL_BONDING,
      GetResponderAuthenticationRequirements(IoCapability::NO_INPUT_NO_OUTPUT,
                                             IoCapability::DISPLAY_YES_NO));
  EXPECT_EQ(AuthenticationRequirements::GENERAL_BONDING,
            GetResponderAuthenticationRequirements(
                IoCapability::NO_INPUT_NO_OUTPUT, IoCapability::KEYBOARD_ONLY));
  EXPECT_EQ(
      AuthenticationRequirements::GENERAL_BONDING,
      GetResponderAuthenticationRequirements(IoCapability::NO_INPUT_NO_OUTPUT,
                                             IoCapability::NO_INPUT_NO_OUTPUT));
}

TEST_F(PairingStateTest, SkipPairingIfExistingKeyMeetsSecurityRequirements) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  connection()->set_link_key(kTestLinkKey, kTestAuthenticatedLinkKeyType192);
  connection()->set_encryption_key_size(16);

  constexpr BrEdrSecurityRequirements kSecurityRequirements{
      .authentication = true, .secure_connections = false};
  pairing_state.InitiatePairing(kSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_EQ(0u, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_EQ(0, status_handler.call_count());
  ASSERT_EQ(1, initiator_status_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_status_handler.status());
}

TEST_F(PairingStateTest, DoNotSkipPairingIfExistingKeyIsWeak) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  connection()->set_link_key(
      kTestLinkKey, hci_spec::LinkKeyType::kAuthenticatedCombination256);
  connection()->set_encryption_key_size(7);

  constexpr BrEdrSecurityRequirements kSecurityRequirements{
      .authentication = false, .secure_connections = true};
  pairing_state.InitiatePairing(kSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());
  EXPECT_EQ(0, initiator_status_handler.call_count());
}

TEST_F(PairingStateTest, EncryptionDisableUpdatesSecurityProperties) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Set some initial secure properties.
  pairing_state.security_properties() = sm::SecurityProperties(
      /*encrypted=*/true,
      /*authenticated=*/true,
      /*secure_connections=*/true,
      sm::kMaxEncryptionKeySize);

  ASSERT_TRUE(pairing_state.security_properties().encrypted());

  // Simulate autonomous encryption disable.
  pairing_state.OnEncryptionChange(fit::ok(false));

  // Verify that security properties are now unencrypted.
  EXPECT_FALSE(pairing_state.security_properties().encrypted());
  EXPECT_EQ(pairing_state.security_properties().level(),
            sm::SecurityLevel::kNoSecurity);

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());

  // Verify that the state machine transitioned to Failed by attempting to
  // initiate pairing, which should immediately fail with kCanceled.
  TestStatusHandler initiate_status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiate_status_handler.MakeStatusCallback());
  EXPECT_EQ(1, initiate_status_handler.call_count());
  ASSERT_TRUE(initiate_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kCanceled), *initiate_status_handler.status());
}

TEST_F(
    PairingStateTest,
    InitiatorAuthRequiredCausesOnLinkKeyRequestToReturnNullIfUnauthenticatedKeyExists) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  BrEdrSecurityRequirements security{.authentication = true,
                                     .secure_connections = false};
  pairing_state.InitiatePairing(security, status_handler.MakeStatusCallback());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(
    PairingStateTest,
    InitiatorNoSecurityRequirementsCausesOnLinkKeyRequestToReturnExistingKey) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));
  EXPECT_FALSE(connection()->ltk().has_value());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(connection()->ltk().has_value());
}

TEST_F(PairingStateTest,
       InitiatorOnLinkKeyRequestReturnsNullIfBondDataDoesNotExist) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);

  auto reply_key = pairing_state.OnLinkKeyRequest();
  EXPECT_FALSE(reply_key.has_value());
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       IdleStateOnLinkKeyRequestReturnsLinkKeyWhenBondDataExists) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));
  EXPECT_FALSE(connection()->ltk().has_value());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(connection()->ltk().has_value());
}

TEST_F(PairingStateTest,
       IdleStateOnLinkKeyRequestReturnsNullWhenBondDataDoesNotExist) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  EXPECT_FALSE(reply_key.has_value());
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(PairingStateTest,
       SimplePairingCompleteWithErrorCodeReceivedEarlyFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());
  EXPECT_EQ(0, status_handler.call_count());

  const auto status_code =
      pw::bluetooth::emboss::StatusCode::PAIRING_NOT_ALLOWED;
  pairing_state.OnSimplePairingComplete(status_code);
  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(status_code), status_handler.status().value());
}

TEST_F(PairingStateDeathTest, OnLinkKeyRequestReceivedMissingPeerAsserts) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);

  EXPECT_TRUE(peer_cache()->RemoveDisconnectedPeer(peer()->identifier()));

  ASSERT_DEATH_IF_SUPPORTED(
      { [[maybe_unused]] auto reply_key = pairing_state.OnLinkKeyRequest(); },
      ".*peer.*");
}

TEST_F(PairingStateTest,
       AuthenticationCompleteWithErrorCodeReceivedEarlyFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  const auto status_code =
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE;
  pairing_state.OnAuthenticationComplete(status_code);
  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(status_code), status_handler.status().value());
}

TEST_F(
    PairingStateTest,
    AuthenticationCompleteWithMissingKeyRetriesWithoutKeyAndDoesntAutoConfirmRejected) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));
  EXPECT_FALSE(connection()->ltk().has_value());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(1u, auth_request_count());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());

  // Peer says that they don't have a key.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  ASSERT_EQ(0, status_handler.call_count());
  // We should retry the authentication request, this time pretending we don't
  // have a key.
  EXPECT_EQ(2u, auth_request_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(false);
  });
  bool confirmed = true;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });

  EXPECT_FALSE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_TRUE(status.is_error());
      });

  // The controller sends a SimplePairingComplete indicating the failure after
  // we send a Negative Confirmation.
  const auto status_code =
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE;
  pairing_state.OnSimplePairingComplete(status_code);

  // The bonding key should not have been touched.
  EXPECT_EQ(existing_link_key, peer()->bredr()->link_key());

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(status_code), status_handler.status().value());
}

TEST_F(PairingStateTest,
       IoCapResponseRepairFromWaitEncryptionMustNotAutoConfirm) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_EQ(0, status_handler.call_count());

  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  bool delegate_consulted = false;
  pairing_delegate.SetConfirmPairingCallback([&](PeerId, auto cb) {
    delegate_consulted = true;
    cb(false);
  });

  std::optional<bool> confirmation;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirmation = confirm; });
  EXPECT_TRUE(delegate_consulted);
  ASSERT_TRUE(confirmation.has_value());
  EXPECT_FALSE(*confirmation);
}

TEST_F(PairingStateTest, IoCapResponseRePairFromIdleMustNotAutoConfirm) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_EQ(0, status_handler.call_count());

  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            *pairing_state.OnIoCapabilityRequest());

  bool delegate_consulted = false;
  pairing_delegate.SetConfirmPairingCallback([&](PeerId, auto cb) {
    delegate_consulted = true;
    cb(false);
  });

  std::optional<bool> confirmation;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirmation = confirm; });
  EXPECT_TRUE(delegate_consulted);
  ASSERT_TRUE(confirmation.has_value());
  EXPECT_FALSE(*confirmation);
}

TEST_F(PairingStateTest, ResponderSignalsCompletionOfPairing) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));
  EXPECT_FALSE(connection()->ltk().has_value());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // If a pairing request comes in after the peer has already asked for the key,
  // we add it's completion to the queue.
  TestStatusHandler new_pairing_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                new_pairing_handler.MakeStatusCallback());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  auto expected_status = pw::bluetooth::emboss::StatusCode::SUCCESS;
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(expected_status), status_handler.status().value());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  // and the new pairing handler gets called back too
  EXPECT_EQ(1, new_pairing_handler.call_count());
  ASSERT_TRUE(new_pairing_handler.status().has_value());
  EXPECT_EQ(ToResult(expected_status), new_pairing_handler.status().value());

  // The link key should be stored in the connection now.
  EXPECT_EQ(kTestLinkKey, connection()->ltk());
}

TEST_F(
    PairingStateTest,
    AuthenticationCompleteWithMissingKeyRetriesWithoutKeyAndDoesntAutoConfirmAccepted) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));
  EXPECT_FALSE(connection()->ltk().has_value());

  pairing_state.InitiatePairing(kNoSecurityRequirements, NoOpStatusCallback);
  EXPECT_EQ(1u, auth_request_count());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());
  EXPECT_EQ(0, status_handler.call_count());

  // Peer says that they don't have a key.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  ASSERT_EQ(0, status_handler.call_count());
  // We should retry the authentication request, this time pretending we don't
  // have a key.
  EXPECT_EQ(2u, auth_request_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  pairing_delegate.SetConfirmPairingCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(true);
  });
  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });

  EXPECT_TRUE(confirmed);

  pairing_delegate.SetCompletePairingCallback(
      [this](PeerId peer_id, sm::Result<> status) {
        EXPECT_EQ(peer()->identifier(), peer_id);
        EXPECT_EQ(fit::ok(), status);
      });

  // The controller sends a SimplePairingComplete indicating the success, then
  // the controller sends us the new link key, and Authentication Complete.
  // Negative Confirmation.
  auto status_code = pw::bluetooth::emboss::StatusCode::SUCCESS;
  pairing_state.OnSimplePairingComplete(status_code);

  const auto new_link_key_value = UInt128::FromLittleEndian({0xC0,
                                                             0xDE,
                                                             0xFA,
                                                             0xCE,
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
                                                             0x04});

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      new_link_key_value, kTestUnauthenticatedLinkKeyType192));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  // then we request encryption, which when it finishes, completes pairing.
  ASSERT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(status_code), status_handler.status().value());

  // The new link key should be stored in the connection now.
  auto new_link_key = hci_spec::LinkKey(new_link_key_value, 0, 0);
  EXPECT_EQ(new_link_key, connection()->ltk());
}

TEST_F(
    PairingStateTest,
    MultipleQueuedPairingRequestsWithSameSecurityRequirementsCompleteAtSameTimeWithSuccess) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler initiate_status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiate_status_handler_0.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  TestStatusHandler initiate_status_handler_1;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiate_status_handler_1.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiate_status_handler_0.call_count());
  EXPECT_EQ(fit::ok(), *initiate_status_handler_0.status());
  ASSERT_EQ(1, initiate_status_handler_1.call_count());
  EXPECT_EQ(fit::ok(), *initiate_status_handler_1.status());
}

TEST_F(
    PairingStateTest,
    MultipleQueuedPairingRequestsWithAuthSecurityRequirementsCompleteAtSameTimeWithInsufficientSecurityFailure) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  constexpr BrEdrSecurityRequirements kSecurityRequirements{
      .authentication = true, .secure_connections = false};

  TestStatusHandler initiate_status_handler_0;
  pairing_state.InitiatePairing(kSecurityRequirements,
                                initiate_status_handler_0.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  TestStatusHandler initiate_status_handler_1;
  pairing_state.InitiatePairing(kSecurityRequirements,
                                initiate_status_handler_1.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  // Pair with unauthenticated link key.
  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiate_status_handler_0.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            initiate_status_handler_0.status().value());
  ASSERT_EQ(1, initiate_status_handler_1.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            initiate_status_handler_1.status().value());
}

TEST_F(
    PairingStateTest,
    AuthPairingRequestDuringInitiatorNoAuthPairingFailsQueuedAuthPairingRequest) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler initiate_status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiate_status_handler_0.MakeStatusCallback());

  TestStatusHandler initiate_status_handler_1;
  constexpr BrEdrSecurityRequirements kSecurityRequirements{
      .authentication = true, .secure_connections = false};
  pairing_state.InitiatePairing(kSecurityRequirements,
                                initiate_status_handler_1.MakeStatusCallback());

  // Pair with unauthenticated link key.
  AdvanceToEncryptionAsInitiator(&pairing_state);

  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, connection()->start_encryption_count());

  FakePairingDelegate fake_pairing_delegate(kTestLocalIoCap);
  pairing_state.SetPairingDelegate(fake_pairing_delegate.GetWeakPtr());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiate_status_handler_0.call_count());
  EXPECT_EQ(fit::ok(), *initiate_status_handler_0.status());
  ASSERT_EQ(1, initiate_status_handler_1.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            initiate_status_handler_1.status().value());

  // Pairing for second request should not start.
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(
    PairingStateTest,
    InitiatingPairingDuringAuthenticationWithExistingUnauthenticatedLinkKey) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler_0;
  TestStatusHandler initiator_status_handler_1;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  pairing_state.InitiatePairing(
      kNoSecurityRequirements, initiator_status_handler_0.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  constexpr BrEdrSecurityRequirements kSecurityRequirements{
      .authentication = true, .secure_connections = false};
  pairing_state.InitiatePairing(
      kSecurityRequirements, initiator_status_handler_1.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  // Authenticate with link key.
  EXPECT_NE(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_TRUE(connection()->ltk().has_value());
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiator_status_handler_0.call_count());
  EXPECT_EQ(fit::ok(), *initiator_status_handler_0.status());
  EXPECT_EQ(0, initiator_status_handler_1.call_count());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });
  pairing_delegate.SetCompletePairingCallback(
      [](PeerId, sm::Result<> status) { EXPECT_EQ(fit::ok(), status); });

  // Pairing for second request should start.
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);

  bool confirmed = false;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_TRUE(confirmed);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(2, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(2, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_status_handler_0.call_count());
  ASSERT_EQ(1, initiator_status_handler_1.call_count());
  EXPECT_EQ(fit::ok(), *initiator_status_handler_1.status());

  // No further pairing should occur.
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

#ifndef NINSPECT
TEST_F(PairingStateTest, Inspect) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  inspect::Inspector inspector;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.AttachInspect(inspector.GetRoot(), "pairing_state");

  auto security_properties_matcher =
      AllOf(NodeMatches(AllOf(NameMatches("security_properties"),
                              PropertyList(UnorderedElementsAre(
                                  StringIs("level", "not secure"),
                                  BoolIs("encrypted", false),
                                  BoolIs("secure_connections", false),
                                  BoolIs("authenticated", false),
                                  StringIs("key_type", "kCombination"))))));

  auto pairing_state_matcher =
      AllOf(NodeMatches(AllOf(
                NameMatches("pairing_state"),
                PropertyList(UnorderedElementsAre(
                    StringIs("encryption_status", "OFF"),
                    UintIs("central_lmp_transaction_collision", 0),
                    UintIs("peripheral_lmp_transaction_collision", 0),
                    UintIs("central_different_transaction_collision", 0),
                    UintIs("peripheral_different_transaction_collision", 0))))),
            ChildrenMatch(UnorderedElementsAre(security_properties_matcher)));

  inspect::Hierarchy hierarchy = bt::testing::ReadInspect(inspector);
  EXPECT_THAT(hierarchy, ChildrenMatch(ElementsAre(pairing_state_matcher)));
}
#endif  // NINSPECT

TEST_F(PairingStateTest,
       CentralInitiatorCrossTransportKeyDerivationSuccessFollowedByRepair) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());
  sm::PairingData pairing_data;
  pairing_data.local_ltk = kLtk;
  pairing_data.peer_ltk = kLtk;
  security_manager->set_pairing_data(pairing_data);

  TestStatusHandler status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_TRUE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler_0.call_count());
  EXPECT_FALSE(peer()->le());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(status_handler_0.status());
  EXPECT_EQ(fit::ok(), *status_handler_0.status());
  ASSERT_TRUE(security_manager->last_identity_info().has_value());
  EXPECT_EQ(security_manager->last_identity_info()->irk, kIrk);
  EXPECT_EQ(security_manager->last_identity_info()->address,
            kLEIdentityAddress);
  ASSERT_TRUE(peer()->le());
  ASSERT_TRUE(peer()->le()->bond_data().has_value());
  EXPECT_EQ(peer()->le()->bond_data().value(), pairing_data);
}

// When re-connecting (i.e. no new link key generated, just authentication &
// encryption), no CTKD should take place.
TEST_F(PairingStateTest,
       CentralInitiatorSkipCrossTransportKeyDerivationIfLinkKeyAlreadyExists) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType256,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  EXPECT_FALSE(peer()->le());
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());
  sm::PairingData pairing_data;
  pairing_data.local_ltk = kLtk;
  pairing_data.peer_ltk = kLtk;
  security_manager->set_pairing_data(pairing_data);

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  EXPECT_NE(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, status_handler.call_count());
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_FALSE(security_manager->last_identity_info().has_value());
  EXPECT_FALSE(peer()->le());
}

TEST_F(PairingStateTest, CentralInitiatorCrossTransportKeyDerivationFailure) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());

  // Not setting the pairing data ensures that CTKD fails.
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_TRUE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler.call_count());
  EXPECT_FALSE(peer()->le());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(status_handler.status());
  // The main pairing should still succeed.
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->le());
  EXPECT_FALSE(security_manager->last_identity_info().has_value());
}

TEST_F(PairingStateTest, PeripheralCrossTransportKeyDerivationSuccess) {
  connection()->set_role(pw::bluetooth::emboss::ConnectionRole::PERIPHERAL);

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());

  EXPECT_FALSE(peer()->le());

  sm::PairingData pairing_data;
  pairing_data.local_ltk = kLtk;
  pairing_data.peer_ltk = kLtk;
  security_manager->TriggerPairingComplete(pairing_data);

  ASSERT_TRUE(peer()->le());
  ASSERT_TRUE(peer()->le()->bond_data().has_value());
  EXPECT_EQ(peer()->le()->bond_data().value(), pairing_data);
  EXPECT_TRUE(security_manager->last_identity_info().has_value());
}

TEST_F(PairingStateTest, CentralResponderCrossTransportKeyDerivationSuccess) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());
  sm::PairingData pairing_data;
  pairing_data.local_ltk = kLtk;
  pairing_data.peer_ltk = kLtk;
  security_manager->set_pairing_data(pairing_data);

  // Start responder flow
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(security_manager->last_identity_info().has_value());
  ASSERT_TRUE(peer()->le());
  ASSERT_TRUE(peer()->le()->bond_data().has_value());
}

TEST_F(PairingStateTest, SetNullSecurityManagerChannelIgnored) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.SetSecurityManagerChannel(l2cap::Channel::WeakPtr());
}

TEST_F(PairingStateTest, InitiatorWaitForLEPairingToComplete) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> pairing_token =
      peer()->MutLe().RegisterPairing();

  // Queue 2 requests to ensure that edge case is handled.
  TestStatusHandler status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  TestStatusHandler status_handler_1;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_1.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  pairing_token.reset();
  EXPECT_EQ(auth_request_count(), 1u);

  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_TRUE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler_0.call_count());
  ASSERT_EQ(0, status_handler_1.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(status_handler_0.status());
  EXPECT_EQ(fit::ok(), *status_handler_0.status());
  ASSERT_TRUE(status_handler_1.status());
  EXPECT_EQ(fit::ok(), *status_handler_1.status());
}

TEST_F(PairingStateTest,
       LinkKeyRequestWhileInitiatorWaitsForLEPairingToComplete) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> pairing_token =
      peer()->MutLe().RegisterPairing();

  TestStatusHandler status_handler_0;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler_0.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(status_handler_0.status());
  EXPECT_EQ(fit::ok(), *status_handler_0.status());

  // The end of LE pairing should be ignored now.
  pairing_token.reset();
  EXPECT_EQ(auth_request_count(), 0u);
}

TEST_F(PairingStateTest,
       IoCapabilityResponseWhileInitiatorWaitsForLEPairingToComplete) {
  // Declared before |pairing_state| so it outlives the pending request callback
  // that |pairing_state| invokes on destruction.
  TestStatusHandler status_handler_0;
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> pairing_token =
      peer()->MutLe().RegisterPairing();

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  // Peer-initiated BR/EDR SSP must be rejected while LE pairing is in progress
  // without tearing down the link or canceling the queued initiator request.
  pairing_state.OnIoCapabilityResponse(kTestPeerIoCap);
  EXPECT_FALSE(peer()->bredr() && peer()->bredr()->is_pairing());
  ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());
  ASSERT_EQ(0, status_handler_0.call_count());
  EXPECT_EQ(auth_request_count(), 0u);

  // Once LE pairing completes, the queued initiator pairing should proceed.
  pairing_token.reset();
  ASSERT_EQ(auth_request_count(), 1u);

  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_TRUE(pairing_state.initiator());
  ASSERT_EQ(0, status_handler_0.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(status_handler_0.status());
  EXPECT_EQ(fit::ok(), *status_handler_0.status());
}

TEST_F(PairingStateTest, ResponderSspRejectedWhileIdleAndLePairingInProgress) {
  // FakePairingDelegate fails the test if any unexpected PairingDelegate
  // callback (including ConfirmPairing or CompletePairing) is invoked while
  // rejecting responder SSP.
  // Locals captured by callbacks are declared first so they outlive
  // |pairing_delegate| and |pairing_state|.
  size_t complete_pairing_count = 0;
  std::optional<bool> confirmed;
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();
  ASSERT_TRUE(peer()->le()->is_pairing());

  // Peer attempts Just Works SSP on an outgoing BR/EDR link while LE pairing is
  // in progress. It must not register a BR/EDR pairing or auto-confirm.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(peer()->bredr() && peer()->bredr()->is_pairing());
  ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());

  // After LE pairing finishes, normal BR/EDR SSP works again on the same link.
  le_pairing_token.reset();
  pairing_delegate.SetCompletePairingCallback([&](PeerId, sm::Result<> status) {
    EXPECT_EQ(fit::ok(), status);
    complete_pairing_count++;
  });

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_TRUE(peer()->bredr() && peer()->bredr()->is_pairing());
  EXPECT_EQ(IoCapability::DISPLAY_ONLY, pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirmed = confirm; });
  ASSERT_TRUE(confirmed.has_value());
  EXPECT_TRUE(*confirmed);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1u, complete_pairing_count);
}

TEST_F(PairingStateTest,
       ResponderSspRejectedResumesQueuedPairingWhenLeFinishesMidReject) {
  // Declared before |pairing_state| so it outlives the pending request callback
  // that |pairing_state| invokes on destruction.
  TestStatusHandler status_handler_0;
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());

  // LE pairing completes before the controller emits Simple Pairing Complete
  // for the rejected BR/EDR responder attempt. Initiator pairing must wait
  // until the controller finishes cleaning up the rejected SSP attempt.
  le_pairing_token.reset();
  EXPECT_EQ(auth_request_count(), 0u);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());
  EXPECT_EQ(auth_request_count(), 1u);
}

TEST_F(PairingStateTest, InitiatePairingQueuedWhileRejectingResponderSsp) {
  // Declared before |pairing_state| so they outlive the pending request
  // callbacks that |pairing_state| invokes on destruction.
  TestStatusHandler status_handler_0;
  TestStatusHandler status_handler_1;
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();

  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(peer()->bredr() && peer()->bredr()->is_pairing());

  // Queuing InitiatePairing while waiting for IO Capability Request to reject
  // must not fail or crash.
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  ASSERT_EQ(0, status_handler_0.call_count());

  ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());

  // Queuing another InitiatePairing while waiting for Simple Pairing Complete
  // must also queue cleanly.
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_1.MakeStatusCallback());
  ASSERT_EQ(0, status_handler_1.call_count());

  le_pairing_token.reset();
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());
  EXPECT_EQ(auth_request_count(), 1u);
}

TEST_F(PairingStateTest,
       RepeatedResponderSspRejectionsResumeQueuedPairingOnceAfterLePairing) {
  // Declared before |pairing_state| so it outlives the pending request callback
  // that |pairing_state| invokes on destruction.
  TestStatusHandler status_handler_0;
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  // The peer repeatedly retries SSP while LE pairing is in progress. Each
  // rejection re-parks the queued initiator request.
  constexpr int kRejectedAttempts = 5;
  for (int i = 0; i < kRejectedAttempts; i++) {
    pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
    ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
    pairing_state.OnSimplePairingComplete(
        pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  }
  EXPECT_EQ(0, link_status_handler.call_count());
  EXPECT_EQ(0, status_handler_0.call_count());
  EXPECT_EQ(auth_request_count(), 0u);

  // LE pairing completion resumes the queued initiator pairing exactly once.
  le_pairing_token.reset();
  EXPECT_EQ(auth_request_count(), 1u);
  EXPECT_EQ(0, link_status_handler.call_count());
}

TEST_F(PairingStateTest,
       ResponderSspRejectedOnSimplePairingCompleteBeforeIoCapRequest) {
  // Declared before |pairing_state| so it outlives the pending request callback
  // that |pairing_state| invokes on destruction.
  TestStatusHandler status_handler_0;
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler_0.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_EQ(auth_request_count(), 0u);

  // The rejected responder SSP may end before the controller asks for our IO
  // Capability (e.g. the peer aborts), which must be absorbed the same way.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());
  EXPECT_EQ(0, status_handler_0.call_count());
  EXPECT_EQ(auth_request_count(), 0u);

  // The queued initiator pairing waits for LE pairing to finish again.
  le_pairing_token.reset();
  EXPECT_EQ(auth_request_count(), 1u);
}

TEST_F(PairingStateTest,
       ResponderSspRePairFromWaitEncryptionRejectedWhileLePairingInProgress) {
  // FakePairingDelegate fails the test if any unexpected PairingDelegate
  // callback (including ConfirmPairing or CompletePairing) is invoked.
  FakePairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);
  TestStatusHandler link_status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      link_status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  // Hand out the bonded link key, which waits for encryption.
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  EXPECT_TRUE(peer()->bredr()->is_pairing());

  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();

  // The peer rejects the bonded key and restarts SSP while LE pairing is in
  // progress. The bonded-key pairing is dropped and the new SSP is rejected.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(peer()->bredr()->is_pairing());
  ASSERT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, link_status_handler.call_count());
  EXPECT_FALSE(peer()->bredr()->is_pairing());
}

TEST_F(PairingStateTest, TransactionCollision) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(0, status_handler.call_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::LMP_ERROR_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest, DifferentTransactionCollisionAsCentral) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(0, status_handler.call_count());
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  // Ensure we don't retry as a Central
  RunFor(SecureSimplePairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(1, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest, DifferentTransactionCollisionAsPeripheral) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(0, status_handler.call_count());
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  // Ensure we retry after kDelayRetryEnableEncryption amount of time
  RunFor(SecureSimplePairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(2, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest,
       DifferentTransactionCollisionRetryNotCalledIfSucceeded) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(0, status_handler.call_count());
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());

  // Ensure we don't retry if we succeeded in enabling encryption before the
  // retry handler is called
  RunFor(SecureSimplePairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(1, connection()->start_encryption_count());
}

// Verify that receiving an unexpected event (like HCI_Authentication_Complete)
// while in kInitiatorWaitLEPairingComplete (waiting for an LE pairing to finish
// before starting BR/EDR pairing) does not crash the host and instead signals
// the queued pairing requests with an error.
TEST_F(PairingStateTest,
       UnexpectedEventWhileWaitingForLEPairingSignalsQueuedRequests) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      /*auth_cb=*/[] {},
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Register an LE pairing to force the state machine to wait.
  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();
  ASSERT_TRUE(peer()->le() && peer()->le()->is_pairing());

  // Initiate BR/EDR pairing so that it is queued while LE pairing is active.
  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  le_pairing_token.reset();
}

TEST_F(PairingStateTest, DebugCombinationLinkKeyFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Advance state machine.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_FALSE(pairing_state.initiator());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, hci_spec::LinkKeyType::kDebugCombination));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, MultipleDifferentTransactionCollisionsAsPeripheral) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      NoOpStatusCallback,
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                status_handler.MakeStatusCallback());
  RunUntilIdle();
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  static_cast<void>(pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(0, status_handler.call_count());
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());

  // Trigger the first collision event. This should schedule a retry.
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  // Advance halfway through the retry delay and trigger a second collision
  // event before the retry timer fires. This should be ignored without
  // resetting the retry timer.
  RunFor(SecureSimplePairingState::kDelayRetryEnableEncryption / 2);
  ASSERT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(result);
  ASSERT_EQ(0, status_handler.call_count());

  // Run for the remaining half of the delay and ensure that retry runs on
  // the original schedule.
  RunFor(SecureSimplePairingState::kDelayRetryEnableEncryption / 2);
  ASSERT_EQ(2, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest, BondedSecureConnectionsReconnectRejectsE0Encryption) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(stored_sc_key.security().secure_connections());
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, reply.value());
  EXPECT_TRUE(connection()->use_secure_connections());

  TestStatusHandler sc_request_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      sc_request_handler.MakeStatusCallback());

  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kOn));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());

  ASSERT_EQ(1, sc_request_handler.call_count());
  ASSERT_TRUE(sc_request_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *sc_request_handler.status());
}

TEST_F(PairingStateTest, BondedSecureConnectionsReconnectAcceptsAesEncryption) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(stored_sc_key.security().secure_connections());
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, reply.value());
  EXPECT_TRUE(connection()->use_secure_connections());

  TestStatusHandler sc_request_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      sc_request_handler.MakeStatusCallback());

  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kBredrSecureConnections));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());

  ASSERT_EQ(1, sc_request_handler.call_count());
  ASSERT_TRUE(sc_request_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *sc_request_handler.status());
}

TEST_F(PairingStateTest,
       InitiatorBondedSecureConnectionsReconnectRejectsE0Encryption) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  TestStatusHandler sc_request_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      sc_request_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, reply.value());
  EXPECT_TRUE(connection()->use_secure_connections());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1, connection()->start_encryption_count());

  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kOn));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());

  ASSERT_EQ(1, sc_request_handler.call_count());
  ASSERT_TRUE(sc_request_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *sc_request_handler.status());
}

TEST_F(PairingStateTest,
       InitiatorBondedSecureConnectionsReconnectAcceptsAesEncryption) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  TestStatusHandler sc_request_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      sc_request_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, reply.value());
  EXPECT_TRUE(connection()->use_secure_connections());

  // Controller notifies that authentication is complete.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // The local device now attempts to enable encryption.
  EXPECT_EQ(1, connection()->start_encryption_count());

  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kBredrSecureConnections));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());

  ASSERT_EQ(1, sc_request_handler.call_count());
  ASSERT_TRUE(sc_request_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *sc_request_handler.status());
}

TEST_F(
    PairingStateTest,
    OnLinkKeyRequestRejectingUnauthenticatedScKeyDoesNotMutateConnectionState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_unauth_sc_key(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kUnauthenticatedCombination256,
          sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_unauth_sc_key));

  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      NoOpStatusCallback);

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(PairingStateTest,
       SecureConnectionsOnlyModeIgnoresStoredNonSecureConnectionsLinkKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);

  sm::LTK stored_legacy_key(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination192,
          sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_legacy_key));

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(
    PairingStateTest,
    SecureConnectionsOnlyModeIgnoresStoredUnauthenticatedSecureConnectionsKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);

  sm::LTK stored_unauth_sc_key(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kUnauthenticatedCombination256,
          sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_unauth_sc_key));

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(PairingStateTest,
       SecureConnectionsOnlyModeIgnoresStoredWeakKeySizeSecureConnectionsKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);

  sm::LTK stored_weak_sc_key(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          sm::kMaxEncryptionKeySize - 1),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_weak_sc_key));

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(PairingStateTest, CompletePairingRequestsRejectsNonAesEncryptionStatus) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  EXPECT_TRUE(connection()->use_secure_connections());

  TestStatusHandler sc_request_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      sc_request_handler.MakeStatusCallback());

  // Set encryption_status on connection to E0 and trigger encryption change ok.
  // CompletePairingRequests should verify AES is active and fail with
  // kInsufficientSecurity.
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());

  ASSERT_EQ(1, sc_request_handler.call_count());
  ASSERT_TRUE(sc_request_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *sc_request_handler.status());

  // State must have transitioned to kFailed so subsequent pairing requests do
  // not fast-path to success.
  TestStatusHandler post_failure_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                post_failure_handler.MakeStatusCallback());
  ASSERT_EQ(1, post_failure_handler.call_count());
  ASSERT_TRUE(post_failure_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kCanceled), *post_failure_handler.status());
}

TEST_F(
    PairingStateTest,
    ResponderBondedSecureConnectionsReconnectWithoutQueuedRequestsRejectsE0) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  EXPECT_TRUE(connection()->use_secure_connections());

  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest,
       OnLinkKeyNotificationRejectsSecureConnectionsKeyWhenLocalNotSupported) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      kTestUnauthenticatedLinkKeyType256,
      /*local_secure_connections_supported=*/false));

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(
    PairingStateTest,
    OnLinkKeyNotificationEnforcesAesWhenPeerSecureConnectionsFeaturesMissing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Peer extended LMP features are NOT set, so IsPeerSecureConnectionsSupported
  // returns false, yet the controller reports a P-256 link key.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      kTestUnauthenticatedLinkKeyType256,
      /*local_secure_connections_supported=*/true));

  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(connection()->use_secure_connections());

  // Subsequent E0 encryption must be rejected.
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(PairingStateTest, RePairingDowngradeFromSecureConnectionsRejected) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  pairing_delegate.SetConfirmPairingCallback([](PeerId, auto cb) { cb(true); });
  pairing_delegate.SetCompletePairingCallback(
      [](PeerId, sm::Result<> status) { EXPECT_EQ(fit::ok(), status); });

  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  EXPECT_TRUE(connection()->use_secure_connections());

  // Peer lost bond and initiates non-SC Simple Pairing from kWaitEncryption.
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      kTestUnauthenticatedLinkKeyType192,
      /*local_secure_connections_supported=*/false));

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest, RePairingWithSecureConnectionsSucceeds) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, auto, auto confirm_cb) {
        ASSERT_TRUE(confirm_cb);
        confirm_cb(true);
      });
  pairing_delegate.SetCompletePairingCallback(
      [](PeerId, sm::Result<> status) { EXPECT_EQ(fit::ok(), status); });

  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK stored_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMaxEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(stored_sc_key));

  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  EXPECT_TRUE(connection()->use_secure_connections());

  // Set peer lmp_features for Secure Connections support.
  peer()->SetFeaturePage(
      1u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsHostSupport));
  peer()->SetFeaturePage(
      2u,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureConnectionsControllerSupport));

  // Peer lost bond and initiates re-pairing with SC.
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_EQ(IoCapability::DISPLAY_YES_NO,
            *pairing_state.OnIoCapabilityRequest());
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      hci_spec::LinkKeyType::kAuthenticatedCombination256,
      /*local_secure_connections_supported=*/true));

  EXPECT_TRUE(connection()->use_secure_connections());

  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kBredrSecureConnections));
  RunUntilIdle();

  ASSERT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
}

TEST_F(PairingStateTest,
       OnLinkKeyRequestRejectsSub16ByteSecureConnectionsKeyWhenScRequired) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK sub_16_sc_key(sm::SecurityProperties(
                            hci_spec::LinkKeyType::kAuthenticatedCombination256,
                            sm::kMinEncryptionKeySize),
                        kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(sub_16_sc_key));

  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      NoOpStatusCallback);
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(PairingStateTest, OnLinkKeyRequestRecallsValidSub16ByteLinkKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  sm::LTK min_size_key(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kUnauthenticatedCombination192,
          sm::kMinEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(min_size_key));

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, *reply);
  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKey, *connection()->ltk());
  EXPECT_FALSE(connection()->use_secure_connections());
}

TEST_F(PairingStateTest,
       PairingDelegateRemovedBeforeUserConfirmationRequestRejectsInteractive) {
  std::optional<FakePairingDelegate> pairing_delegate(
      sm::IOCapability::kDisplayYesNo);
  std::optional<bool> confirm_result;
  int confirm_cb_calls = 0;
  std::optional<hci::Result<>> status_result;
  std::unique_ptr<SecureSimplePairingState> pairing_state;

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate->GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      [&](hci_spec::ConnectionHandle, hci::Result<> status) {
        // The HCI negative reply callback must run before SignalStatus
        // disconnects and destroys SecureSimplePairingState.
        EXPECT_EQ(1, confirm_cb_calls);
        status_result = status;
        pairing_state.reset();
      },
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state->OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state->OnIoCapabilityRequest());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  // Destroy the delegate before User Confirmation Request arrives.
  pairing_delegate.reset();

  pairing_state->OnUserConfirmationRequest(kTestPasskey, [&](bool confirm) {
    confirm_cb_calls++;
    confirm_result = confirm;
  });

  EXPECT_EQ(1, confirm_cb_calls);
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  ASSERT_TRUE(status_result.has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_result);
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
  EXPECT_EQ(nullptr, pairing_state);
}

TEST_F(PairingStateTest,
       PairingDelegateRemovedBeforeUserConfirmationRequestRejectsAutomatic) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });

  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_EQ(1, initiator_status_handler.call_count());
  ASSERT_TRUE(initiator_status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *initiator_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PairingDelegateRemovedBeforeUserPasskeyRequestRejects) {
  std::optional<FakePairingDelegate> pairing_delegate(
      sm::IOCapability::kKeyboardOnly);
  std::optional<std::optional<uint32_t>> passkey_result;
  int passkey_cb_calls = 0;
  std::optional<hci::Result<>> status_result;
  std::unique_ptr<SecureSimplePairingState> pairing_state;

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate->GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      [&](hci_spec::ConnectionHandle, hci::Result<> status) {
        EXPECT_EQ(1, passkey_cb_calls);
        status_result = status;
        pairing_state.reset();
      },
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state->OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY,
            pairing_state->OnIoCapabilityRequest());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  pairing_delegate.reset();

  pairing_state->OnUserPasskeyRequest([&](std::optional<uint32_t> passkey) {
    passkey_cb_calls++;
    passkey_result = passkey;
  });

  EXPECT_EQ(1, passkey_cb_calls);
  ASSERT_TRUE(passkey_result.has_value());
  EXPECT_EQ(std::nullopt, *passkey_result);
  ASSERT_TRUE(status_result.has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_result);
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
  EXPECT_EQ(nullptr, pairing_state);
}

TEST_F(PairingStateTest,
       PairingDelegateRemovedBeforeUserPasskeyNotificationFails) {
  std::optional<FakePairingDelegate> pairing_delegate(
      sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate->GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.OnIoCapabilityResponse(IoCapability::KEYBOARD_ONLY);
  EXPECT_EQ(IoCapability::DISPLAY_ONLY, pairing_state.OnIoCapabilityRequest());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  pairing_delegate.reset();

  pairing_state.OnUserPasskeyNotification(kTestPasskey);

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PairingDelegateDestroyedWhileAwaitingUserConfirmationFailsOnComplete) {
  std::optional<FakePairingDelegate> pairing_delegate(
      sm::IOCapability::kDisplayYesNo);
  pairing_delegate->SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto) {});
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate->GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  int confirm_cb_calls = 0;
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          [&](bool) { confirm_cb_calls++; });
  pairing_delegate.reset();
  EXPECT_EQ(0, confirm_cb_calls);
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::LMP_OR_LL_RESPONSE_TIMEOUT);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(
      ToResult(pw::bluetooth::emboss::StatusCode::LMP_OR_LL_RESPONSE_TIMEOUT),
      *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SetPairingDelegateNullWhileAwaitingUserConfirmationRejects) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::ConfirmCallback delegate_confirm_cb;
  pairing_delegate.SetDisplayPasskeyCallback(
      [&](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        delegate_confirm_cb = std::move(cb);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  int confirm_cb_calls = 0;
  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(kTestPasskey, [&](bool confirm) {
    confirm_cb_calls++;
    confirm_result = confirm;
  });
  ASSERT_TRUE(delegate_confirm_cb);
  EXPECT_EQ(0, confirm_cb_calls);

  // Clearing the delegate rejects the pending confirmation without signaling
  // status synchronously (which would invalidate BrEdrConnectionManager's
  // connection map iterator).
  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
  EXPECT_EQ(1, confirm_cb_calls);
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // A late response from the removed delegate is ignored.
  delegate_confirm_cb(true);
  EXPECT_EQ(1, confirm_cb_calls);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SimplePairingCompleteSuccessAfterConfirmationRejectedFails) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::ConfirmCallback delegate_confirm_cb;
  pairing_delegate.SetDisplayPasskeyCallback(
      [&](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        delegate_confirm_cb = std::move(cb);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });
  ASSERT_TRUE(delegate_confirm_cb);

  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SetPairingDelegateNullWhileAwaitingUserPasskeyRejects) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::PasskeyResponseCallback delegate_passkey_cb;
  pairing_delegate.SetRequestPasskeyCallback(
      [&](PeerId, auto cb) { delegate_passkey_cb = std::move(cb); });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY, pairing_state.OnIoCapabilityRequest());

  int passkey_cb_calls = 0;
  std::optional<std::optional<uint32_t>> passkey_result;
  pairing_state.OnUserPasskeyRequest([&](std::optional<uint32_t> passkey) {
    passkey_cb_calls++;
    passkey_result = passkey;
  });
  ASSERT_TRUE(delegate_passkey_cb);
  EXPECT_EQ(0, passkey_cb_calls);

  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
  EXPECT_EQ(1, passkey_cb_calls);
  ASSERT_TRUE(passkey_result.has_value());
  EXPECT_EQ(std::nullopt, *passkey_result);
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // A late response from the removed delegate is ignored.
  delegate_passkey_cb(kTestPasskey);
  EXPECT_EQ(1, passkey_cb_calls);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SimplePairingCompleteSuccessAfterPasskeyRejectedFails) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::PasskeyResponseCallback delegate_passkey_cb;
  pairing_delegate.SetRequestPasskeyCallback(
      [&](PeerId, auto cb) { delegate_passkey_cb = std::move(cb); });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY, pairing_state.OnIoCapabilityRequest());

  std::optional<std::optional<uint32_t>> passkey_result;
  pairing_state.OnUserPasskeyRequest(
      [&](std::optional<uint32_t> passkey) { passkey_result = passkey; });
  ASSERT_TRUE(delegate_passkey_cb);

  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
  ASSERT_TRUE(passkey_result.has_value());
  EXPECT_EQ(std::nullopt, *passkey_result);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       PairingDelegateRemovedAfterUserConfirmationCompletesPairing) {
  std::optional<FakePairingDelegate> pairing_delegate(
      sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate->GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_delegate->SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_TRUE(*confirm_result);

  // Removing or destroying the delegate after confirmation must not crash
  // OnSimplePairingComplete(SUCCESS) and pairing should finish normally.
  pairing_delegate.reset();
  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, status_handler.call_count());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  EXPECT_EQ(1, connection()->start_encryption_count());

  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kOn));
  RunUntilIdle();

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       ReplacePairingDelegateWhileAwaitingUserConfirmationRejects) {
  // FakePairingDelegate fails the test if CompletePairing is called without
  // registering a callback, verifying neither delegate receives it.
  FakePairingDelegate delegate_1(sm::IOCapability::kDisplayYesNo);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::ConfirmCallback delegate_confirm_cb;
  delegate_1.SetDisplayPasskeyCallback(
      [&](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        delegate_confirm_cb = std::move(cb);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  int confirm_cb_calls = 0;
  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(kTestPasskey, [&](bool confirm) {
    confirm_cb_calls++;
    confirm_result = confirm;
  });
  ASSERT_TRUE(delegate_confirm_cb);
  EXPECT_EQ(0, confirm_cb_calls);

  // Replacing the delegate with another live delegate rejects the pending
  // challenge on the previous delegate.
  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());
  EXPECT_EQ(1, confirm_cb_calls);
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  EXPECT_EQ(0, status_handler.call_count());

  // A late response from the replaced delegate is ignored.
  delegate_confirm_cb(true);
  EXPECT_EQ(1, confirm_cb_calls);

  // The replacement delegate must not receive CompletePairing for a challenge
  // it never handled.
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       ReplacePairingDelegateWhileAwaitingUserPasskeyRejects) {
  // FakePairingDelegate fails the test if CompletePairing is called without
  // registering a callback, verifying neither delegate receives it.
  FakePairingDelegate delegate_1(sm::IOCapability::kKeyboardOnly);
  FakePairingDelegate delegate_2(sm::IOCapability::kKeyboardOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  PairingDelegate::PasskeyResponseCallback delegate_passkey_cb;
  delegate_1.SetRequestPasskeyCallback(
      [&](PeerId, auto cb) { delegate_passkey_cb = std::move(cb); });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY, pairing_state.OnIoCapabilityRequest());

  int passkey_cb_calls = 0;
  std::optional<std::optional<uint32_t>> passkey_result;
  pairing_state.OnUserPasskeyRequest([&](std::optional<uint32_t> passkey) {
    passkey_cb_calls++;
    passkey_result = passkey;
  });
  ASSERT_TRUE(delegate_passkey_cb);
  EXPECT_EQ(0, passkey_cb_calls);

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());
  EXPECT_EQ(1, passkey_cb_calls);
  ASSERT_TRUE(passkey_result.has_value());
  EXPECT_EQ(std::nullopt, *passkey_result);
  EXPECT_EQ(0, status_handler.call_count());

  // A late response from the replaced delegate is ignored.
  delegate_passkey_cb(kTestPasskey);
  EXPECT_EQ(1, passkey_cb_calls);

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    ReplacePairingDelegateAfterIoCapRequestBeforeUserConfirmationRequestRejects) {
  // FakePairingDelegate fails the test if any method is invoked without a
  // registered callback, verifying neither delegate receives challenges or
  // CompletePairing.
  FakePairingDelegate delegate_1(sm::IOCapability::kDisplayYesNo);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });

  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_EQ(1, initiator_status_handler.call_count());
  ASSERT_TRUE(initiator_status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *initiator_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    ReplacePairingDelegateBeforeUserConfirmationRequestRejectsAutomaticOutgoing) {
  FakePairingDelegate delegate_1(sm::IOCapability::kNoInputNoOutput);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_status_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });

  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_FALSE(*confirm_result);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_EQ(1, initiator_status_handler.call_count());
  ASSERT_TRUE(initiator_status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *initiator_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       ReplacePairingDelegateAfterIoCapRequestBeforeUserPasskeyRequestRejects) {
  FakePairingDelegate delegate_1(sm::IOCapability::kKeyboardOnly);
  FakePairingDelegate delegate_2(sm::IOCapability::kKeyboardOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_ONLY);
  EXPECT_EQ(IoCapability::KEYBOARD_ONLY, pairing_state.OnIoCapabilityRequest());

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());

  std::optional<std::optional<uint32_t>> passkey_result;
  pairing_state.OnUserPasskeyRequest(
      [&](std::optional<uint32_t> passkey) { passkey_result = passkey; });

  ASSERT_TRUE(passkey_result.has_value());
  EXPECT_EQ(std::nullopt, *passkey_result);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    ReplacePairingDelegateAfterIoCapRequestBeforeUserPasskeyNotificationFails) {
  FakePairingDelegate delegate_1(sm::IOCapability::kDisplayOnly);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.OnIoCapabilityResponse(IoCapability::KEYBOARD_ONLY);
  EXPECT_EQ(IoCapability::DISPLAY_ONLY, pairing_state.OnIoCapabilityRequest());

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());
  pairing_state.OnUserPasskeyNotification(kTestPasskey);

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    ReplacePairingDelegateInWaitPairingCompleteSuccessDoesNotNotifyNewDelegate) {
  FakePairingDelegate delegate_1(sm::IOCapability::kDisplayYesNo);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  delegate_1.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_TRUE(*confirm_result);

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, status_handler.call_count());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  EXPECT_EQ(1, connection()->start_encryption_count());

  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kOn));
  RunUntilIdle();

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    ReplacePairingDelegateInWaitPairingCompleteFailureDoesNotNotifyNewDelegate) {
  FakePairingDelegate delegate_1(sm::IOCapability::kDisplayYesNo);
  FakePairingDelegate delegate_2(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      delegate_1.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  delegate_1.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_TRUE(*confirm_result);

  pairing_state.SetPairingDelegate(delegate_2.GetWeakPtr());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest, ResettingSameLivePairingDelegateMidPairingSucceeds) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  int display_calls = 0;
  pairing_delegate.SetDisplayPasskeyCallback(
      [&](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        display_calls++;
        cb(true);
      });
  int complete_calls = 0;
  std::optional<sm::Result<>> complete_status;
  pairing_delegate.SetCompletePairingCallback([&](PeerId, sm::Result<> status) {
    complete_calls++;
    complete_status = status;
  });

  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state.OnIoCapabilityRequest());

  // Re-setting the exact same live delegate should be a no-op.
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  std::optional<bool> confirm_result;
  pairing_state.OnUserConfirmationRequest(
      kTestPasskey, [&](bool confirm) { confirm_result = confirm; });
  EXPECT_EQ(1, display_calls);
  ASSERT_TRUE(confirm_result.has_value());
  EXPECT_TRUE(*confirm_result);

  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1, complete_calls);
  ASSERT_TRUE(complete_status.has_value());
  EXPECT_EQ(fit::ok(), *complete_status);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  EXPECT_CMD_PACKET_OUT(
      test_device(), kTestReadEncryptionKeySizeCmd, &kTestKeySizeComplete);
  test_device()->SendCommandChannelPacket(testing::EncryptionChangeEventPacket(
      pw::bluetooth::emboss::StatusCode::SUCCESS,
      kTestHandle,
      hci_spec::EncryptionStatus::kOn));
  RunUntilIdle();

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       SimplePairingCompleteErrorAllowsCompletePairingToDestroyPairingState) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  std::unique_ptr<SecureSimplePairingState> pairing_state;

  int status_cb_calls = 0;
  std::optional<hci::Result<>> status_result;
  int complete_calls = 0;
  std::optional<sm::Result<>> complete_status;

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });
  pairing_delegate.SetCompletePairingCallback([&](PeerId, sm::Result<> status) {
    // SignalStatus must run before CompletePairing.
    EXPECT_EQ(1, status_cb_calls);
    complete_calls++;
    complete_status = status;
    pairing_state.reset();
  });

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      [&](hci_spec::ConnectionHandle, hci::Result<> status) {
        EXPECT_EQ(0, complete_calls);
        status_cb_calls++;
        status_result = status;
      },
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state->OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state->OnIoCapabilityRequest());
  pairing_state->OnUserConfirmationRequest(kTestPasskey,
                                           NoOpUserConfirmationCallback);

  pairing_state->OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);

  EXPECT_EQ(1, status_cb_calls);
  ASSERT_TRUE(status_result.has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_result);
  EXPECT_EQ(1, complete_calls);
  ASSERT_TRUE(complete_status.has_value());
  EXPECT_EQ(ToResult(HostError::kFailed), *complete_status);
  EXPECT_EQ(nullptr, pairing_state);
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    PairingStateTest,
    SimplePairingCompleteErrorNotifiesDelegateAfterStatusCallbackDestroysState) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  std::unique_ptr<SecureSimplePairingState> pairing_state;

  int status_cb_calls = 0;
  std::optional<hci::Result<>> status_result;
  int complete_calls = 0;
  std::optional<sm::Result<>> complete_status;

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(true);
      });
  pairing_delegate.SetCompletePairingCallback([&](PeerId, sm::Result<> status) {
    EXPECT_EQ(1, status_cb_calls);
    complete_calls++;
    complete_status = status;
  });

  pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      [&](hci_spec::ConnectionHandle, hci::Result<> status) {
        EXPECT_EQ(0, complete_calls);
        status_cb_calls++;
        status_result = status;
        pairing_state.reset();
      },
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state->OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state->OnIoCapabilityRequest());
  pairing_state->OnUserConfirmationRequest(kTestPasskey,
                                           NoOpUserConfirmationCallback);

  pairing_state->OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);

  EXPECT_EQ(1, status_cb_calls);
  ASSERT_TRUE(status_result.has_value());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_result);
  EXPECT_EQ(1, complete_calls);
  ASSERT_TRUE(complete_status.has_value());
  EXPECT_EQ(ToResult(HostError::kFailed), *complete_status);
  EXPECT_EQ(nullptr, pairing_state);
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(PairingStateTest,
       DuplicatePinOrKeyMissingDuringSimplePairingRetryIsIgnored) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);

  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());

  // First PIN_OR_KEY_MISSING triggers re-initiation without a link key.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler.call_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);

  // A duplicate/late PIN_OR_KEY_MISSING arriving while Simple Pairing is
  // already in progress (kWaitUserConfirmationRequest) should be ignored.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());

  // Subsequent link key requests should recall the stored bond key now that
  // peer_missing_key_ has been reset.
  EXPECT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
}

// Field order from b/568997774: the Controller delivered a second
// PIN_OR_KEY_MISSING right after we re-initiated authentication, before the
// retry's Link Key Request. That duplicate must not restart authentication a
// third time or fail the retry.
TEST_F(PairingStateTest,
       DuplicatePinOrKeyMissingBeforeRetryLinkKeyRequestIsIgnored) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey)));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  // Duplicate while waiting for the retry's Link Key Request.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler.call_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());
  EXPECT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
}

TEST_F(PairingStateTest, PinOrKeyMissingOnRetryAuthCompleteFailsSimplePairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));

  // Once OnLinkKeyNotification returns to kInitiatorWaitAuthComplete during a
  // retry, PIN_OR_KEY_MISSING must fail pairing rather than hang or re-loop.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *initiator_handler.status());
}

TEST_F(PairingStateTest,
       PinOrKeyMissingInInitiatorWaitIoCapRequestDuringRetryFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  // Negative reply transitions to kInitiatorWaitIoCapRequest. Before
  // IO_Capability_Request starts Simple Pairing, Authentication_Complete is the
  // only error signal (for instance when a non-SSP peer fails pre-interrogation
  // authentication), so PIN_OR_KEY_MISSING must fail pairing rather than hang.
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *initiator_handler.status());
}

TEST_F(PairingStateTest,
       PinOrKeyMissingWithoutRetryDuringSecurityUpgradeFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = false},
      initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  // Existing unauthenticated key does not meet requirements, so pairing enters
  // kInitiatorWaitIoCapRequest with peer_missing_key_ == false.
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(1u, auth_request_count());
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *initiator_handler.status());
}

TEST_F(PairingStateTest,
       NonMissingKeyAuthErrorDuringSimplePairingRetryFailsPairing) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  auto existing_link_key =
      sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                     sm::kMaxEncryptionKeySize),
              kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  // Non-PIN_OR_KEY_MISSING errors during retry must still fail pairing.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *initiator_handler.status());
}

TEST_F(PairingStateTest, ClearMissingKeyIfBondReplacedRecallsNewKey) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  const sm::LTK kInitialBond(
      sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                             sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kInitialBond));

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  EXPECT_EQ(kTestLinkKey, pairing_state.OnLinkKeyRequest());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_FALSE(connection()->ltk().has_value());

  // Simulate a fresh bond (e.g. derived via LE CTKD) replacing the stale key
  // before the retry's Link_Key_Request arrives.
  const hci_spec::LinkKey kReplacementKey(
      UInt128::FromLittleEndian({0x42, 0x99}), 0, 0);
  const sm::LTK kReplacementBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          sm::kMaxEncryptionKeySize),
      kReplacementKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kReplacementBond));

  EXPECT_EQ(kReplacementKey, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(kReplacementKey, connection()->ltk());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());
}

TEST_F(
    PairingStateTest,
    PinOrKeyMissingEdgeCasesInWaitLinkKeyUpgradeAuthCompleteAndDelegateAbort) {
  // 1. kWaitLinkKey during retry (after OnSimplePairingComplete(SUCCESS)) must
  // fail pairing rather than ignoring PIN_OR_KEY_MISSING.
  {
    NoOpPairingDelegate delegate(sm::IOCapability::kDisplayYesNo);
    TestStatusHandler status_handler;
    SecureSimplePairingState pairing_state(
        peer()->GetWeakPtr(),
        delegate.GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/true,
        MakeAuthRequestCallback(),
        status_handler.MakeStatusCallback(),
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());
    ASSERT_TRUE(peer()->MutBrEdr().SetBondData(
        sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                       sm::kMaxEncryptionKeySize),
                kTestLinkKey)));

    TestStatusHandler initiator_handler;
    pairing_state.InitiatePairing(kNoSecurityRequirements,
                                  initiator_handler.MakeStatusCallback());
    ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
    ASSERT_TRUE(connection()->ltk().has_value());

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_FALSE(connection()->ltk().has_value());
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
    static_cast<void>(pairing_state.OnIoCapabilityRequest());
    pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
    pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
    pairing_state.OnSimplePairingComplete(
        pw::bluetooth::emboss::StatusCode::SUCCESS);

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(1, status_handler.call_count());
    EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
              *status_handler.status());
    EXPECT_EQ(1, initiator_handler.call_count());
  }

  // 2. Security upgrade on bonded peer reaching kInitiatorWaitAuthComplete via
  // OnLinkKeyNotification must fail on PIN_OR_KEY_MISSING without retrying.
  {
    NoOpPairingDelegate delegate(sm::IOCapability::kDisplayYesNo);
    TestStatusHandler status_handler;
    SecureSimplePairingState pairing_state(
        peer()->GetWeakPtr(),
        delegate.GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/true,
        MakeAuthRequestCallback(),
        status_handler.MakeStatusCallback(),
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());
    const size_t base_auth_count = auth_request_count();
    TestStatusHandler initiator_handler;
    pairing_state.InitiatePairing(
        BrEdrSecurityRequirements{.authentication = true,
                                  .secure_connections = false},
        initiator_handler.MakeStatusCallback());
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
    static_cast<void>(pairing_state.OnIoCapabilityRequest());
    pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
    pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
    pairing_state.OnSimplePairingComplete(
        pw::bluetooth::emboss::StatusCode::SUCCESS);
    EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
        kTestLinkKeyValue, kTestAuthenticatedLinkKeyType192));

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(base_auth_count + 1u, auth_request_count());
    EXPECT_EQ(1, status_handler.call_count());
    EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
              *status_handler.status());
  }

  // 3. Aborting retry with HostError::kNotReady (missing PairingDelegate)
  // resets peer_missing_key_ so a subsequent OnLinkKeyRequest recalls the bond.
  {
    NoOpPairingDelegate delegate(sm::IOCapability::kDisplayYesNo);
    SecureSimplePairingState pairing_state(
        peer()->GetWeakPtr(),
        delegate.GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/true,
        MakeAuthRequestCallback(),
        NoOpStatusCallback,
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());
    TestStatusHandler abort_initiator;
    pairing_state.InitiatePairing(kNoSecurityRequirements,
                                  abort_initiator.MakeStatusCallback());
    ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
    pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
    EXPECT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());
    ASSERT_EQ(1, abort_initiator.call_count());
    EXPECT_EQ(ToResult(HostError::kNotReady), *abort_initiator.status());
    EXPECT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
  }
}

// Fixture for tests where a bonded peer loses its link key and initiates Simple
// Pairing while our missing-key authentication retry is in flight.
class PeerSspDuringMissingKeyRetryTest : public PairingStateTest {
 public:
  static constexpr UInt128 kNewLinkKeyValue = UInt128::FromLittleEndian(
      {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9});

  void TearDown() override {
    pairing_state_.reset();
    PairingStateTest::TearDown();
  }

  // Initializes a bonded peer, initiates pairing, recalls the stale key, and
  // delivers PIN_OR_KEY_MISSING so SecureSimplePairingState queues a retry and
  // waits in kInitiatorWaitLinkKeyRequest.
  void StartMissingKeyRetry(
      sm::IOCapability local_iocap = sm::IOCapability::kNoInputNoOutput) {
    pairing_delegate_ = std::make_unique<FakePairingDelegate>(local_iocap);
    pairing_state_ = std::make_unique<SecureSimplePairingState>(
        peer()->GetWeakPtr(),
        pairing_delegate_->GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/true,
        MakeAuthRequestCallback(),
        status_handler_.MakeStatusCallback(),
        /*low_energy_address_delegate=*/this,
        /*controller_remote_public_key_validation_supported=*/true,
        sm_factory_func(),
        dispatcher());

    EXPECT_TRUE(peer()->MutBrEdr().SetBondData(
        sm::LTK(sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                                       sm::kMaxEncryptionKeySize),
                kTestLinkKey)));

    pairing_state_->InitiatePairing(kNoSecurityRequirements,
                                    initiator_handler_.MakeStatusCallback());
    ASSERT_TRUE(pairing_state_->OnLinkKeyRequest().has_value());
    pairing_state_->OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    ASSERT_EQ(2u, auth_request_count());
  }

  void SetAutoConfirmDelegateCallbacks() {
    pairing_delegate_->SetConfirmPairingCallback(
        [this](PeerId peer_id, auto cb) {
          confirm_pairing_count_++;
          EXPECT_EQ(peer()->identifier(), peer_id);
          ASSERT_TRUE(cb);
          cb(true);
        });
    pairing_delegate_->SetCompletePairingCallback(
        [this](PeerId peer_id, sm::Result<> status) {
          EXPECT_EQ(peer()->identifier(), peer_id);
          EXPECT_EQ(fit::ok(), status);
        });
  }

  // Advances an already-started NoInputNoOutput responder SSP exchange from
  // OnIoCapabilityRequest through OnLinkKeyNotification into kWaitEncryption.
  void CompleteResponderSspToWaitEncryption(
      const UInt128& link_key = kNewLinkKeyValue) {
    ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
              pairing_state_->OnIoCapabilityRequest());
    const size_t prev_confirm_count = confirm_pairing_count_;
    SetAutoConfirmDelegateCallbacks();
    bool confirmed = false;
    pairing_state_->OnUserConfirmationRequest(
        kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
    EXPECT_EQ(prev_confirm_count + 1, confirm_pairing_count_);
    EXPECT_TRUE(confirmed);
    pairing_state_->OnSimplePairingComplete(
        pw::bluetooth::emboss::StatusCode::SUCCESS);
    EXPECT_TRUE(pairing_state_->OnLinkKeyNotification(
        link_key, kTestUnauthenticatedLinkKeyType192));
  }

  void ExpectPairingSucceeded() {
    connection()->TriggerEncryptionChangeCallback(fit::ok(true));
    ASSERT_EQ(1, status_handler_.call_count());
    EXPECT_EQ(fit::ok(), *status_handler_.status());
    ASSERT_EQ(1, initiator_handler_.call_count());
    EXPECT_EQ(fit::ok(), *initiator_handler_.status());
  }

  SecureSimplePairingState& pairing_state() { return *pairing_state_; }
  FakePairingDelegate& pairing_delegate() { return *pairing_delegate_; }
  const TestStatusHandler& status_handler() const { return status_handler_; }
  const TestStatusHandler& initiator_handler() const {
    return initiator_handler_;
  }
  size_t confirm_pairing_count() const { return confirm_pairing_count_; }

 private:
  TestStatusHandler status_handler_;
  TestStatusHandler initiator_handler_;
  std::unique_ptr<FakePairingDelegate> pairing_delegate_;
  std::unique_ptr<SecureSimplePairingState> pairing_state_;
  size_t confirm_pairing_count_ = 0;
};

TEST_F(PeerSspDuringMissingKeyRetryTest, TransitionsToResponderAndCompletes) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  EXPECT_EQ(0, status_handler().call_count());

  // Peer initiates Simple Pairing before our retry receives Link_Key_Request.
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(pairing_state().initiator());
  EXPECT_EQ(0, status_handler().call_count());

  // Superseded Link_Key_Request and late duplicate PIN_OR_KEY_MISSING during
  // responder SSP are absorbed without clobbering responder state.
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  EXPECT_FALSE(pairing_state().initiator());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());

  // Superseded HCI_Authentication_Complete(SUCCESS) arriving in kWaitEncryption
  // is absorbed without failing responder pairing.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(ExpectPairingSucceeded());

  // Subsequent link key requests recall the bond now that peer_missing_key_ is
  // cleared.
  EXPECT_TRUE(pairing_state().OnLinkKeyRequest().has_value());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       TransitionsFromWaitIoCapRequestAndAbsorbsTrailingFailureInIdle) {
  RETURN_IF_FATAL(StartMissingKeyRetry());

  // Controller emits the retry's Link_Key_Request immediately (moving to
  // kInitiatorWaitIoCapRequest) before the peer's SSP wins over the air.
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(pairing_state().initiator());
  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());
  RETURN_IF_FATAL(ExpectPairingSucceeded());

  // Trailing Authentication_Complete from the superseded retry arriving in
  // kIdle after encryption completes is absorbed.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler().call_count());
}

// Exact field order from b/568997774: PIN_OR_KEY_MISSING, our retry, a second
// PIN_OR_KEY_MISSING before Link_Key_Request, then peer SSP. The superseded
// command never delivers trailing events, so completion must reset unconsumed
// superseded-event flags and allow subsequent bond recall.
TEST_F(PeerSspDuringMissingKeyRetryTest,
       DuplicatePinOrKeyMissingBeforePeerIoCapResponseCompletesAndRecallsBond) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler().call_count());

  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_FALSE(pairing_state().initiator());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());
  RETURN_IF_FATAL(ExpectPairingSucceeded());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  ASSERT_TRUE(peer()->bredr()->bonded());
  std::optional<hci_spec::LinkKey> recalled =
      pairing_state().OnLinkKeyRequest();
  ASSERT_TRUE(recalled.has_value());
  EXPECT_EQ(peer()->bredr()->link_key()->key().value(), recalled->value());
}

// Late Link_Key_Request from the superseded command arriving after responder
// SSP has produced a new key replies with that new key and absorbs one
// Authentication_Complete(SUCCESS) in kIdle.
TEST_F(PeerSspDuringMissingKeyRetryTest,
       SupersededLinkKeyRequestAfterNewKeyRepliesWithNewKey) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption(kNewLinkKeyValue));
  ASSERT_TRUE(connection()->ltk().has_value());

  std::optional<hci_spec::LinkKey> reply = pairing_state().OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kNewLinkKeyValue, reply->value());
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(ExpectPairingSucceeded());

  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(1, status_handler().call_count());

  // A second unexpected Authentication_Complete is not absorbed.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(2, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *status_handler().status());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       OnIoCapabilityRequestBeforeSupersededLinkKeyRequestSucceeds) {
  RETURN_IF_FATAL(StartMissingKeyRetry());

  // Controller delivers both peer IO capability events before the queued retry
  // Link_Key_Request and its LMP collision completion.
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state().OnIoCapabilityRequest());
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler().call_count());

  SetAutoConfirmDelegateCallbacks();
  bool confirmed = false;
  pairing_state().OnUserConfirmationRequest(
      kTestPasskey, [&confirmed](bool confirm) { confirmed = confirm; });
  EXPECT_EQ(1u, confirm_pairing_count());
  EXPECT_TRUE(confirmed);

  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::LMP_ERROR_TRANSACTION_COLLISION);
  EXPECT_EQ(0, status_handler().call_count());

  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kNewLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  RETURN_IF_FATAL(ExpectPairingSucceeded());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       HoldsPairingTokenAndClearsStaleFlagsOnNextResponderPairing) {
  RETURN_IF_FATAL(StartMissingKeyRetry(sm::IOCapability::kDisplayYesNo));

  // Switching to responder SSP must hold the BR/EDR PairingToken continuously
  // so a parked LE pairing cannot claim the slot mid-transition.
  bool completion_cb_fired = false;
  std::optional<Peer::PairingToken> parked_le_token;
  peer()->MutBrEdr().add_pairing_completion_callback([&]() {
    completion_cb_fired = true;
    parked_le_token = peer()->MutLe().RegisterPairing();
  });

  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_FALSE(completion_cb_fired);
  EXPECT_FALSE(parked_le_token.has_value());

  // Reject responder SSP without a delegate, then start a fresh responder SSP
  // from kIdle: stale superseded flags must not absorb an unexpected SUCCESS.
  pairing_state().SetPairingDelegate(PairingDelegate::WeakPtr());
  EXPECT_EQ(std::nullopt, pairing_state().OnIoCapabilityRequest());
  EXPECT_TRUE(completion_cb_fired);
  parked_le_token.reset();
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler().status());

  pairing_delegate().SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, auto, auto) {});
  pairing_delegate().SetCompletePairingCallback(
      [](PeerId, sm::Result<> status) { EXPECT_EQ(fit::ok(), status); });
  pairing_state().SetPairingDelegate(pairing_delegate().GetWeakPtr());
  pairing_state().OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  ASSERT_EQ(IoCapability::DISPLAY_YES_NO,
            pairing_state().OnIoCapabilityRequest());
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kNewLinkKeyValue, kTestAuthenticatedLinkKeyType192));
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(2, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *status_handler().status());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       SupersededAuthEventsAfterResponderRejectedWithoutDelegateDoNotFailLink) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  pairing_state().SetPairingDelegate(PairingDelegate::WeakPtr());
  EXPECT_EQ(std::nullopt, pairing_state().OnIoCapabilityRequest());
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler().status());

  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler().call_count());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       SupersededAuthCompleteAfterIdleTimeoutExpiresFailsLink) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  pairing_state().SetPairingDelegate(PairingDelegate::WeakPtr());
  EXPECT_EQ(std::nullopt, pairing_state().OnIoCapabilityRequest());
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler().status());
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  RunFor(SecureSimplePairingState::kSupersededAuthCompleteTimeout);
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  ASSERT_EQ(2, status_handler().call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler().status());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       RejectedDuringLePairingPreservesMissingKey) {
  RETURN_IF_FATAL(StartMissingKeyRetry());

  // LE pairing blocks responder SSP; our queued initiator request parks in
  // kInitiatorWaitLEPairingComplete and absorbs trailing superseded events.
  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_EQ(std::nullopt, pairing_state().OnIoCapabilityRequest());
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(2u, auth_request_count());

  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(0, status_handler().call_count());
  EXPECT_EQ(0, initiator_handler().call_count());

  // Once LE pairing finishes, initiator pairing resumes and must still reply
  // negatively to Link_Key_Request instead of handing out the stale bond.
  le_pairing_token.reset();
  EXPECT_EQ(3u, auth_request_count());
  EXPECT_TRUE(pairing_state().initiator());
  ASSERT_TRUE(peer()->bredr()->bonded());
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state().OnIoCapabilityRequest());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  SetAutoConfirmDelegateCallbacks();
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kNewLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  RETURN_IF_FATAL(ExpectPairingSucceeded());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       SupersededAuthCompleteInWaitLePairingCompleteBoundedByTimeout) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  std::optional<Peer::PairingToken> le_pairing_token =
      peer()->MutLe().RegisterPairing();
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_EQ(std::nullopt, pairing_state().OnIoCapabilityRequest());
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  RunFor(SecureSimplePairingState::kSupersededAuthCompleteTimeout);
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler().status());
  ASSERT_EQ(1, initiator_handler().call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *initiator_handler().status());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       SupersededAuthCompleteSuccessBeforeResponderSspCompleteFailsLink) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state().OnIoCapabilityRequest());
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *status_handler().status());
  ASSERT_EQ(1, initiator_handler().call_count());
  EXPECT_EQ(ToResult(HostError::kNotSupported), *initiator_handler().status());
}

class SupersededAuthCompleteRejectionAfterNewKeyTest
    : public PeerSspDuringMissingKeyRetryTest,
      public ::testing::WithParamInterface<pw::bluetooth::emboss::StatusCode> {
};

TEST_P(SupersededAuthCompleteRejectionAfterNewKeyTest, FailsLink) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());

  // Replying to the late Link_Key_Request with the new key starts live mutual
  // authentication with that key, so a subsequent rejection must fail the link.
  ASSERT_TRUE(pairing_state().OnLinkKeyRequest().has_value());
  pairing_state().OnAuthenticationComplete(GetParam());
  ASSERT_EQ(1, status_handler().call_count());
  EXPECT_EQ(ToResult(GetParam()), *status_handler().status());
  ASSERT_EQ(1, initiator_handler().call_count());
  EXPECT_EQ(ToResult(GetParam()), *initiator_handler().status());
}

INSTANTIATE_TEST_SUITE_P(
    PeerSspDuringMissingKeyRetryTest,
    SupersededAuthCompleteRejectionAfterNewKeyTest,
    ::testing::Values(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE,
                      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING));

TEST_F(PeerSspDuringMissingKeyRetryTest,
       ResponderSspRestartFromWaitEncryptionPreservesResponderSspSucceeded) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());
  ASSERT_TRUE(pairing_state().OnLinkKeyRequest().has_value());

  // Peer restarts responder SSP from kWaitEncryption; queued SUCCESS from the
  // first SSP exchange arriving before the second finishes is still absorbed.
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  ASSERT_EQ(IoCapability::NO_INPUT_NO_OUTPUT,
            pairing_state().OnIoCapabilityRequest());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_EQ(0, status_handler().call_count());

  const UInt128 kSecondLinkKeyValue = UInt128::FromLittleEndian(
      {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7});
  pairing_state().OnUserConfirmationRequest(kTestPasskey,
                                            NoOpUserConfirmationCallback);
  pairing_state().OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(
      kSecondLinkKeyValue, kTestUnauthenticatedLinkKeyType192));
  RETURN_IF_FATAL(ExpectPairingSucceeded());
}

TEST_F(PeerSspDuringMissingKeyRetryTest,
       PostLinkKeyRequestMissingKeyDuringResponderSspDoesNotLeakIntoIdle) {
  RETURN_IF_FATAL(StartMissingKeyRetry());
  pairing_state().OnIoCapabilityResponse(IoCapability::NO_INPUT_NO_OUTPUT);
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(CompleteResponderSspToWaitEncryption());
  RETURN_IF_FATAL(ExpectPairingSucceeded());

  // superseded_auth_ must be cleared on entering kIdle so a later failure is
  // not swallowed.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  ASSERT_EQ(2, status_handler().call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler().status());
}

TEST_F(PairingStateTest, RePairingUpgradesBondKeyAndSecurityProperties) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Initially bond with an unauthenticated 16-byte link key.
  const UInt128 kOldLinkKeyValue = UInt128::FromLittleEndian(
      {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1});
  const hci_spec::LinkKey kOldLinkKey(kOldLinkKeyValue, 0, 0);
  const sm::LTK kOldBond(
      sm::SecurityProperties(kTestUnauthenticatedLinkKeyType192,
                             hci_spec::kBrEdrLinkKeySize),
      kOldLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(kOldBond));

  // Request authenticated pairing to trigger a security upgrade.
  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = false},
      initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  // Existing unauthenticated key does not satisfy
  // BrEdrSecurityRequirements{.authentication = true, .secure_connections =
  // false}.
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  const UInt128 kNewLinkKeyValue = UInt128::FromLittleEndian(
      {2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2});
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kNewLinkKeyValue,
      hci_spec::LinkKeyType::kAuthenticatedCombination256,
      /*local_secure_connections_supported=*/true));

  // Before encryption completes, the cached bond must still hold the old key.
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(peer()->bredr()->link_key()->key().value(), kOldLinkKeyValue);

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());

  // Both the link key bytes and the security properties in the peer cache must
  // be updated to the new Secure Connections authenticated key.
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(peer()->bredr()->link_key()->key().value(), kNewLinkKeyValue);
  EXPECT_EQ(peer()->bredr()->link_key()->security().level(),
            sm::SecurityLevel::kSecureAuthenticated);
  EXPECT_EQ(peer()->bredr()->link_key()->security().enc_key_size(),
            sm::kMaxEncryptionKeySize);
}

TEST_F(PairingStateTest,
       EncryptionWithExistingBondDoesNotOverwriteBondWithNegotiatedKeySize) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  const sm::LTK kExistingBond(
      sm::SecurityProperties(kTestAuthenticatedLinkKeyType192,
                             sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(kExistingBond));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = false},
      initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, *reply_key);

  // Controller negotiates a 12-byte session encryption key size with the
  // existing 16-byte link key.
  connection()->set_encryption_key_size(12);
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());

  // Active connection security reflects the 12-byte session key size, while the
  // cached bond retains its 16-byte key size.
  EXPECT_EQ(12u, pairing_state.security_properties().enc_key_size());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(sm::kMaxEncryptionKeySize,
            peer()->bredr()->link_key()->security().enc_key_size());
}

TEST_F(
    PairingStateTest,
    ResponderEncryptionWithExistingBondDoesNotOverwriteBondWithNegotiatedKeySize) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/false,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  const sm::LTK kExistingBond(
      sm::SecurityProperties(kTestAuthenticatedLinkKeyType192,
                             sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kExistingBond));

  // Peer initiates authentication/encryption from kIdle
  // (MakeResponderForBonded).
  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, *reply_key);
  EXPECT_FALSE(pairing_state.initiator());

  connection()->set_encryption_key_size(8);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());

  EXPECT_EQ(8u, pairing_state.security_properties().enc_key_size());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(sm::kMaxEncryptionKeySize,
            peer()->bredr()->link_key()->security().enc_key_size());
}

TEST_F(PairingStateTest,
       CrossTransportKeyDerivationStoresBrEdrBondBeforeCtkdCompletes) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());
  security_manager->set_delay_ctkd(true);

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);
  EXPECT_FALSE(peer()->bredr()->bonded());
  EXPECT_TRUE(pairing_state.awaiting_new_link_key_encryption());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  // While CTKD is still in flight, the BR/EDR bond must already be stored and
  // the pairing state is no longer awaiting new link key encryption.
  EXPECT_FALSE(pairing_state.awaiting_new_link_key_encryption());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(0, initiator_handler.call_count());
  EXPECT_TRUE(peer()->bredr()->bonded());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(kTestLinkKeyValue, peer()->bredr()->link_key()->key().value());

  security_manager->trigger_ctkd_callback(fit::ok());
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());
}

TEST_F(PairingStateTest,
       CrossTransportKeyDerivationNotInitiatedWhenPostEncryptionCheckFails) {
  ASSERT_EQ(connection()->role(),
            pw::bluetooth::emboss::ConnectionRole::CENTRAL);

  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());
  pairing_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);

  l2cap::testing::FakeChannel sm_channel(
      l2cap::kSMPChannelId, l2cap::kSMPChannelId, kTestHandle, LinkType::kACL);
  pairing_state.SetSecurityManagerChannel(sm_channel.GetWeakPtr());
  WeakSelf<sm::testing::TestSecurityManager>::WeakPtr security_manager =
      sm_factory()->GetTestSm(kTestHandle);
  ASSERT_TRUE(security_manager.is_alive());
  sm::PairingData pairing_data;
  pairing_data.local_ltk = kLtk;
  pairing_data.peer_ltk = kLtk;
  security_manager->set_pairing_data(pairing_data);

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      initiator_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  // Negotiate an insufficient encryption key size (12 < 16) for SC-Only mode.
  connection()->set_encryption_key_size(12);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      hci_spec::LinkKeyType::kAuthenticatedCombination256,
      /*local_secure_connections_supported=*/true));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  ASSERT_TRUE(initiator_handler.status().has_value());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *initiator_handler.status());

  // Neither the BR/EDR bond nor any CTKD-derived LE bond may be stored.
  EXPECT_FALSE(peer()->bredr()->bonded());
  EXPECT_FALSE(security_manager->last_identity_info().has_value());
  EXPECT_FALSE(peer()->le());
}

TEST_F(PairingStateTest,
       CancelingWaitEncryptionOnPeerIoCapResponseClearsUnencryptedLinkKey) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayYesNo);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;
  TestStatusHandler retry_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  // Simulate an earlier encrypted session's key size remaining on the link,
  // then advance a new authenticated SC pairing to kWaitEncryption.
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      initiator_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  static_cast<void>(pairing_state.OnIoCapabilityRequest());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  pairing_state.OnUserConfirmationRequest(kTestPasskey,
                                          NoOpUserConfirmationCallback);
  pairing_state.OnSimplePairingComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue,
      hci_spec::LinkKeyType::kAuthenticatedCombination256,
      /*local_secure_connections_supported=*/true));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_TRUE(connection()->ltk().has_value());

  // Peer restarts SSP while in kWaitEncryption, and responder SSP is rejected
  // because no PairingDelegate is set. The unencrypted candidate key must be
  // cleared from link_, so a subsequent InitiatePairing does not skip pairing.
  pairing_state.SetPairingDelegate(PairingDelegate::WeakPtr());
  pairing_state.OnIoCapabilityResponse(IoCapability::DISPLAY_YES_NO);
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_FALSE(connection()->ltk_type().has_value());
  EXPECT_FALSE(connection()->use_secure_connections());
  EXPECT_EQ(std::nullopt, pairing_state.OnIoCapabilityRequest());

  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());
  const size_t auth_before = auth_request_count();
  pairing_state.InitiatePairing(
      BrEdrSecurityRequirements{.authentication = true,
                                .secure_connections = true},
      retry_handler.MakeStatusCallback());
  EXPECT_EQ(0, retry_handler.call_count());
  EXPECT_EQ(auth_before + 1, auth_request_count());
}

TEST_F(PairingStateTest,
       StoreBondCallbackDestroyingPairingStateDuringEncryptionChangeIsSafe) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;

  auto pairing_state = std::make_unique<SecureSimplePairingState>(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  bool callback_ran = false;
  peer_cache()->set_peer_bonded_callback([&](const Peer&) {
    callback_ran = true;
    EXPECT_TRUE(pairing_state->security_properties().encrypted());
    EXPECT_EQ(sm::kMaxEncryptionKeySize,
              pairing_state->security_properties().enc_key_size());
    pairing_state.reset();
  });

  pairing_state->InitiatePairing(kNoSecurityRequirements,
                                 initiator_handler.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(pairing_state.get());
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_TRUE(callback_ran);
  EXPECT_FALSE(pairing_state);
  EXPECT_TRUE(peer()->bredr()->bonded());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kLinkDisconnected),
            *initiator_handler.status());
}

TEST_F(PairingStateTest,
       StrongerBondInstalledBeforeEncryptionChangeKeepsBondAndPairingSucceeds) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);
  ASSERT_FALSE(peer()->bredr()->bonded());

  // Simulate out-of-band / CTKD installing a stronger Secure Connections
  // authenticated bond while BR/EDR encryption is still in flight.
  const UInt128 kStrongKeyValue = UInt128::FromLittleEndian(
      {7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7});
  const sm::LTK kStrongBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(kStrongKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kStrongBond));

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  // The weaker key is not stored, but the link is encrypted and the user
  // consented, so pairing succeeds instead of disconnecting.
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());
  EXPECT_TRUE(pairing_state.security_properties().encrypted());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(kStrongBond, *peer()->bredr()->link_key());
}

#ifndef NINSPECT
TEST_F(PairingStateTest,
       DiscardingAcceptedLinkKeyBeforeEncryptionIncrementsBondFailureMetric) {
  inspect::Inspector inspector;
  peer_cache()->AttachInspect(inspector.GetRoot(), "peers");

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;

  SecureSimplePairingState pairing_state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      MakeAuthRequestCallback(),
      status_handler.MakeStatusCallback(),
      /*low_energy_address_delegate=*/this,
      /*controller_remote_public_key_validation_supported=*/true,
      sm_factory_func(),
      dispatcher());

  pairing_state.InitiatePairing(kNoSecurityRequirements,
                                initiator_handler.MakeStatusCallback());
  AdvanceToEncryptionAsInitiator(&pairing_state);

  connection()->TriggerEncryptionChangeCallback(
      ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE)
          .take_error());

  inspect::Hierarchy hierarchy = bt::testing::ReadInspect(inspector);
  const inspect::Hierarchy* bredr_metrics =
      hierarchy.GetByPath({"peers", "metrics", "bredr"});
  ASSERT_NE(bredr_metrics, nullptr);
  const auto* failure_prop =
      bredr_metrics->node().get_property<inspect::UintPropertyValue>(
          "bond_failure_events");
  const auto* success_prop =
      bredr_metrics->node().get_property<inspect::UintPropertyValue>(
          "bond_success_events");
  ASSERT_NE(failure_prop, nullptr);
  ASSERT_NE(success_prop, nullptr);
  EXPECT_EQ(1u, failure_prop->value());
  EXPECT_EQ(0u, success_prop->value());
}
#endif  // NINSPECT

}  // namespace
}  // namespace bt::gap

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

#include "pw_bluetooth_sapphire/internal/host/gap/legacy_pairing_state.h"

#include <gmock/gmock.h>

#include "pw_bluetooth_sapphire/internal/host/gap/fake_pairing_delegate.h"
#include "pw_bluetooth_sapphire/internal/host/gap/peer_cache.h"
#include "pw_bluetooth_sapphire/internal/host/hci/fake_bredr_connection.h"
#include "pw_bluetooth_sapphire/internal/host/sm/smp.h"
#include "pw_bluetooth_sapphire/internal/host/sm/types.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/gtest_helpers.h"
#include "pw_bluetooth_sapphire/internal/host/testing/inspect_util.h"
#include "pw_bluetooth_sapphire/internal/host/testing/mock_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"
#include "pw_bluetooth_sapphire/internal/host/transport/error.h"

namespace bt::gap {
namespace {

using namespace inspect::testing;

using hci::testing::FakeBrEdrConnection;

const hci_spec::ConnectionHandle kTestHandle(0x0A0B);
const DeviceAddress kLocalAddress(DeviceAddress::Type::kBREDR,
                                  {0x22, 0x11, 0x00, 0xCC, 0xBB, 0xAA});
const DeviceAddress kPeerAddress(DeviceAddress::Type::kBREDR,
                                 {0x99, 0x88, 0x77, 0xFF, 0xEE, 0xDD});
const sm::IOCapability kTestLocalIoCap = sm::IOCapability::kDisplayYesNo;
const uint16_t kTestDefaultPinCode = 0000;
const uint16_t kTestRandomPinCode = 9876;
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
const hci_spec::LinkKeyType kTestLegacyLinkKeyType =
    hci_spec::LinkKeyType::kCombination;
const hci_spec::LinkKeyType kTestChangedLinkKeyType =
    hci_spec::LinkKeyType::kChangedCombination;
const UInt128 kTestChangedLinkKeyValue = UInt128::FromLittleEndian({0xBB});
const auto kTestUnauthenticatedLinkKeyType192 =
    hci_spec::LinkKeyType::kUnauthenticatedCombination192;

void NoOpStatusCallback(hci_spec::ConnectionHandle, hci::Result<>) {}

class NoOpPairingDelegate final : public PairingDelegate {
 public:
  explicit NoOpPairingDelegate(sm::IOCapability io_capability)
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
class LegacyPairingStateTest : public TestBase {
 public:
  LegacyPairingStateTest() = default;
  ~LegacyPairingStateTest() override = default;

  void SetUp() override {
    TestBase::SetUp();
    InitializeACLDataChannel();

    peer_cache_ = std::make_unique<PeerCache>(dispatcher());
    peer_ = peer_cache_->NewPeer(kPeerAddress, /*connectable=*/true);

    auth_request_count_ = 0;
    send_auth_request_callback_ = [this]() { auth_request_count_++; };

    connection_ = std::make_unique<FakeBrEdrConnection>(
        kTestHandle,
        kLocalAddress,
        kPeerAddress,
        pw::bluetooth::emboss::ConnectionRole::CENTRAL,
        transport()->GetWeakPtr(),
        dispatcher());
  }

  void TearDown() override {
    peer_ = nullptr;
    peer_cache_ = nullptr;

    DestroyConnection();

    TestBase::TearDown();
  }

  void DestroyConnection() {
    if (connection_) {
      EXPECT_CMD_PACKET_OUT(test_device(),
                            testing::DisconnectPacket(kTestHandle));
      connection_.reset();
    }
  }

  fit::closure MakeAuthRequestCallback() {
    return send_auth_request_callback_.share();
  }

  PeerCache* peer_cache() const { return peer_cache_.get(); }

  Peer* peer() const { return peer_; }

  // Incomplete connection used to create LegacyPairingState in
  // *BeforeAclConnectionCompletes tests
  FakeBrEdrConnection::WeakPtr incomplete_connection() const {
    return FakeBrEdrConnection::WeakPtr();
  }

  FakeBrEdrConnection* connection() const { return connection_.get(); }

  uint8_t auth_request_count() const { return auth_request_count_; }

 private:
  std::unique_ptr<PeerCache> peer_cache_;
  Peer* peer_;
  std::unique_ptr<FakeBrEdrConnection> connection_;
  uint8_t auth_request_count_;
  fit::closure send_auth_request_callback_;
};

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

  uint8_t call_count() const { return call_count_; }

  // Returns std::nullopt if |call_count_ < 1|, otherwise values from the most
  // recent callback invocation.
  auto& handle() const { return handle_; }
  auto& status() const { return status_; }

 private:
  uint8_t call_count_ = 0;
  std::optional<hci_spec::ConnectionHandle> handle_;
  std::optional<hci::Result<>> status_;
};

TEST_F(LegacyPairingStateTest,
       TestStatusHandlerCorrectlyTracksStatusCallbackInvocations) {
  TestStatusHandler handler;
  EXPECT_EQ(0, handler.call_count());
  EXPECT_FALSE(handler.status());

  LegacyPairingState::StatusCallback status_cb = handler.MakeStatusCallback();
  EXPECT_EQ(0, handler.call_count());
  EXPECT_FALSE(handler.status());

  status_cb(kTestHandle,
            ToResult(pw::bluetooth::emboss::StatusCode::PAIRING_NOT_ALLOWED));

  EXPECT_EQ(1, handler.call_count());
  ASSERT_TRUE(handler.handle());
  EXPECT_EQ(kTestHandle, *handler.handle());
  ASSERT_TRUE(handler.status());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PAIRING_NOT_ALLOWED),
            *handler.status());
}

TEST_F(LegacyPairingStateTest, BuildEstablishedLink) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());

  // |pairing_state|'s temporary |link_key_| is empty
  EXPECT_FALSE(pairing_state.link_key().has_value());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());

  // Connection not complete yet so link key is stored in LegacyPairingState and
  // not the connection
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_TRUE(pairing_state.link_key().has_value());
  EXPECT_EQ(kTestLinkKey, pairing_state.link_key().value());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // Authentication is done and connection gets made by BrEdrConnectionManager.
  // For testing, we manually set the link info using |connection()|
  pairing_state.BuildEstablishedLink(connection()->GetWeakPtr(),
                                     MakeAuthRequestCallback(),
                                     NoOpStatusCallback);

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest, PairingStateStartsAsResponder) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(LegacyPairingStateTest,
       NeverInitiateLegacyPairingBeforeAclConnectionCompletes) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);

  // |auth_cb| is only called if initiation was successful
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest, NeverInitiateLegacyPairingWhenPeerSupportsSSP) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  // Set peer's feature bits to indicate support for SSP
  peer()->SetFeaturePage(
      0,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureSimplePairingControllerSupport));
  peer()->SetFeaturePage(
      1,
      static_cast<uint64_t>(
          hci_spec::LMPFeature::kSecureSimplePairingHostSupport));

  pairing_state.InitiatePairing(NoOpStatusCallback);

  // |auth_cb| is only called if initiation was successful
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(LegacyPairingStateTest,
       SkipPairingIfExistingKeyMeetsSecurityRequirements) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  connection()->set_link_key(kTestLinkKey, kTestLegacyLinkKeyType);

  TestStatusHandler initiator_status_handler;
  pairing_state.InitiatePairing(initiator_status_handler.MakeStatusCallback());

  // |auth_cb| is only called if initiation was successful
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
  ASSERT_EQ(1, initiator_status_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    LegacyPairingStateTest,
    PairingResponderOnLinkKeyRequestReturnsLinkKeyWhenBondDataExistsBeforeAclConnectionCompletes) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));
  EXPECT_FALSE(connection()->ltk().has_value());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());

  // Connection not complete yet so link key is stored in LegacyPairingState and
  // not the connection
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_TRUE(pairing_state.link_key().has_value());
  EXPECT_EQ(kTestLinkKey, pairing_state.link_key().value());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());
}

TEST_F(
    LegacyPairingStateTest,
    PairingResponderOnLinkKeyRequestReturnsLinkKeyWhenBondDataExistsAfterAclConnectionComplete) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));
  EXPECT_FALSE(connection()->ltk().has_value());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());

  // Connection was complete so link key was stored in the connection
  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_FALSE(pairing_state.link_key().has_value());
}

TEST_F(
    LegacyPairingStateTest,
    PairingInitiatorOnLinkKeyRequestReturnsReturnsLinkKeyWhenBondDataExists) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));
  EXPECT_FALSE(connection()->ltk().has_value());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());
  EXPECT_EQ(kTestLinkKey, reply_key.value());

  // Connection was complete so link key was stored in the connection
  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_FALSE(pairing_state.link_key().has_value());
}

TEST_F(
    LegacyPairingStateTest,
    PairingResponderOnLinkKeyRequestReturnsNullWhenBondDataDoesNotExistBeforeAclComplete) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  EXPECT_FALSE(pairing_state.initiator());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  EXPECT_FALSE(reply_key.has_value());
}

TEST_F(
    LegacyPairingStateTest,
    PairingResponderOnLinkKeyRequestReturnsNullWhenBondDataDoesNotExistAfterAclComplete) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  EXPECT_FALSE(reply_key.has_value());
}

TEST_F(LegacyPairingStateTest,
       PairingInitiatorOnLinkKeyRequestReturnsNullWhenBondDataDoesNotExist) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  std::optional<hci_spec::LinkKey> reply_key = pairing_state.OnLinkKeyRequest();
  EXPECT_FALSE(reply_key.has_value());
}

TEST_F(LegacyPairingStateTest, OnLinkKeyRequestReceivedMissingPeerAsserts) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_TRUE(peer_cache()->RemoveDisconnectedPeer(peer()->identifier()));

  ASSERT_DEATH_IF_SUPPORTED(
      {
        [[maybe_unused]] std::optional<hci_spec::LinkKey> reply_key =
            pairing_state.OnLinkKeyRequest();
      },
      ".*peer.*");
}

TEST_F(LegacyPairingStateTest,
       NeverInitiateLegacyPairingWithNoNumericOutputCapability) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kNoInputNoOutput);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest, PairingInitiatorWithNoInputGeneratesRandomPin) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_TRUE(pin_code.value() >= 0);
  ASSERT_TRUE(pin_code.value() <= 9999);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest,
       PairingInitiatorWithYesNoInputGeneratesRandomPin) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_TRUE(pin_code.value() >= 0);
  ASSERT_TRUE(pin_code.value() <= 9999);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest,
       PairingInitiatorWithKeyboardInputGeneratesRandomPin) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardDisplay);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_TRUE(pin_code.value() >= 0);
  ASSERT_TRUE(pin_code.value() <= 9999);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest, PairingResponderWithNoInputTriesCommonPins) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_EQ(0, pin_code.value());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest, PairingResponderWithYesNoInputTriesCommonPins) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_EQ(0, pin_code.value());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest,
       PairingResponderWithKeyboardInputNoOutputRequestsUserPasskey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestRandomPinCode);
  });

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_EQ(kTestRandomPinCode, pin_code.value());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(LegacyPairingStateTest,
       PairingResponderWithKeyboardInputDisplayOutputRequestsUserPasskey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardDisplay);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestRandomPinCode);
  });

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());
  ASSERT_EQ(kTestRandomPinCode, pin_code.value());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

TEST_F(
    LegacyPairingStateTest,
    PairingInitiatorFailsPairingWhenAuthenticationCompleteWithErrorCodeReceivedEarly) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            status_handler.status().value());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest,
       InitatorPairingStateSendsAuthenticationRequestOnceForDuplicateRequest) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());
}

TEST_F(LegacyPairingStateTest,
       PairingResponderSetsConnectionLinkKeyBeforeAclConnectionComplete) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestRandomPinCode);
  });

  // Peer has invalid link key so we receive a PIN code request
  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  // Connection not complete yet so link key is stored in LegacyPairingState and
  // not the connection
  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_TRUE(pairing_state.link_key().has_value());
  EXPECT_EQ(kTestLinkKey, pairing_state.link_key().value());
  EXPECT_FALSE(peer()->bredr()->bonded());

  // Completing the ACL connection sets the link key on the connection, starts
  // encryption, and stores the bond once encryption completes.
  TestStatusHandler status_handler;
  pairing_state.BuildEstablishedLink(connection()->GetWeakPtr(),
                                     MakeAuthRequestCallback(),
                                     status_handler.MakeStatusCallback());
  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(1, connection()->start_encryption_count());
  EXPECT_FALSE(peer()->bredr()->bonded());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_TRUE(peer()->bredr()->bonded());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(kTestLinkKeyValue, peer()->bredr()->link_key()->key().value());
}

TEST_F(LegacyPairingStateTest,
       PairingResponderSetsConnectionLinkKeyAfterAclConnectionComplete) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestRandomPinCode);
  });

  // Peer has invalid link key so we receive a PIN code request
  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  ASSERT_TRUE(connection()->ltk());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());

  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(LegacyPairingStateTest,
       PairingInitiatorSetsConnectionLinkKeyAfterAclConnectionComplete) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  EXPECT_FALSE(connection()->ltk().has_value());

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(1, auth_request_count());
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  EXPECT_EQ(0, status_handler.call_count());

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  EXPECT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(kTestLinkKeyValue, pairing_state.link_ltk()->value());
}

void NoOpUserPinCodeCallback(std::optional<uint16_t>) {}

TEST_F(LegacyPairingStateTest, UnexpectedLinkKeyTypeRaisesError) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  // Advance state machine.
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  // Provide an SSP link key when a combination link key was expected
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(
      kTestLinkKeyValue, kTestUnauthenticatedLinkKeyType192));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       UnexpectedEncryptionChangeDoesNotTriggerStatusCallback) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  // Advance state machine.
  pairing_state.InitiatePairing(NoOpStatusCallback);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  ASSERT_EQ(0, connection()->start_encryption_count());
  ASSERT_EQ(0, status_handler.call_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(LegacyPairingStateTest,
       InitiatingPairingOnPairingResponderWaitsForPairingToFinish) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  // Advance state machine as pairing responder.
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  // Try to initiate pairing while pairing is in progress.
  TestStatusHandler status_handler;
  pairing_state.InitiatePairing(status_handler.MakeStatusCallback());
  EXPECT_FALSE(pairing_state.initiator());

  // Keep advancing state machine.
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  // Connection was complete so link key was stored in the connection
  EXPECT_TRUE(connection()->ltk().has_value());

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
  EXPECT_EQ(1, status_handler.call_count());
}

TEST_F(
    LegacyPairingStateTest,
    PairingStateRemainsResponderIfPairingInitiatedWhileResponderPairingInProgress) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(
    LegacyPairingStateTest,
    PairingStateRemainsResponderIfPairingInitiatedWhileWaitingForUserPinCode) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  EXPECT_FALSE(pairing_state.initiator());

  // Leave the PIN code request unanswered so pairing is still waiting for the
  // user when pairing is initiated.
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(0, auth_request_count());
  EXPECT_FALSE(pairing_state.initiator());
}

TEST_F(LegacyPairingStateTest,
       InitiatingPairingAfterErrorTriggersStatusCallbackWithError) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler link_status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   link_status_handler.MakeStatusCallback());

  // Unexpected event should make status callback get called with an error
  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestLegacyLinkKeyType));

  EXPECT_EQ(1, link_status_handler.call_count());
  ASSERT_TRUE(link_status_handler.handle());
  EXPECT_EQ(kTestHandle, *link_status_handler.handle());
  ASSERT_TRUE(link_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *link_status_handler.status());

  // Try to initiate pairing again.
  TestStatusHandler pairing_status_handler;
  pairing_state.InitiatePairing(pairing_status_handler.MakeStatusCallback());

  // The status callback for pairing attempts made after a pairing failure
  // should be rejected as canceled.
  EXPECT_EQ(1, pairing_status_handler.call_count());
  ASSERT_TRUE(pairing_status_handler.handle());
  EXPECT_EQ(kTestHandle, *pairing_status_handler.handle());
  ASSERT_TRUE(pairing_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kCanceled), *pairing_status_handler.status());
}

TEST_F(LegacyPairingStateTest, UnresolvedPairingCallbackIsCalledOnDestruction) {
  TestStatusHandler overall_status, request_status;
  {
    FakePairingDelegate pairing_delegate(kTestLocalIoCap);

    LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                     pairing_delegate.GetWeakPtr(),
                                     connection()->GetWeakPtr(),
                                     /*outgoing_connection=*/false,
                                     &dispatcher(),
                                     MakeAuthRequestCallback(),
                                     overall_status.MakeStatusCallback());
    EXPECT_FALSE(pairing_state.initiator());

    pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
      EXPECT_EQ(peer()->identifier(), peer_id);
      ASSERT_TRUE(cb);
      cb(kTestRandomPinCode);
    });

    // Advance state machine as pairing responder.
    pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

    // Try to initiate pairing while pairing is in progress.
    pairing_state.InitiatePairing(request_status.MakeStatusCallback());
    EXPECT_FALSE(pairing_state.initiator());

    // Keep advancing state machine.
    EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));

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

TEST_F(LegacyPairingStateTest, StatusCallbackMayDestroyPairingState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  std::unique_ptr<LegacyPairingState> pairing_state;
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the LegacyPairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };

  pairing_state =
      std::make_unique<LegacyPairingState>(peer()->GetWeakPtr(),
                                           pairing_delegate.GetWeakPtr(),
                                           connection()->GetWeakPtr(),
                                           /*outgoing_connection=*/false,
                                           &dispatcher(),
                                           MakeAuthRequestCallback(),
                                           status_cb);

  // Unexpected event should make status callback get called with an error
  EXPECT_FALSE(pairing_state->OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));

  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest, PairingInitiatorCallbackMayDestroyPairingState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  std::unique_ptr<LegacyPairingState> pairing_state =
      std::make_unique<LegacyPairingState>(peer()->GetWeakPtr(),
                                           pairing_delegate.GetWeakPtr(),
                                           connection()->GetWeakPtr(),
                                           /*outgoing_connection=*/false,
                                           &dispatcher(),
                                           MakeAuthRequestCallback(),
                                           NoOpStatusCallback);
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the LegacyPairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };
  pairing_state->InitiatePairing(status_cb);

  // Unexpected event should make status callback get called with an error
  EXPECT_FALSE(pairing_state->OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));

  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest,
       PinCodeRequestWithoutPairingDelegateRejectsRequest) {
  TestStatusHandler status_handler;

  // Construct LegacyPairingState with a dead pairing delegate.
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   PairingDelegate::WeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  std::optional<uint16_t> pin_code = 1234;
  bool cb_called = false;

  // An incoming PIN code request when no pairing delegate is registered should
  // be gracefully rejected.
  auto pin_code_cb = [&](std::optional<uint16_t> pin) {
    cb_called = true;
    pin_code = pin;
  };

  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));

  EXPECT_TRUE(cb_called);
  EXPECT_EQ(std::nullopt, pin_code);

  // Pairing status listeners should be notified of pairing failure due to no
  // delegate.
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kNotReady), *status_handler.status());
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
TEST_F(LegacyPairingStateTest, EnableEncryptionFailureMayDestroyPairingState) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);

  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestRandomPinCode);
  });

  auto fail_connection = std::make_unique<StartEncryptionFailsConnection>(
      kTestHandle,
      kLocalAddress,
      kPeerAddress,
      pw::bluetooth::emboss::ConnectionRole::CENTRAL,
      transport()->GetWeakPtr(),
      dispatcher());

  std::unique_ptr<LegacyPairingState> pairing_state;
  bool cb_called = false;
  auto status_cb = [&pairing_state, &cb_called](hci_spec::ConnectionHandle,
                                                hci::Result<> status) {
    EXPECT_TRUE(status.is_error());
    cb_called = true;

    // Note that this lambda is owned by the LegacyPairingState so its
    // captures are invalid after this.
    pairing_state = nullptr;
  };

  pairing_state =
      std::make_unique<LegacyPairingState>(peer()->GetWeakPtr(),
                                           pairing_delegate.GetWeakPtr(),
                                           fail_connection->GetWeakPtr(),
                                           /*outgoing_connection=*/false,
                                           &dispatcher(),
                                           MakeAuthRequestCallback(),
                                           status_cb);

  // Advance state machine as pairing responder.
  pairing_state->OnPinCodeRequest(NoOpUserPinCodeCallback);

  // Failure to enable encryption during link key notification should make
  // status callback get called with an error.
  EXPECT_FALSE(pairing_state->OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));

  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest, TransactionCollision) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  bool cb_called = false;
  auto status_cb = [&cb_called](hci_spec::ConnectionHandle,
                                hci::Result<> status) {
    EXPECT_FALSE(status.is_error());
    cb_called = true;
  };

  pairing_state.InitiatePairing(status_cb);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::LMP_ERROR_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(result);

  EXPECT_FALSE(cb_called);
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest, DifferentTransactionCollisionAsCentral) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  bool cb_called = false;
  auto status_cb = [&cb_called](hci_spec::ConnectionHandle,
                                hci::Result<> status) {
    EXPECT_FALSE(status.is_error());
    cb_called = true;
  };

  pairing_state.InitiatePairing(status_cb);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(result);
  EXPECT_FALSE(cb_called);

  // Ensure we don't retry as a Central
  RunFor(LegacyPairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(1, connection()->start_encryption_count());

  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest, DifferentTransactionCollisionAsPeripheral) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  bool cb_called = false;
  auto status_cb = [&cb_called](hci_spec::ConnectionHandle,
                                hci::Result<> status) {
    EXPECT_FALSE(status.is_error());
    cb_called = true;
  };

  pairing_state.InitiatePairing(status_cb);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(result);
  EXPECT_FALSE(cb_called);

  // Ensure we retry after kDelayRetryEnableEncryption amount of time
  RunFor(LegacyPairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(2, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest,
       MultipleDifferentTransactionCollisionsAsPeripheral) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  bool cb_called = false;
  auto status_cb = [&cb_called](hci_spec::ConnectionHandle,
                                hci::Result<> status) {
    EXPECT_FALSE(status.is_error());
    cb_called = true;
  };

  pairing_state.InitiatePairing(status_cb);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());

  // Trigger the first collision event. This should schedule a retry.
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(result);
  EXPECT_FALSE(cb_called);

  // Advance halfway through the retry delay and trigger a second collision
  // event before the retry timer fires. This should be ignored without
  // resetting the retry timer.
  RunFor(LegacyPairingState::kDelayRetryEnableEncryption / 2);
  ASSERT_EQ(1, connection()->start_encryption_count());
  connection()->TriggerEncryptionChangeCallback(result);
  EXPECT_FALSE(cb_called);

  // Run for the remaining half of the delay and ensure that retry runs on
  // the original schedule.
  RunFor(LegacyPairingState::kDelayRetryEnableEncryption / 2);
  ASSERT_EQ(2, connection()->start_encryption_count());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_TRUE(cb_called);
}

TEST_F(LegacyPairingStateTest,
       DifferentTransactionCollisionRetryNotCalledIfSucceeded) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  bool cb_called = false;
  auto status_cb = [&cb_called](hci_spec::ConnectionHandle,
                                hci::Result<> status) {
    EXPECT_FALSE(status.is_error());
    cb_called = true;
  };

  pairing_state.InitiatePairing(status_cb);
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  hci::Result<bool> result(tc_result.take_error());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(result);
  EXPECT_FALSE(cb_called);

  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_TRUE(cb_called);

  // Ensure we don't retry if we succeeded in enabling encryption before the
  // retry handler is called
  RunFor(LegacyPairingState::kDelayRetryEnableEncryption);
  ASSERT_EQ(1, connection()->start_encryption_count());
}

TEST_F(LegacyPairingStateTest, NonE0EncryptionFailsLegacyPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  std::optional<hci::Result<>> pairing_status;
  pairing_state.InitiatePairing(
      [&pairing_status](hci_spec::ConnectionHandle, hci::Result<> status) {
        pairing_status = status;
      });
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  ASSERT_TRUE(pairing_status.has_value());
  EXPECT_EQ(ToResult(HostError::kFailed), *pairing_status);
}

TEST_F(LegacyPairingStateTest,
       EncryptionRetryAfterLinkDestroyedFailsGracefully) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
  pairing_state.SetPairingDelegate(pairing_delegate.GetWeakPtr());

  std::optional<hci::Result<>> pairing_status;
  pairing_state.InitiatePairing(
      [&pairing_status](hci_spec::ConnectionHandle, hci::Result<> status) {
        pairing_status = status;
      });
  static_cast<void>(pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  ASSERT_EQ(1, connection()->start_encryption_count());

  auto tc_result = ToResult(
      pw::bluetooth::emboss::StatusCode::DIFFERENT_TRANSACTION_COLLISION);
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::OFF);
  connection()->TriggerEncryptionChangeCallback(
      hci::Result<bool>(tc_result.take_error()));
  EXPECT_FALSE(pairing_status.has_value());

  DestroyConnection();

  RunFor(LegacyPairingState::kDelayRetryEnableEncryption);
  ASSERT_TRUE(pairing_status.has_value());
  EXPECT_EQ(ToResult(HostError::kLinkDisconnected), *pairing_status);
}

// Event injectors. Return values are necessarily ignored in order to make types
// match, so don't use these functions to test return values. Likewise,
// arguments have been filled with test defaults for a successful pairing flow.
void LinkKeyRequest(LegacyPairingState* pairing_state) {
  static_cast<void>(pairing_state->OnLinkKeyRequest());
}
void PinCodeRequest(LegacyPairingState* pairing_state) {
  pairing_state->OnPinCodeRequest(NoOpUserPinCodeCallback);
}
void LinkKeyNotification(LegacyPairingState* pairing_state) {
  // The result depends on the state under test (a key of this type is only
  // accepted in kWaitLinkKey), so HandlesLegacyEvent tests check the outcome
  // via the status handler instead.
  static_cast<void>(pairing_state->OnLinkKeyNotification(
      kTestLinkKeyValue, kTestLegacyLinkKeyType));
}
void AuthenticationComplete(LegacyPairingState* pairing_state) {
  pairing_state->OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
}

// Test suite fixture that genericizes an injected pairing state event. The
// event being tested should be retrieved with the GetParam method, which
// returns a default event injector. For example:
//
//   LegacyPairingState pairing_state;
//   GetParam()(&pairing_state);
//
// This is named so that the instantiated test description looks correct:
//
//   LegacyPairingStateTest/HandlesLegacyEvent.<test case>/<index of event>
class HandlesLegacyEvent
    : public LegacyPairingStateTest,
      public ::testing::WithParamInterface<void (*)(LegacyPairingState*)> {
 public:
  void SetUp() override {
    LegacyPairingStateTest::SetUp();

    pairing_delegate_ = std::make_unique<NoOpPairingDelegate>(kTestLocalIoCap);
    pairing_state_ = std::make_unique<LegacyPairingState>(
        peer()->GetWeakPtr(),
        pairing_delegate_->GetWeakPtr(),
        connection()->GetWeakPtr(),
        /*outgoing_connection=*/false,
        &dispatcher(),
        MakeAuthRequestCallback(),
        status_handler_.MakeStatusCallback());
    pairing_state().SetPairingDelegate(pairing_delegate_->GetWeakPtr());
  }

  void TearDown() override {
    pairing_state_.reset();
    LegacyPairingStateTest::TearDown();
  }

  const TestStatusHandler& status_handler() const { return status_handler_; }
  LegacyPairingState& pairing_state() { return *pairing_state_; }

  // Returns an event injector that was passed to INSTANTIATE_TEST_SUITE_P.
  static auto* event() { return GetParam(); }

  void InjectEvent() { event()(&pairing_state()); }

 private:
  TestStatusHandler status_handler_;
  std::unique_ptr<NoOpPairingDelegate> pairing_delegate_;
  std::unique_ptr<LegacyPairingState> pairing_state_;
};

// The tests here and below exercise that LegacyPairingState successfully
// advances through the expected pairing flow and generates errors when the
// pairing flow occurs out of order. This is intended to cover its internal
// state machine transitions and not the side effects.
INSTANTIATE_TEST_SUITE_P(LegacyPairingStateTest,
                         HandlesLegacyEvent,
                         ::testing::Values(LinkKeyRequest,
                                           PinCodeRequest,
                                           LinkKeyNotification,
                                           AuthenticationComplete));

TEST_P(HandlesLegacyEvent, InIdleState) {
  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest || event() == PinCodeRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().handle());
    EXPECT_EQ(kTestHandle, *status_handler().handle());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InInitiatorWaitLinkKeyRequestState) {
  // Advance state machine
  pairing_state().InitiatePairing(NoOpStatusCallback);

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InWaitPinCodeRequestState) {
  // Advance state machine.
  pairing_state().InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == PinCodeRequest) {
    EXPECT_EQ(0, status_handler().call_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InWaitUserPinCodeStateAsResponder) {
  // Advance state machine.
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  ASSERT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
}

TEST_P(HandlesLegacyEvent, InWaitUserPinCodeStateAsInitiator) {
  // Advance state machine.
  pairing_state().InitiatePairing(NoOpStatusCallback);
  EXPECT_EQ(std::nullopt, pairing_state().OnLinkKeyRequest());
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  ASSERT_EQ(0, status_handler().call_count());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
}

TEST_P(HandlesLegacyEvent, InWaitLinkKeyState) {
  auto pairing_delegate =
      std::make_unique<FakePairingDelegate>(kTestLocalIoCap);
  pairing_state().SetPairingDelegate(pairing_delegate->GetWeakPtr());

  pairing_delegate->SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  // Advance state machine.
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_EQ(0, connection()->start_encryption_count());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyNotification) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InInitiatorWaitAuthCompleteSkippingLegacyPairing) {
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));

  // Advance state machine
  pairing_state().InitiatePairing(NoOpStatusCallback);
  EXPECT_NE(std::nullopt, pairing_state().OnLinkKeyRequest());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == AuthenticationComplete) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InInitiatorWaitAuthCompleteAfterLegacyPairing) {
  auto pairing_delegate =
      std::make_unique<FakePairingDelegate>(kTestLocalIoCap);
  pairing_state().SetPairingDelegate(pairing_delegate->GetWeakPtr());

  pairing_delegate->SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  // Advance state machine.
  pairing_state().InitiatePairing(NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));
  EXPECT_TRUE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == AuthenticationComplete) {
    EXPECT_EQ(0, status_handler().call_count());
    EXPECT_EQ(1, connection()->start_encryption_count());
  } else {
    EXPECT_EQ(1, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InIdleStateAfterOnePairing) {
  auto pairing_delegate =
      std::make_unique<FakePairingDelegate>(kTestLocalIoCap);
  pairing_state().SetPairingDelegate(pairing_delegate->GetWeakPtr());

  pairing_delegate->SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  if (event() == PinCodeRequest) {
    pairing_delegate->SetRequestPasskeyCallback(
        [this](PeerId peer_id, auto cb) {
          EXPECT_EQ(peer()->identifier(), peer_id);
          ASSERT_TRUE(cb);
          cb(kTestDefaultPinCode);
        });
  }

  // Advance state machine.
  pairing_state().InitiatePairing(NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  EXPECT_TRUE(pairing_state().initiator());

  // Successfully enabling encryption should allow pairing to start again.
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(fit::ok(), *status_handler().status());
  EXPECT_FALSE(pairing_state().initiator());

  RETURN_IF_FATAL(InjectEvent());
  if (event() == LinkKeyRequest || event() == PinCodeRequest) {
    EXPECT_EQ(1, status_handler().call_count());
  } else {
    EXPECT_EQ(2, status_handler().call_count());
    ASSERT_TRUE(status_handler().status());
    EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
  }
}

TEST_P(HandlesLegacyEvent, InFailedStateAfterAuthenticationFailed) {
  auto pairing_delegate =
      std::make_unique<FakePairingDelegate>(kTestLocalIoCap);
  pairing_state().SetPairingDelegate(pairing_delegate->GetWeakPtr());

  pairing_delegate->SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  // Advance state machine.
  pairing_state().InitiatePairing(NoOpStatusCallback);
  static_cast<void>(pairing_state().OnLinkKeyRequest());
  pairing_state().OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state().OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));

  // Inject failure status.
  pairing_state().OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE);
  EXPECT_EQ(1, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_FALSE(status_handler().status()->is_ok());

  RETURN_IF_FATAL(InjectEvent());
  EXPECT_EQ(2, status_handler().call_count());
  ASSERT_TRUE(status_handler().status());
  EXPECT_EQ(ToResult(HostError::kFailed), status_handler().status());
}
TEST_F(LegacyPairingStateTest, CompletePairingRequestsUpdatesKeySize) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);

  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  pairing_state.InitiatePairing(NoOpStatusCallback);
  EXPECT_TRUE(pairing_state.initiator());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());

  std::optional<uint16_t> pin_code;
  auto pin_code_cb = [&pin_code](std::optional<uint16_t> pin) {
    pin_code = pin;
  };
  pairing_state.OnPinCodeRequest(std::move(pin_code_cb));
  ASSERT_TRUE(pin_code.has_value());

  connection()->set_encryption_key_size(7);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);

  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(7u, pairing_state.security_properties().enc_key_size());
  ASSERT_TRUE(peer()->bredr()->bonded());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(kTestLinkKey, peer()->bredr()->link_key()->key());
  EXPECT_EQ(hci_spec::kBrEdrLinkKeySize,
            peer()->bredr()->link_key()->security().enc_key_size());
}

TEST_F(LegacyPairingStateTest,
       RePairingWithSmallerSessionKeySizeReplacesCombinationBond) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  const sm::LTK kExistingBond(
      sm::SecurityProperties(kTestLegacyLinkKeyType,
                             hci_spec::kBrEdrLinkKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(kExistingBond));

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_TRUE(pairing_state.initiator());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());

  // Peer reports missing key; re-initiate pairing.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());

  std::optional<uint16_t> pin_code;
  pairing_state.OnPinCodeRequest(
      [&pin_code](std::optional<uint16_t> pin) { pin_code = pin; });
  ASSERT_TRUE(pin_code.has_value());

  const UInt128 kNewLinkKeyValue = UInt128::FromLittleEndian(
      {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9});
  connection()->set_encryption_key_size(7);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kNewLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  ASSERT_TRUE(initiator_handler.status().has_value());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());

  EXPECT_EQ(7u, pairing_state.security_properties().enc_key_size());
  ASSERT_TRUE(peer()->bredr()->link_key().has_value());
  EXPECT_EQ(kNewLinkKeyValue, peer()->bredr()->link_key()->key().value());
  EXPECT_EQ(hci_spec::kBrEdrLinkKeySize,
            peer()->bredr()->link_key()->security().enc_key_size());
}

TEST_F(LegacyPairingStateTest, EncryptionDisableUpdatesSecurityProperties) {
  NoOpPairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  // Set some initial secure properties.
  pairing_state.security_properties() = sm::SecurityProperties(
      /*encrypted=*/true,
      /*authenticated=*/true,
      /*secure_connections=*/false,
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
  pairing_state.InitiatePairing(initiate_status_handler.MakeStatusCallback());
  EXPECT_EQ(1, initiate_status_handler.call_count());
  ASSERT_TRUE(initiate_status_handler.status());
  EXPECT_EQ(ToResult(HostError::kCanceled), *initiate_status_handler.status());
}

TEST_F(LegacyPairingStateTest, PeerMayChangeLinkKeyWhenInIdleState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  connection()->set_link_key(kTestLinkKey, kTestLegacyLinkKeyType);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestChangedLinkKeyValue, connection()->ltk()->value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestLegacyLinkKeyType, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(0, connection()->start_encryption_count());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());

  // Preserving the key type lets InitiatePairing() succeed without re-pairing.
  TestStatusHandler initiate_status_handler;
  pairing_state.InitiatePairing(initiate_status_handler.MakeStatusCallback());
  EXPECT_EQ(0, auth_request_count());
  ASSERT_EQ(1, initiate_status_handler.call_count());
  ASSERT_TRUE(initiate_status_handler.status());
  EXPECT_EQ(fit::ok(), *initiate_status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       PeerMayChangeLinkKeyWhileWaitingForEncryptionOnBondedReconnect) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));

  ASSERT_EQ(kTestLinkKey, pairing_state.OnLinkKeyRequest());
  ASSERT_EQ(0, connection()->start_encryption_count());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestChangedLinkKeyValue, connection()->ltk()->value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestLegacyLinkKeyType, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest,
       PeerMayChangeLinkKeyWhileWaitingForEncryptionAfterFreshPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  ASSERT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  ASSERT_EQ(1, connection()->start_encryption_count());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                  kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestChangedLinkKeyValue, connection()->ltk()->value());
  ASSERT_TRUE(connection()->ltk_type().has_value());
  EXPECT_EQ(kTestLegacyLinkKeyType, connection()->ltk_type().value());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_TRUE(peer()->MutBrEdr().is_pairing());

  connection()->TriggerEncryptionChangeCallback(fit::ok(true));
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyDuringPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.handle());
  EXPECT_EQ(kTestHandle, *status_handler.handle());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyDuringPairingBeforeAclConnectionCompletes) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetRequestPasskeyCallback([this](PeerId peer_id, auto cb) {
    EXPECT_EQ(peer()->identifier(), peer_id);
    ASSERT_TRUE(cb);
    cb(kTestDefaultPinCode);
  });

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());

  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(pairing_state.link_key().has_value());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyBeforeAclConnectionCompletes) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));
  EXPECT_FALSE(pairing_state.link_key().has_value());
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyBeforeAclConnectionCompletesInWaitEncryption) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));

  ASSERT_EQ(kTestLinkKey, pairing_state.OnLinkKeyRequest());
  ASSERT_TRUE(peer()->MutBrEdr().is_pairing());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(pairing_state.link_key().has_value());
  ASSERT_TRUE(peer()->MutBrEdr().link_key().has_value());
  EXPECT_EQ(kTestLinkKey, peer()->MutBrEdr().link_key()->key());
  EXPECT_FALSE(peer()->MutBrEdr().is_pairing());
}

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyWithDeadLink) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  connection()->set_link_key(kTestLinkKey, kTestLegacyLinkKeyType);

  DestroyConnection();
  RunUntilIdle();

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                   kTestChangedLinkKeyType));
  EXPECT_EQ(0, status_handler.call_count());
}

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyWithoutCurrentKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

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

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyWithoutCurrentKeyType) {
  class SetLtkOnlyConnection : public hci::BrEdrConnection {
   public:
    using hci::BrEdrConnection::BrEdrConnection;
    using hci::BrEdrConnection::set_ltk;
  };

  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  constexpr hci_spec::ConnectionHandle kTempHandle(0x0A0D);
  auto temp_connection = std::make_unique<SetLtkOnlyConnection>(
      kTempHandle,
      kLocalAddress,
      kPeerAddress,
      pw::bluetooth::emboss::ConnectionRole::CENTRAL,
      transport()->GetWeakPtr(),
      dispatcher());
  temp_connection->set_ltk(kTestLinkKey);
  ASSERT_TRUE(temp_connection->ltk().has_value());
  ASSERT_FALSE(temp_connection->ltk_type().has_value());

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   temp_connection->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  ASSERT_TRUE(temp_connection->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, temp_connection->ltk()->value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());

  const auto kDisconnectRsp =
      testing::CommandStatusPacket(hci_spec::kDisconnect);
  EXPECT_CMD_PACKET_OUT(
      test_device(), testing::DisconnectPacket(kTempHandle), &kDisconnectRsp);
  temp_connection.reset();
  RunUntilIdle();
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyInInitiatorWaitLinkKeyRequestState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  pairing_state.InitiatePairing(NoOpStatusCallback);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyInWaitPinCodeRequestState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  pairing_state.InitiatePairing(NoOpStatusCallback);
  ASSERT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyInWaitUserPinCodeState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  EXPECT_FALSE(connection()->ltk().has_value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       PeerMayNotChangeLinkKeyInInitiatorWaitAuthCompleteState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey)));

  pairing_state.InitiatePairing(NoOpStatusCallback);
  ASSERT_EQ(kTestLinkKey, pairing_state.OnLinkKeyRequest());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(1, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

TEST_F(LegacyPairingStateTest, PeerMayNotChangeLinkKeyInFailedState) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());
  connection()->set_link_key(kTestLinkKey, kTestLegacyLinkKeyType);

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestLegacyLinkKeyType));
  ASSERT_EQ(1, status_handler.call_count());

  EXPECT_FALSE(pairing_state.OnLinkKeyNotification(kTestChangedLinkKeyValue,
                                                   kTestChangedLinkKeyType));

  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKeyValue, connection()->ltk()->value());
  EXPECT_EQ(2, status_handler.call_count());
  ASSERT_TRUE(status_handler.status());
  EXPECT_EQ(ToResult(HostError::kFailed), *status_handler.status());
}

#ifndef NINSPECT
TEST_F(LegacyPairingStateTest, Inspect) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);

  TestStatusHandler status_handler;

  inspect::Inspector inspector;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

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

TEST_F(LegacyPairingStateTest, OnLinkKeyRequestRecallsValidSub16ByteLinkKey) {
  NoOpPairingDelegate pairing_delegate(kTestLocalIoCap);
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);

  sm::LTK min_size_key(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMinEncryptionKeySize),
      kTestLinkKey);
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(min_size_key));

  std::optional<hci_spec::LinkKey> reply = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply.has_value());
  EXPECT_EQ(kTestLinkKey, *reply);
  ASSERT_TRUE(connection()->ltk().has_value());
  EXPECT_EQ(kTestLinkKey, *connection()->ltk());
}

TEST_F(LegacyPairingStateTest,
       DuplicatePinOrKeyMissingDuringLegacyPairingRetryIsIgnored) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  TestStatusHandler status_handler;
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  auto existing_link_key = sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1u, auth_request_count());

  auto reply_key = pairing_state.OnLinkKeyRequest();
  ASSERT_TRUE(reply_key.has_value());

  // First PIN_OR_KEY_MISSING triggers re-initiation without a link key.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler.call_count());

  // A duplicate/late PIN_OR_KEY_MISSING arriving while waiting for the retry's
  // LinkKeyRequest (kInitiatorWaitLinkKeyRequest) should be ignored.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());
  EXPECT_EQ(0, status_handler.call_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  ASSERT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  ASSERT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(fit::ok(), *initiator_handler.status());

  // Subsequent link key requests should recall the stored bond key now that
  // peer_missing_key_ has been reset.
  EXPECT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
}

TEST_F(LegacyPairingStateTest,
       PinOrKeyMissingDuringLegacyPairingRetryPinExchangeFailsPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/false);
      });

  TestStatusHandler status_handler;
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  auto existing_link_key = sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  std::optional<uint16_t> pin_reply = 1234;
  pairing_state.OnPinCodeRequest(
      [&pin_reply](std::optional<uint16_t> pin) { pin_reply = pin; });
  EXPECT_EQ(std::nullopt, pin_reply);

  // Once the retry enters PIN exchange, PIN_OR_KEY_MISSING terminates pairing.
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *initiator_handler.status());
}

TEST_F(LegacyPairingStateTest,
       PinOrKeyMissingOnRetryAuthCompleteFailsLegacyPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  TestStatusHandler status_handler;
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  auto existing_link_key = sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(2u, auth_request_count());

  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));

  // If the retry's own authentication fails with PIN_OR_KEY_MISSING in
  // kInitiatorWaitAuthComplete, pairing must fail rather than hang or loop.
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

TEST_F(LegacyPairingStateTest,
       PinOrKeyMissingWithoutRetryOnBondedPeerFailsLegacyPairing) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardOnly);
  pairing_delegate.SetRequestPasskeyCallback(
      [](PeerId, auto cb) { cb(/*passkey=*/-1); });

  TestStatusHandler status_handler;
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  auto existing_link_key = sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  std::optional<uint16_t> pin_reply = 1234;
  pairing_state.OnPinCodeRequest(
      [&pin_reply](std::optional<uint16_t> pin) { pin_reply = pin; });
  EXPECT_EQ(std::nullopt, pin_reply);

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
            *status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       NonMissingKeyAuthErrorDuringLegacyPairingRetryFailsPairing) {
  FakePairingDelegate pairing_delegate(kTestLocalIoCap);
  TestStatusHandler status_handler;
  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  auto existing_link_key = sm::LTK(
      sm::SecurityProperties(kTestLegacyLinkKeyType, sm::kMaxEncryptionKeySize),
      kTestLinkKey);
  EXPECT_TRUE(peer()->MutBrEdr().SetBondData(existing_link_key));

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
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

TEST_F(
    LegacyPairingStateTest,
    PinOrKeyMissingInWaitPinCodeRequestAndWaitLinkKeyAndPostNotificationFails) {
  // 1. kWaitPinCodeRequest (right after retry's negative OnLinkKeyRequest).
  {
    FakePairingDelegate delegate(kTestLocalIoCap);
    TestStatusHandler status_handler;
    LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                     delegate.GetWeakPtr(),
                                     connection()->GetWeakPtr(),
                                     /*outgoing_connection=*/true,
                                     &dispatcher(),
                                     MakeAuthRequestCallback(),
                                     status_handler.MakeStatusCallback());
    ASSERT_TRUE(peer()->MutBrEdr().SetBondData(
        sm::LTK(sm::SecurityProperties(kTestLegacyLinkKeyType,
                                       sm::kMaxEncryptionKeySize),
                kTestLinkKey)));

    TestStatusHandler initiator_handler;
    pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
    ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
    ASSERT_TRUE(connection()->ltk().has_value());

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_FALSE(connection()->ltk().has_value());
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(1, status_handler.call_count());
    EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
              *status_handler.status());
    EXPECT_EQ(1, initiator_handler.call_count());
  }

  // 2. kWaitLinkKey (after PIN confirmation, before OnLinkKeyNotification).
  {
    FakePairingDelegate delegate(kTestLocalIoCap);
    delegate.SetDisplayPasskeyCallback(
        [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
          cb(/*confirm=*/true);
        });
    TestStatusHandler status_handler;
    LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                     delegate.GetWeakPtr(),
                                     connection()->GetWeakPtr(),
                                     /*outgoing_connection=*/true,
                                     &dispatcher(),
                                     MakeAuthRequestCallback(),
                                     status_handler.MakeStatusCallback());
    TestStatusHandler initiator_handler;
    pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
    ASSERT_TRUE(pairing_state.OnLinkKeyRequest().has_value());
    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
    pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(1, status_handler.call_count());
    EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
              *status_handler.status());
    EXPECT_EQ(1, initiator_handler.call_count());
  }

  // 3. First-time pairing where peer becomes bonded before
  // OnAuthenticationComplete(PIN_OR_KEY_MISSING) on the new key: must fail
  // rather than starting a bogus missing-key retry, and kNotReady abort resets
  // peer_missing_key_.
  {
    peer()->MutBrEdr().ClearBondData();
    FakePairingDelegate delegate(kTestLocalIoCap);
    delegate.SetDisplayPasskeyCallback(
        [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
          cb(/*confirm=*/true);
        });
    TestStatusHandler status_handler;
    LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                     delegate.GetWeakPtr(),
                                     connection()->GetWeakPtr(),
                                     /*outgoing_connection=*/true,
                                     &dispatcher(),
                                     MakeAuthRequestCallback(),
                                     status_handler.MakeStatusCallback());
    const size_t base_auth_count = auth_request_count();
    TestStatusHandler initiator_handler;
    pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
    EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
    pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
    EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));
    ASSERT_TRUE(peer()->MutBrEdr().SetBondData(
        sm::LTK(sm::SecurityProperties(kTestLegacyLinkKeyType,
                                       sm::kMaxEncryptionKeySize),
                kTestLinkKey)));

    pairing_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(base_auth_count + 1u, auth_request_count());
    EXPECT_EQ(1, status_handler.call_count());
    EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING),
              *status_handler.status());

    // Verify kNotReady abort during retry resets peer_missing_key_.
    connection()->ClearLinkKey();
    LegacyPairingState abort_state(peer()->GetWeakPtr(),
                                   delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/true,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   NoOpStatusCallback);
    TestStatusHandler abort_initiator;
    abort_state.InitiatePairing(abort_initiator.MakeStatusCallback());
    ASSERT_TRUE(abort_state.OnLinkKeyRequest().has_value());
    abort_state.OnAuthenticationComplete(
        pw::bluetooth::emboss::StatusCode::PIN_OR_KEY_MISSING);
    EXPECT_EQ(std::nullopt, abort_state.OnLinkKeyRequest());
    abort_state.SetPairingDelegate(PairingDelegate::WeakPtr());
    abort_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
    ASSERT_EQ(1, abort_initiator.call_count());
    EXPECT_EQ(ToResult(HostError::kNotReady), *abort_initiator.status());
    EXPECT_TRUE(abort_state.OnLinkKeyRequest().has_value());
  }
}

TEST_F(LegacyPairingStateTest, EncryptionFailureDoesNotStoreBond) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  EXPECT_FALSE(peer()->bredr()->bonded());

  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->TriggerEncryptionChangeCallback(
      ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE)
          .take_error());

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(pw::bluetooth::emboss::StatusCode::AUTHENTICATION_FAILURE),
            *initiator_handler.status());
  EXPECT_FALSE(peer()->bredr()->bonded());
  EXPECT_EQ(sm::SecurityProperties(), pairing_state.security_properties());
}

TEST_F(LegacyPairingStateTest,
       UnknownEncryptionKeySizeFailsAndDoesNotStoreBond) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;

  LegacyPairingState pairing_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   connection()->GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher(),
                                   MakeAuthRequestCallback(),
                                   status_handler.MakeStatusCallback());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  TestStatusHandler initiator_handler;
  pairing_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state.OnLinkKeyRequest());
  pairing_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                  kTestLegacyLinkKeyType));
  pairing_state.OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  ASSERT_FALSE(connection()->encryption_key_size().has_value());
  pairing_state.OnEncryptionChange(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *initiator_handler.status());
  EXPECT_FALSE(peer()->bredr()->bonded());
  EXPECT_EQ(sm::SecurityProperties(), pairing_state.security_properties());
}

TEST_F(LegacyPairingStateTest,
       StoreBondCallbackDestroyingPairingStateDuringEncryptionChangeIsSafe) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;

  auto pairing_state =
      std::make_unique<LegacyPairingState>(peer()->GetWeakPtr(),
                                           pairing_delegate.GetWeakPtr(),
                                           connection()->GetWeakPtr(),
                                           /*outgoing_connection=*/false,
                                           &dispatcher(),
                                           MakeAuthRequestCallback(),
                                           status_handler.MakeStatusCallback());

  pairing_delegate.SetDisplayPasskeyCallback(
      [](PeerId, uint32_t, PairingDelegate::DisplayMethod, auto cb) {
        cb(/*confirm=*/true);
      });

  bool callback_ran = false;
  peer_cache()->set_peer_bonded_callback([&](const Peer&) {
    callback_ran = true;
    EXPECT_EQ(sm::kMaxEncryptionKeySize,
              pairing_state->security_properties().enc_key_size());
    pairing_state.reset();
  });

  pairing_state->InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_EQ(std::nullopt, pairing_state->OnLinkKeyRequest());
  pairing_state->OnPinCodeRequest(NoOpUserPinCodeCallback);
  EXPECT_TRUE(pairing_state->OnLinkKeyNotification(kTestLinkKeyValue,
                                                   kTestLegacyLinkKeyType));
  pairing_state->OnAuthenticationComplete(
      pw::bluetooth::emboss::StatusCode::SUCCESS);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_TRUE(callback_ran);
  EXPECT_FALSE(pairing_state);
  EXPECT_TRUE(peer()->bredr()->bonded());
  EXPECT_EQ(0, status_handler.call_count());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kLinkDisconnected),
            *initiator_handler.status());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyIgnoresPreAclCombinationRecalledKey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kLegacyBond(
      sm::SecurityProperties(hci_spec::LinkKeyType::kCombination,
                             hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kLegacyBond));

  LegacyPairingState pre_acl_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  pre_acl_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  EXPECT_EQ(std::nullopt, pre_acl_state.OnLinkKeyRequest());
  EXPECT_EQ(std::nullopt, pre_acl_state.link_key());
  EXPECT_FALSE(pre_acl_state.is_pairing());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyIgnoresP192AuthenticatedRecalledKey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kP192AuthBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination192,
          hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kP192AuthBond));

  TestStatusHandler status_handler;
  LegacyPairingState established_state(peer()->GetWeakPtr(),
                                       pairing_delegate.GetWeakPtr(),
                                       connection()->GetWeakPtr(),
                                       /*outgoing_connection=*/false,
                                       &dispatcher(),
                                       MakeAuthRequestCallback(),
                                       status_handler.MakeStatusCallback());
  established_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  EXPECT_EQ(std::nullopt, established_state.OnLinkKeyRequest());
  EXPECT_EQ(std::nullopt, connection()->ltk());
  EXPECT_FALSE(established_state.is_pairing());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyAcceptsPreAclScAuthenticatedRecalledKey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kP256AuthBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kP256AuthBond));

  LegacyPairingState pre_acl_sc_state(peer()->GetWeakPtr(),
                                      pairing_delegate.GetWeakPtr(),
                                      /*outgoing_connection=*/false,
                                      &dispatcher());
  pre_acl_sc_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  std::optional<hci_spec::LinkKey> recalled =
      pre_acl_sc_state.OnLinkKeyRequest();
  ASSERT_TRUE(recalled.has_value());
  EXPECT_EQ(kP256AuthBond.key(), *recalled);
  EXPECT_EQ(kP256AuthBond.key(), pre_acl_sc_state.link_key());

  TestStatusHandler status_handler;
  pre_acl_sc_state.BuildEstablishedLink(connection()->GetWeakPtr(),
                                        MakeAuthRequestCallback(),
                                        status_handler.MakeStatusCallback());
  EXPECT_EQ(hci_spec::LinkKeyType::kAuthenticatedCombination256,
            connection()->ltk_type());
  EXPECT_TRUE(connection()->use_secure_connections());

  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(sm::SecurityLevel::kSecureAuthenticated,
            pre_acl_sc_state.security_properties().level());
}

TEST_F(LegacyPairingStateTest, RecalledScBondRejectsE0Encryption) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kP256AuthBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kP256AuthBond));

  TestStatusHandler status_handler;
  LegacyPairingState state(peer()->GetWeakPtr(),
                           pairing_delegate.GetWeakPtr(),
                           connection()->GetWeakPtr(),
                           /*outgoing_connection=*/false,
                           &dispatcher(),
                           MakeAuthRequestCallback(),
                           status_handler.MakeStatusCallback());
  ASSERT_TRUE(state.OnLinkKeyRequest().has_value());
  connection()->set_encryption_status(pw::bluetooth::emboss::EncryptionStatus::
                                          ON_WITH_E0_FOR_BREDR_OR_AES_FOR_LE);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_EQ(sm::SecurityProperties(), state.security_properties());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyRejectsPreAclPinCodeRequest) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  LegacyPairingState pre_acl_state(peer()->GetWeakPtr(),
                                   pairing_delegate.GetWeakPtr(),
                                   /*outgoing_connection=*/false,
                                   &dispatcher());
  pre_acl_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  bool pin_replied = false;
  std::optional<uint16_t> pin;
  pre_acl_state.OnPinCodeRequest([&](std::optional<uint16_t> reply) {
    pin_replied = true;
    pin = reply;
  });
  EXPECT_TRUE(pin_replied);
  EXPECT_EQ(std::nullopt, pin);
  EXPECT_FALSE(pre_acl_state.is_pairing());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyRejectsInitiatePairingWithoutScBond) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  TestStatusHandler status_handler;
  TestStatusHandler initiator_handler;
  LegacyPairingState established_state(peer()->GetWeakPtr(),
                                       pairing_delegate.GetWeakPtr(),
                                       connection()->GetWeakPtr(),
                                       /*outgoing_connection=*/true,
                                       &dispatcher(),
                                       MakeAuthRequestCallback(),
                                       status_handler.MakeStatusCallback());
  established_state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  established_state.InitiatePairing(initiator_handler.MakeStatusCallback());
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_EQ(1, initiator_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *initiator_handler.status());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyRejectsLinkKeyNotificationAfterModeSwitch) {
  FakePairingDelegate kb_delegate(sm::IOCapability::kKeyboardDisplay);
  kb_delegate.SetRequestPasskeyCallback(
      [](PeerId, auto cb) { cb(/*passkey=*/0); });
  TestStatusHandler status_handler;
  LegacyPairingState state(peer()->GetWeakPtr(),
                           kb_delegate.GetWeakPtr(),
                           connection()->GetWeakPtr(),
                           /*outgoing_connection=*/false,
                           &dispatcher(),
                           MakeAuthRequestCallback(),
                           status_handler.MakeStatusCallback());
  state.OnPinCodeRequest(NoOpUserPinCodeCallback);
  state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  EXPECT_FALSE(
      state.OnLinkKeyNotification(kTestLinkKeyValue, kTestLegacyLinkKeyType));
  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyRejectsRecalledScBondWithShortAesKey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kP256AuthBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kP256AuthBond));

  TestStatusHandler status_handler;
  LegacyPairingState state(peer()->GetWeakPtr(),
                           pairing_delegate.GetWeakPtr(),
                           connection()->GetWeakPtr(),
                           /*outgoing_connection=*/false,
                           &dispatcher(),
                           MakeAuthRequestCallback(),
                           status_handler.MakeStatusCallback());
  state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  ASSERT_TRUE(state.OnLinkKeyRequest().has_value());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize - 1);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(ToResult(HostError::kInsufficientSecurity),
            *status_handler.status());
  EXPECT_EQ(sm::SecurityProperties(), state.security_properties());
}

TEST_F(LegacyPairingStateTest,
       SecureConnectionsOnlyAcceptsRecalledScBondWith16ByteAesKey) {
  FakePairingDelegate pairing_delegate(sm::IOCapability::kDisplayOnly);
  const sm::LTK kP256AuthBond(
      sm::SecurityProperties(
          hci_spec::LinkKeyType::kAuthenticatedCombination256,
          hci_spec::kBrEdrLinkKeySize),
      hci_spec::LinkKey(kTestLinkKeyValue, 0, 0));
  ASSERT_TRUE(peer()->MutBrEdr().SetBondData(kP256AuthBond));

  TestStatusHandler status_handler;
  size_t auth_requests = 0;
  LegacyPairingState state(
      peer()->GetWeakPtr(),
      pairing_delegate.GetWeakPtr(),
      connection()->GetWeakPtr(),
      /*outgoing_connection=*/true,
      &dispatcher(),
      [&]() { ++auth_requests; },
      status_handler.MakeStatusCallback());
  state.set_security_mode(BrEdrSecurityMode::SecureConnectionsOnly);
  ASSERT_TRUE(state.OnLinkKeyRequest().has_value());
  connection()->set_encryption_status(
      pw::bluetooth::emboss::EncryptionStatus::ON_WITH_AES_FOR_BREDR);
  connection()->set_encryption_key_size(sm::kMaxEncryptionKeySize);
  connection()->TriggerEncryptionChangeCallback(fit::ok(true));

  EXPECT_EQ(1, status_handler.call_count());
  EXPECT_EQ(fit::ok(), *status_handler.status());
  EXPECT_EQ(sm::SecurityLevel::kSecureAuthenticated,
            state.security_properties().level());

  TestStatusHandler fast_path_handler;
  state.InitiatePairing(fast_path_handler.MakeStatusCallback());
  EXPECT_EQ(0u, auth_requests);
  EXPECT_EQ(1, fast_path_handler.call_count());
  EXPECT_EQ(fit::ok(), *fast_path_handler.status());
}

#ifndef NINSPECT
TEST_F(LegacyPairingStateTest,
       DiscardingPreAclAcceptedLinkKeyIncrementsBondFailureMetric) {
  inspect::Inspector inspector;
  peer_cache()->AttachInspect(inspector.GetRoot(), "peers");

  FakePairingDelegate pairing_delegate(sm::IOCapability::kKeyboardDisplay);
  pairing_delegate.SetRequestPasskeyCallback(
      [](PeerId, auto cb) { cb(/*passkey=*/0); });

  {
    LegacyPairingState pre_acl_state(peer()->GetWeakPtr(),
                                     pairing_delegate.GetWeakPtr(),
                                     /*outgoing_connection=*/false,
                                     &dispatcher());
    pre_acl_state.OnPinCodeRequest(NoOpUserPinCodeCallback);
    EXPECT_TRUE(pre_acl_state.OnLinkKeyNotification(kTestLinkKeyValue,
                                                    kTestLegacyLinkKeyType));
  }

  inspect::Hierarchy hierarchy = bt::testing::ReadInspect(inspector);
  const inspect::Hierarchy* bredr_metrics =
      hierarchy.GetByPath({"peers", "metrics", "bredr"});
  ASSERT_NE(bredr_metrics, nullptr);
  const auto* failure_prop =
      bredr_metrics->node().get_property<inspect::UintPropertyValue>(
          "bond_failure_events");
  ASSERT_NE(failure_prop, nullptr);
  EXPECT_EQ(1u, failure_prop->value());
  EXPECT_FALSE(peer()->bredr()->bonded());
}
#endif  // NINSPECT

}  // namespace
}  // namespace bt::gap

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

#include "pw_bluetooth_sapphire/internal/host/gap/peer.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <pw_assert/check.h>
#include <pw_async/fake_dispatcher_fixture.h>

#include <algorithm>
#include <vector>

#include "pw_bluetooth_sapphire/internal/host/common/advertising_data.h"
#include "pw_bluetooth_sapphire/internal/host/common/byte_buffer.h"
#include "pw_bluetooth_sapphire/internal/host/common/manufacturer_names.h"
#include "pw_bluetooth_sapphire/internal/host/common/supplement_data.h"
#include "pw_bluetooth_sapphire/internal/host/hci-spec/util.h"
#include "pw_bluetooth_sapphire/internal/host/testing/inspect_util.h"
#include "pw_bluetooth_sapphire/internal/host/transport/emboss_packet.h"

namespace bt::gap {
namespace {

#ifndef NINSPECT
using namespace inspect::testing;
using bt::testing::GetInspectValue;
using bt::testing::ReadInspect;

constexpr uint16_t kManufacturer = 0x0001;
constexpr uint16_t kSubversion = 0x0002;
#endif  // NINSPECT

const StaticByteBuffer kAdvData(0x05,  // Length
                                0x09,  // AD type: Complete Local Name
                                'T',
                                'e',
                                's',
                                't');

const StaticByteBuffer kInvalidAdvData{
    // 32 bit service UUIDs are supposed to be 4 bytes, but the value in this
    // TLV field is only 3
    // bytes long, hence the AdvertisingData is not valid.
    0x04,
    static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
    0x01,
    0x02,
    0x03,
};

const bt::sm::LTK kLTK;

const DeviceAddress kAddrLePublic(DeviceAddress::Type::kLEPublic,
                                  {1, 2, 3, 4, 5, 6});
const DeviceAddress kAddrLeRandom(DeviceAddress::Type::kLERandom,
                                  {1, 2, 3, 4, 5, 6});
const DeviceAddress kAddrBrEdr(DeviceAddress::Type::kBREDR,
                               {0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA});
// LE Public Device Address that has the same value as a BR/EDR BD_ADDR, e.g. on
// a dual-mode device.
const DeviceAddress kAddrLeAlias(DeviceAddress::Type::kLEPublic,
                                 {0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA});

const bt::sm::LTK kSecureBrEdrKey(
    sm::SecurityProperties(/*encrypted=*/true,
                           /*authenticated=*/true,
                           /*secure_connections=*/true,
                           sm::kMaxEncryptionKeySize),
    hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));
const bt::sm::LTK kLessSecureBrEdrKey(
    sm::SecurityProperties(/*encrypted=*/true,
                           /*authenticated=*/true,
                           /*secure_connections=*/false,
                           sm::kMaxEncryptionKeySize),
    hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));
const bt::sm::LTK kSecureBrEdrKey2(
    sm::SecurityProperties(/*encrypted=*/true,
                           /*authenticated=*/true,
                           /*secure_connections=*/true,
                           sm::kMaxEncryptionKeySize),
    hci_spec::LinkKey(UInt128::FromLittleEndian({5}), 6, 7));

class PeerTest : public pw::async::test::FakeDispatcherFixture {
 public:
  PeerTest() = default;

  void SetUp() override {
    // Set up a default peer.
    SetUpPeer(/*address=*/kAddrLePublic, /*connectable=*/true);
  }

  void TearDown() override { peer_.reset(); }

 protected:
  // Can be used to override or reset the default peer. Resets metrics to
  // prevent interference between peers (e.g. by metrics updated in
  // construction).
  void SetUpPeer(const DeviceAddress& address, bool connectable) {
    address_ = address;
    peer_ = std::make_unique<Peer>(
        fit::bind_member<&PeerTest::NotifyListenersCallback>(this),
        fit::bind_member<&PeerTest::UpdateExpiryCallback>(this),
        fit::bind_member<&PeerTest::DualModeCallback>(this),
        fit::bind_member<&PeerTest::StoreLowEnergyBondCallback>(this),
        PeerId(1),
        address_,
        connectable,
        &metrics_,
        dispatcher());
    peer_->AttachInspect(peer_inspector_.GetRoot());
    // Reset metrics as they should only apply to the new peer under test.
    metrics_.AttachInspect(metrics_inspector_.GetRoot());
  }
  Peer& peer() { return *peer_; }

#ifndef NINSPECT
  inspect::Hierarchy ReadPeerInspect() { return ReadInspect(peer_inspector_); }

  std::string InspectLowEnergyConnectionState() {
    std::optional<std::string> val =
        GetInspectValue<inspect::StringPropertyValue>(
            peer_inspector_,
            {"peer",
             "le_data",
             Peer::LowEnergyData::kInspectConnectionStateName});
    PW_CHECK(val);
    return *val;
  }

  int64_t InspectAdvertisingDataParseFailureCount() {
    std::optional<int64_t> val = GetInspectValue<inspect::IntPropertyValue>(
        peer_inspector_,
        {"peer",
         "le_data",
         Peer::LowEnergyData::kInspectAdvertisingDataParseFailureCountName});
    PW_CHECK(val);
    return *val;
  }

  std::string InspectBrEdrServices() {
    std::optional<std::string> val =
        GetInspectValue<inspect::StringPropertyValue>(
            peer_inspector_,
            {"peer",
             Peer::BrEdrData::kInspectNodeName,
             Peer::BrEdrData::kInspectServicesName});
    PW_CHECK(val);
    return *val;
  }

  std::string InspectLastAdvertisingDataParseFailure() {
    std::optional<std::string> val =
        GetInspectValue<inspect::StringPropertyValue>(
            peer_inspector_,
            {"peer",
             "le_data",
             Peer::LowEnergyData::kInspectLastAdvertisingDataParseFailureName});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsLowEnergyConnections() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "le", "connection_events"});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsLowEnergyDisconnections() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "le", "disconnection_events"});
    PW_CHECK(val);
    return *val;
  }

  std::string InspectBrEdrConnectionState() {
    std::optional<std::string> val =
        GetInspectValue<inspect::StringPropertyValue>(
            peer_inspector_,
            {"peer",
             "bredr_data",
             Peer::BrEdrData::kInspectConnectionStateName});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsBrEdrConnections() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "bredr", "connection_events"});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsBrEdrDisconnections() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "bredr", "disconnection_events"});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsBrEdrBondSuccessEvents() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "bredr", "bond_success_events"});
    PW_CHECK(val);
    return *val;
  }

  uint64_t MetricsBrEdrBondFailureEvents() {
    std::optional<uint64_t> val = GetInspectValue<inspect::UintPropertyValue>(
        metrics_inspector_, {"metrics", "bredr", "bond_failure_events"});
    PW_CHECK(val);
    return *val;
  }
#endif  // NINSPECT

  void set_notify_listeners_cb(Peer::NotifyListenersCallback cb) {
    notify_listeners_cb_ = std::move(cb);
  }
  void set_update_expiry_cb(Peer::PeerCallback cb) {
    update_expiry_cb_ = std::move(cb);
  }
  void set_dual_mode_cb(Peer::PeerCallback cb) {
    dual_mode_cb_ = std::move(cb);
  }
  void set_store_le_bond_cb(Peer::StoreLowEnergyBondCallback cb) {
    store_le_bond_cb_ = std::move(cb);
  }

  // Sends an HCI Extended Inquiry Result event for the peer.
  void SendExtendedInquiryResult(
      const ByteBuffer& eir,
      std::optional<DeviceClass> device_class = std::nullopt,
      std::optional<uint16_t> clock_offset = std::nullopt,
      std::optional<pw::bluetooth::emboss::PageScanRepetitionMode>
          page_scan_rep_mode = std::nullopt,
      std::optional<int8_t> rssi = std::nullopt) {
    StaticPacket<pw::bluetooth::emboss::ExtendedInquiryResultEventWriter> eirep;
    eirep.view().num_responses().Write(1);
    eirep.view().bd_addr().CopyFrom(peer().address().value().view());
    if (device_class) {
      eirep.view().class_of_device().BackingStorage().WriteUInt(
          device_class->to_int());
    }
    if (clock_offset) {
      eirep.view().clock_offset().valid().Write(true);
      eirep.view().clock_offset().clock_offset().Write(*clock_offset);
    }
    if (page_scan_rep_mode) {
      eirep.view().page_scan_repetition_mode().Write(*page_scan_rep_mode);
    }
    if (rssi) {
      // Unchecked so tests can supply out-of-range values.
      eirep.view().rssi().UncheckedWrite(*rssi);
    }
    eirep.view().extended_inquiry_response().BackingStorage().CopyFrom(
        ::emboss::support::ReadOnlyContiguousBuffer(&eir), eir.size());

    peer().MutBrEdr().SetInquiryData(eirep.view());
  }

 private:
  void NotifyListenersCallback(const Peer& peer,
                               Peer::NotifyListenersChange change) {
    if (notify_listeners_cb_) {
      notify_listeners_cb_(peer, change);
    }
  }

  void UpdateExpiryCallback(const Peer& peer) {
    if (update_expiry_cb_) {
      update_expiry_cb_(peer);
    }
  }

  void DualModeCallback(const Peer& peer) {
    if (dual_mode_cb_) {
      dual_mode_cb_(peer);
    }
  }

  bool StoreLowEnergyBondCallback(const sm::PairingData& data) {
    if (store_le_bond_cb_) {
      return store_le_bond_cb_(data);
    }
    return false;
  }

  std::unique_ptr<Peer> peer_;
  DeviceAddress address_;
  Peer::NotifyListenersCallback notify_listeners_cb_;
  Peer::PeerCallback update_expiry_cb_;
  Peer::PeerCallback dual_mode_cb_;
  Peer::StoreLowEnergyBondCallback store_le_bond_cb_;
  inspect::Inspector metrics_inspector_;
  PeerMetrics metrics_;
  inspect::Inspector peer_inspector_;
};

class PeerDeathTest : public PeerTest {};

#ifndef NINSPECT
TEST_F(PeerTest, InspectHierarchy) {
  peer().set_version(pw::bluetooth::emboss::CoreSpecificationVersion::V5_0,
                     kManufacturer,
                     kSubversion);

  peer().RegisterName("Sapphire💖", Peer::NameSource::kGenericAccessService);

  peer().MutLe();
  ASSERT_TRUE(peer().le().has_value());

  peer().MutLe().SetFeatures(hci_spec::LESupportedFeatures{0x0000000000000001});

  peer().MutBrEdr().AddService(UUID(uint16_t{0x110b}));

  auto bredr_data_matcher = AllOf(NodeMatches(
      AllOf(NameMatches(Peer::BrEdrData::kInspectNodeName),
            PropertyList(UnorderedElementsAre(
                StringIs(Peer::BrEdrData::kInspectConnectionStateName,
                         Peer::ConnectionStateToString(
                             peer().bredr()->connection_state())),
                StringIs(Peer::BrEdrData::kInspectServicesName,
                         "{ 0000110b-0000-1000-8000-00805f9b34fb }"))))));

  auto le_data_matcher = AllOf(NodeMatches(AllOf(
      NameMatches(Peer::LowEnergyData::kInspectNodeName),
      PropertyList(UnorderedElementsAre(
          StringIs(
              Peer::LowEnergyData::kInspectConnectionStateName,
              Peer::ConnectionStateToString(peer().le()->connection_state())),
          IntIs(
              Peer::LowEnergyData::kInspectAdvertisingDataParseFailureCountName,
              0),
          StringIs(
              Peer::LowEnergyData::kInspectLastAdvertisingDataParseFailureName,
              ""),
          BoolIs(Peer::LowEnergyData::kInspectBondDataName,
                 peer().le()->bonded()),
          StringIs(Peer::LowEnergyData::kInspectFeaturesName,
                   "0x0000000000000001"))))));

  auto peer_matcher = AllOf(
      NodeMatches(PropertyList(UnorderedElementsAre(
          StringIs(Peer::kInspectPeerIdName, peer().identifier().ToString()),
          StringIs(Peer::kInspectPeerNameName,
                   peer().name().value() + " [source: " +
                       Peer::NameSourceToString(
                           Peer::NameSource::kGenericAccessService) +
                       "]"),
          StringIs(Peer::kInspectTechnologyName,
                   TechnologyTypeToString(peer().technology())),
          StringIs(Peer::kInspectAddressName, peer().address().ToString()),
          BoolIs(Peer::kInspectConnectableName, peer().connectable()),
          BoolIs(Peer::kInspectTemporaryName, peer().temporary()),
          StringIs(Peer::kInspectFeaturesName, peer().features().ToString()),
          StringIs(Peer::kInspectVersionName,
                   hci_spec::HCIVersionToString(peer().version().value())),
          StringIs(Peer::kInspectManufacturerName,
                   GetManufacturerName(kManufacturer))))),
      ChildrenMatch(UnorderedElementsAre(bredr_data_matcher, le_data_matcher)));
  // clang-format on
  inspect::Hierarchy hierarchy = ReadPeerInspect();
  EXPECT_THAT(hierarchy,
              AllOf(ChildrenMatch(UnorderedElementsAre(peer_matcher))));
}
#endif  // NINSPECT

#ifndef NINSPECT
TEST_F(PeerTest, SetBrEdrBondDataUpdatesInspectProperties) {
  const char* const kInspectLevelPropertyName = "level";
  const char* const kInspectEncryptedPropertyName = "encrypted";
  const char* const kInspectSecureConnectionsPropertyName =
      "secure_connections";
  const char* const kInspectAuthenticatedPropertyName = "authenticated";
  const char* const kInspectKeyTypePropertyName = "key_type";

  peer().set_version(pw::bluetooth::emboss::CoreSpecificationVersion::V5_0,
                     kManufacturer,
                     kSubversion);

  peer().RegisterName("Sapphire💖", Peer::NameSource::kGenericAccessService);

  peer().MutLe();
  ASSERT_TRUE(peer().le().has_value());

  peer().MutLe().SetFeatures(hci_spec::LESupportedFeatures{0x0000000000000001});

  peer().MutBrEdr().AddService(UUID(uint16_t{0x110b}));
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kLTK));

  // clang-format off
  auto bredr_data_matcher = AllOf(
    NodeMatches(AllOf(
      NameMatches(Peer::BrEdrData::kInspectNodeName),
      PropertyList(UnorderedElementsAre(
        StringIs(Peer::BrEdrData::kInspectConnectionStateName,
                 Peer::ConnectionStateToString(peer().bredr()->connection_state())),
        StringIs(Peer::BrEdrData::kInspectServicesName, "{ 0000110b-0000-1000-8000-00805f9b34fb }")
        )))));

  auto le_data_matcher = AllOf(
    NodeMatches(AllOf(
      NameMatches(Peer::LowEnergyData::kInspectNodeName),
      PropertyList(UnorderedElementsAre(
        StringIs(Peer::LowEnergyData::kInspectConnectionStateName,
                 Peer::ConnectionStateToString(peer().le()->connection_state())),
        IntIs(Peer::LowEnergyData::kInspectAdvertisingDataParseFailureCountName, 0),
        StringIs(Peer::LowEnergyData::kInspectLastAdvertisingDataParseFailureName, ""),
        BoolIs(Peer::LowEnergyData::kInspectBondDataName, peer().le()->bonded()),
        StringIs(Peer::LowEnergyData::kInspectFeaturesName, "0x0000000000000001")
        )))));

  auto peer_matcher = AllOf(
    NodeMatches(
      PropertyList(UnorderedElementsAre(
        StringIs(Peer::kInspectPeerIdName, peer().identifier().ToString()),
        StringIs(Peer::kInspectPeerNameName, peer().name().value() + " [source: " + Peer::NameSourceToString(Peer::NameSource::kGenericAccessService) + "]"),
        StringIs(Peer::kInspectTechnologyName, TechnologyTypeToString(peer().technology())),
        StringIs(Peer::kInspectAddressName, peer().address().ToString()),
        BoolIs(Peer::kInspectConnectableName, peer().connectable()),
        BoolIs(Peer::kInspectTemporaryName, peer().temporary()),
        StringIs(Peer::kInspectFeaturesName, peer().features().ToString()),
        StringIs(Peer::kInspectVersionName, hci_spec::HCIVersionToString(peer().version().value())),
        StringIs(Peer::kInspectManufacturerName, GetManufacturerName(kManufacturer))
        ))),
    ChildrenMatch(UnorderedElementsAre(bredr_data_matcher, le_data_matcher)));
  // clang-format on
  inspect::Hierarchy hierarchy = ReadPeerInspect();
  EXPECT_THAT(hierarchy,
              AllOf(ChildrenMatch(UnorderedElementsAre(peer_matcher))));

  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));

  const sm::SecurityProperties security_properties =
      peer().bredr()->link_key().value().security();
  auto link_key_matcher = AllOf(NodeMatches(
      AllOf(NameMatches("link_key"),
            PropertyList(UnorderedElementsAre(
                StringIs(kInspectLevelPropertyName,
                         LevelToString(security_properties.level())),
                BoolIs(kInspectEncryptedPropertyName,
                       security_properties.encrypted()),
                BoolIs(kInspectSecureConnectionsPropertyName,
                       security_properties.secure_connections()),
                BoolIs(kInspectAuthenticatedPropertyName,
                       security_properties.authenticated()),
                StringIs(kInspectKeyTypePropertyName,
                         hci_spec::LinkKeyTypeToString(
                             security_properties.GetLinkKeyType())))))));

  auto bredr_data_matcher2 =
      AllOf(NodeMatches(AllOf(
                NameMatches(Peer::BrEdrData::kInspectNodeName),
                PropertyList(UnorderedElementsAre(
                    StringIs(Peer::BrEdrData::kInspectConnectionStateName,
                             Peer::ConnectionStateToString(
                                 peer().bredr()->connection_state())),
                    StringIs(Peer::BrEdrData::kInspectServicesName,
                             "{ 0000110b-0000-1000-8000-00805f9b34fb }"))))),
            ChildrenMatch(UnorderedElementsAre(link_key_matcher)));

  auto le_data_matcher2 = AllOf(NodeMatches(AllOf(
      NameMatches(Peer::LowEnergyData::kInspectNodeName),
      PropertyList(UnorderedElementsAre(
          StringIs(
              Peer::LowEnergyData::kInspectConnectionStateName,
              Peer::ConnectionStateToString(peer().le()->connection_state())),
          IntIs(
              Peer::LowEnergyData::kInspectAdvertisingDataParseFailureCountName,
              0),
          StringIs(
              Peer::LowEnergyData::kInspectLastAdvertisingDataParseFailureName,
              ""),
          BoolIs(Peer::LowEnergyData::kInspectBondDataName,
                 peer().le()->bonded()),
          StringIs(Peer::LowEnergyData::kInspectFeaturesName,
                   "0x0000000000000001"))))));

  auto peer_matcher2 = AllOf(
      NodeMatches(PropertyList(UnorderedElementsAre(
          StringIs(Peer::kInspectPeerIdName, peer().identifier().ToString()),
          StringIs(Peer::kInspectPeerNameName,
                   peer().name().value() + " [source: " +
                       Peer::NameSourceToString(
                           Peer::NameSource::kGenericAccessService) +
                       "]"),
          StringIs(Peer::kInspectTechnologyName,
                   TechnologyTypeToString(peer().technology())),
          StringIs(Peer::kInspectAddressName, peer().address().ToString()),
          BoolIs(Peer::kInspectConnectableName, peer().connectable()),
          BoolIs(Peer::kInspectTemporaryName, peer().temporary()),
          StringIs(Peer::kInspectFeaturesName, peer().features().ToString()),
          StringIs(Peer::kInspectVersionName,
                   hci_spec::HCIVersionToString(peer().version().value())),
          StringIs(Peer::kInspectManufacturerName,
                   GetManufacturerName(kManufacturer))))),
      ChildrenMatch(
          UnorderedElementsAre(bredr_data_matcher2, le_data_matcher2)));
  // clang-format on
  hierarchy = ReadPeerInspect();
  EXPECT_THAT(hierarchy,
              AllOf(ChildrenMatch(UnorderedElementsAre(peer_matcher2))));
}
#endif  // NINSPECT

TEST_F(PeerTest, BrEdrDataAddServiceNotifiesListeners) {
  // Initialize BrEdrData.
  peer().MutBrEdr();
  ASSERT_TRUE(peer().bredr()->services().empty());

  bool listener_notified = false;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    listener_notified = true;
    // Non-bonded peer should not update bond
    EXPECT_EQ(Peer::NotifyListenersChange::kBondNotUpdated, change);
  });

  constexpr UUID kServiceUuid;
  peer().MutBrEdr().AddService(kServiceUuid);
  EXPECT_TRUE(listener_notified);
  EXPECT_EQ(1u, peer().bredr()->services().count(kServiceUuid));

  // De-duplicate subsequent additions of the same service.
  listener_notified = false;
  peer().MutBrEdr().AddService(kServiceUuid);
  EXPECT_FALSE(listener_notified);
}

TEST_F(PeerTest, BrEdrDataAddServiceOnBondedPeerNotifiesListenersToUpdateBond) {
  // Initialize BrEdrData.
  EXPECT_TRUE(peer().MutBrEdr().SetBondData({}));
  ASSERT_TRUE(peer().bredr()->services().empty());

  bool listener_notified = false;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    listener_notified = true;
    // Bonded peer should update bond
    EXPECT_EQ(Peer::NotifyListenersChange::kBondUpdated, change);
  });

  peer().MutBrEdr().AddService(UUID());
  EXPECT_TRUE(listener_notified);
}

TEST_F(PeerTest,
       LowEnergyDataSetAdvDataWithInvalidUtf8NameDoesNotUpdatePeerName) {
  peer().MutLe();  // Initialize LowEnergyData.
  ASSERT_FALSE(peer().name().has_value());

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  const StaticByteBuffer kBadAdvData(
      0x05,  // Length
      0x09,  // AD type: Complete Local Name
      'T',
      'e',
      's',
      0xFF  // 0xFF should not appear in a valid UTF-8 string
  );

  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0, kBadAdvData, pw::chrono::SystemClock::time_point());
  EXPECT_TRUE(listener_notified);  // Fresh AD still results in an update
  EXPECT_FALSE(peer().name().has_value());
}

TEST_F(PeerTest, BrEdrDataSetEirDataWithInvalidUtf8NameDoesNotUpdatePeerName) {
  peer().MutBrEdr();  // Initialize BrEdrData.
  ASSERT_FALSE(peer().name().has_value());

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  const StaticByteBuffer kEirData(
      0x05,  // Length
      0x09,  // AD type: Complete Local Name
      'T',
      'e',
      's',
      0xFF  // 0xFF should not appear in a valid UTF-8 string
  );

  SendExtendedInquiryResult(kEirData);
  EXPECT_TRUE(listener_notified);  // Fresh EIR data still results in an update
  EXPECT_FALSE(peer().name().has_value());
}

TEST_F(PeerTest, RegisterNameWithInvalidUtf8NameDoesNotUpdatePeerName) {
  ASSERT_FALSE(peer().name().has_value());

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  const std::string kName =
      "Tes\xFF\x01";  // 0xFF should not appear in a valid UTF-8 string
  peer().RegisterName(kName);
  EXPECT_FALSE(listener_notified);
  EXPECT_FALSE(peer().name().has_value());
}

TEST_F(PeerTest, LowEnergyAdvertisingDataTimestamp) {
  EXPECT_FALSE(peer().MutLe().parsed_advertising_data_timestamp());
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0,
      kAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(1)));
  ASSERT_TRUE(peer().MutLe().parsed_advertising_data_timestamp());
  EXPECT_EQ(peer().MutLe().parsed_advertising_data_timestamp().value(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(1)));

  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0,
      kAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  ASSERT_TRUE(peer().MutLe().parsed_advertising_data_timestamp());
  EXPECT_EQ(peer().MutLe().parsed_advertising_data_timestamp().value(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));

  // SetAdvertisingData with data that fails to parse should not update the
  // advertising data timestamp.
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0,
      kInvalidAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(3)));
  ASSERT_TRUE(peer().MutLe().parsed_advertising_data_timestamp());
  EXPECT_EQ(peer().MutLe().parsed_advertising_data_timestamp().value(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
}

TEST_F(PeerTest, SettingLowEnergyAdvertisingDataUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0,
      kAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(1)));
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, RegisteringLowEnergyInitializingConnectionUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  Peer::InitializingConnectionToken token =
      peer().MutLe().RegisterInitializingConnection();
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, SettingLowEnergyBondDataUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  EXPECT_TRUE(peer().MutLe().SetBondData(data));
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, RegisteringBrEdrInitializingConnectionUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  Peer::InitializingConnectionToken token =
      peer().MutBrEdr().RegisterInitializingConnection();
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, SettingInquiryDataUpdatesLastUpdated) {
  SetUpPeer(/*address=*/kAddrLeAlias, /*connectable=*/true);
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  StaticPacket<pw::bluetooth::emboss::InquiryResultWriter> ir;
  ir.view().bd_addr().CopyFrom(kAddrLeAlias.value().view());
  peer().MutBrEdr().SetInquiryData(ir.view());
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, SettingBrEdrBondDataUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, BrEdrDataSetDeviceClassNotifiesListeners) {
  // Initialize BrEdrData.
  peer().MutBrEdr();
  ASSERT_FALSE(peer().bredr()->device_class().has_value());
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  bool listener_notified = false;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    listener_notified = true;
    EXPECT_EQ(Peer::NotifyListenersChange::kBondNotUpdated, change);
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  DeviceClass kDeviceClass(0x123456);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);
  EXPECT_TRUE(listener_notified);
  ASSERT_TRUE(peer().bredr()->device_class().has_value());
  EXPECT_EQ(kDeviceClass, *peer().bredr()->device_class());

  // Subsequent setting of the same device class should not notify.
  listener_notified = false;
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);
  EXPECT_FALSE(listener_notified);

  // Changing device class should notify.
  listener_notified = false;
  DeviceClass kNewDeviceClass(0x654321);
  peer().MutBrEdr().SetDeviceClass(kNewDeviceClass);
  EXPECT_TRUE(listener_notified);
  EXPECT_EQ(kNewDeviceClass, *peer().bredr()->device_class());
}

TEST_F(PeerTest, SettingAddingBrEdrServiceUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  peer().MutBrEdr().AddService(UUID(uint16_t{0x110b}));
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, RegisteringNameUpdatesLastUpdated) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    EXPECT_EQ(peer().last_updated(),
              pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
    notify_count++;
  });

  RunFor(pw::chrono::SystemClock::duration(2));
  peer().RegisterName("name");
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_GE(notify_count, 1);
}

TEST_F(PeerTest, RegisterAndUnregisterTwoLowEnergyConnections) {
  SetUpPeer(/*address=*/kAddrLeRandom, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::ConnectionToken> token_0 =
      peer().MutLe().RegisterConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
  EXPECT_EQ(MetricsLowEnergyConnections(), 1u);
#endif  // NINSPECT

  std::optional<Peer::ConnectionToken> token_1 =
      peer().MutLe().RegisterConnection();
  // The second connection should not update expiry or notify.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
  // Although the second connection does not change the high-level connection
  // state, we track it in metrics to support multiple connections to the same
  // peer.
  EXPECT_EQ(MetricsLowEnergyConnections(), 2u);
  EXPECT_EQ(MetricsLowEnergyDisconnections(), 0u);
#endif  // NINSPECT

  token_0.reset();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
  EXPECT_EQ(MetricsLowEnergyDisconnections(), 1u);
#endif  // NINSPECT

  token_1.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 3);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
  EXPECT_EQ(MetricsLowEnergyDisconnections(), 2u);
#endif  // NINSPECT
}

TEST_F(PeerTest, RegisterAndUnregisterLowEnergyConnectionsWhenBonded) {
  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(data));
  ASSERT_TRUE(peer().bonded());
  std::optional<Peer::ConnectionToken> token =
      peer().MutLe().RegisterConnection();
  EXPECT_FALSE(peer().temporary());
  token.reset();
  // The peer is bonded, so it should stay non-temporary upon disconnection.
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest,
       RegisterAndUnregisterInitializingLowEnergyConnectionsWhenBonded) {
  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(data));
  ASSERT_TRUE(peer().bonded());
  std::optional<Peer::InitializingConnectionToken> token =
      peer().MutLe().RegisterInitializingConnection();
  EXPECT_FALSE(peer().temporary());
  token.reset();
  // The peer is bonded, so it should stay non-temporary upon disconnection.
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest,
       RegisterAndUnregisterLowEnergyConnectionDuringInitializingConnection) {
  SetUpPeer(/*address=*/kAddrLeRandom, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::InitializingConnectionToken> init_token =
      peer().MutLe().RegisterInitializingConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutLe().RegisterConnection();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 3);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 4);
  EXPECT_EQ(notify_count, 4);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  init_token.reset();
  EXPECT_EQ(update_expiry_count, 5);
  EXPECT_EQ(notify_count, 5);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest,
       RegisterAndUnregisterInitializingLowEnergyConnectionDuringConnection) {
  SetUpPeer(/*address=*/kAddrLeRandom, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutLe().RegisterConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  std::optional<Peer::InitializingConnectionToken> init_token =
      peer().MutLe().RegisterInitializingConnection();
  // Initializing connections should not affect the expiry or notify listeners
  // for peers that are already connected.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  init_token.reset();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectLowEnergyConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 3);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest, RegisterAndUnregisterTwoLowEnergyInitializingConnections) {
  SetUpPeer(/*address=*/kAddrLeRandom, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::InitializingConnectionToken> token_0 =
      peer().MutLe().RegisterInitializingConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  std::optional<Peer::InitializingConnectionToken> token_1 =
      peer().MutLe().RegisterInitializingConnection();
  // The second initializing connection should not update expiry or notify.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  token_0.reset();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT
  token_1.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 3);
  // The peer's identity is not known, so it should become temporary upon
  // disconnection.
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectLowEnergyConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest, MovingLowEnergyConnectionTokenWorksAsExpected) {
  std::optional<Peer::ConnectionToken> token_0 =
      peer().MutLe().RegisterConnection();
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);

  std::optional<Peer::ConnectionToken> token_1 = std::move(token_0);
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);

  token_0.reset();
  EXPECT_EQ(peer().le()->connection_state(), Peer::ConnectionState::kConnected);

  token_1.reset();
  EXPECT_EQ(peer().le()->connection_state(),
            Peer::ConnectionState::kNotConnected);
}

TEST_F(PeerTest, RegisterNamesWithVariousSources) {
  ASSERT_FALSE(peer().name().has_value());
  ASSERT_TRUE(
      peer().RegisterName("test", Peer::NameSource::kAdvertisingDataComplete));

  // Test that name with lower source priority does not replace stored name with
  // higher priority.
  ASSERT_FALSE(peer().RegisterName("test", Peer::NameSource::kUnknown));

  // Test that name with higher source priority replaces stored name with lower
  // priority.
  ASSERT_TRUE(
      peer().RegisterName("test", Peer::NameSource::kGenericAccessService));

  // Test that stored name is not replaced with an identical name from an
  // identical source.
  ASSERT_FALSE(
      peer().RegisterName("test", Peer::NameSource::kGenericAccessService));

  // Test that stored name is replaced by a different name from the same source.
  ASSERT_TRUE(peer().RegisterName("different_name",
                                  Peer::NameSource::kGenericAccessService));
}

TEST_F(PeerTest, RegisterNameOnNonBondedPeerNotifiesBondNotUpdated) {
  std::vector<Peer::NotifyListenersChange> changes;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    changes.push_back(change);
  });

  ASSERT_TRUE(
      peer().RegisterName("Name1", Peer::NameSource::kAdvertisingDataComplete));
  ASSERT_TRUE(
      peer().RegisterName("Name2", Peer::NameSource::kGenericAccessService));

  EXPECT_THAT(
      changes,
      ::testing::ElementsAre(Peer::NotifyListenersChange::kBondNotUpdated,
                             Peer::NotifyListenersChange::kBondNotUpdated));
}

TEST_F(PeerTest,
       RegisterNameOnBondedPeerFromGenericAccessServiceNotifiesBondUpdated) {
  sm::PairingData bond_data;
  bond_data.peer_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(bond_data));

  std::vector<Peer::NotifyListenersChange> changes;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    changes.push_back(change);
  });

  ASSERT_TRUE(
      peer().RegisterName("Name1", Peer::NameSource::kGenericAccessService));
  EXPECT_EQ(peer().name(), "Name1");
  ASSERT_TRUE(
      peer().RegisterName("Name2", Peer::NameSource::kGenericAccessService));
  EXPECT_EQ(peer().name(), "Name2");

  EXPECT_THAT(
      changes,
      ::testing::ElementsAre(Peer::NotifyListenersChange::kBondUpdated,
                             Peer::NotifyListenersChange::kBondUpdated));
}

TEST_F(
    PeerTest,
    RegisterNameOnLeBondedPeerFromUnauthenticatedSourcesNotifiesBondNotUpdated) {
  sm::PairingData bond_data;
  bond_data.peer_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(bond_data));

  std::vector<Peer::NotifyListenersChange> changes;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    changes.push_back(change);
  });

  ASSERT_TRUE(peer().RegisterName("Name1", Peer::NameSource::kUnknown));
  EXPECT_EQ(peer().name(), "Name1");
  ASSERT_TRUE(
      peer().RegisterName("Name2", Peer::NameSource::kAdvertisingDataComplete));
  EXPECT_EQ(peer().name(), "Name2");
  ASSERT_TRUE(
      peer().RegisterName("Name3", Peer::NameSource::kInquiryResultComplete));
  EXPECT_EQ(peer().name(), "Name3");
  ASSERT_TRUE(
      peer().RegisterName("Name4", Peer::NameSource::kNameDiscoveryProcedure));
  EXPECT_EQ(peer().name(), "Name4");

  EXPECT_THAT(
      changes,
      ::testing::ElementsAre(Peer::NotifyListenersChange::kBondNotUpdated,
                             Peer::NotifyListenersChange::kBondNotUpdated,
                             Peer::NotifyListenersChange::kBondNotUpdated,
                             Peer::NotifyListenersChange::kBondNotUpdated));
}

TEST_F(
    PeerTest,
    RegisterNameOnBrEdrBondedPeerFromUnauthenticatedSourcesNotifiesBondNotUpdated) {
  ASSERT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));

  std::vector<Peer::NotifyListenersChange> changes;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    changes.push_back(change);
  });

  ASSERT_TRUE(peer().RegisterName("BrEdrName1", Peer::NameSource::kUnknown));
  EXPECT_EQ(peer().name(), "BrEdrName1");
  ASSERT_TRUE(peer().RegisterName("BrEdrName2",
                                  Peer::NameSource::kNameDiscoveryProcedure));
  EXPECT_EQ(peer().name(), "BrEdrName2");

  EXPECT_THAT(
      changes,
      ::testing::ElementsAre(Peer::NotifyListenersChange::kBondNotUpdated,
                             Peer::NotifyListenersChange::kBondNotUpdated));
}

TEST_F(PeerTest,
       RegisterNameOnBondedPeerWithSameNameUpgradesSourceWithoutBondUpdate) {
  ASSERT_TRUE(peer().RegisterName("SameName", Peer::NameSource::kUnknown));
  sm::PairingData bond_data;
  bond_data.peer_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(bond_data));

  std::vector<Peer::NotifyListenersChange> changes;
  set_notify_listeners_cb([&](auto&, Peer::NotifyListenersChange change) {
    changes.push_back(change);
  });

  ASSERT_TRUE(
      peer().RegisterName("SameName", Peer::NameSource::kGenericAccessService));
  EXPECT_EQ(peer().name(), "SameName");
  EXPECT_EQ(peer().name_source(), Peer::NameSource::kGenericAccessService);
  EXPECT_THAT(
      changes,
      ::testing::ElementsAre(Peer::NotifyListenersChange::kBondNotUpdated));
}

TEST_F(PeerTest, RegisterNameOnBondedPeerNoOpCasesDoNotNotify) {
  sm::PairingData bond_data;
  bond_data.peer_ltk = kLTK;
  ASSERT_TRUE(peer().MutLe().SetBondData(bond_data));
  ASSERT_TRUE(peer().RegisterName("TestName",
                                  Peer::NameSource::kNameDiscoveryProcedure));

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // Lower-priority source.
  EXPECT_FALSE(peer().RegisterName("LowerName",
                                   Peer::NameSource::kAdvertisingDataComplete));
  // Identical name and source.
  EXPECT_FALSE(peer().RegisterName("TestName",
                                   Peer::NameSource::kNameDiscoveryProcedure));
  // Invalid UTF-8 even from a higher-priority source.
  EXPECT_FALSE(peer().RegisterName("Bad\xFFName",
                                   Peer::NameSource::kGenericAccessService));

  EXPECT_EQ(notify_count, 0);
  EXPECT_EQ(peer().name(), "TestName");
  EXPECT_EQ(peer().name_source(), Peer::NameSource::kNameDiscoveryProcedure);
}

TEST_F(PeerTest, SetValidAdvertisingData) {
  constexpr const char* kLocalName = "Test";
  StaticByteBuffer raw_data{
      // Length - Type - Value formatted Local name
      0x05,
      static_cast<uint8_t>(DataType::kCompleteLocalName),
      kLocalName[0],
      kLocalName[1],
      kLocalName[2],
      kLocalName[3],
  };
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/32, raw_data, pw::chrono::SystemClock::time_point());
  // Setting an AdvertisingData with a local name field should update the peer's
  // local name.
  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ(kLocalName, peer().name().value());
  EXPECT_EQ(Peer::NameSource::kAdvertisingDataComplete, peer().name_source());
#ifndef NINSPECT
  EXPECT_EQ(0, InspectAdvertisingDataParseFailureCount());
  EXPECT_EQ("", InspectLastAdvertisingDataParseFailure());
#endif  // NINSPECT
}

TEST_F(PeerTest, SetShortenedLocalName) {
  constexpr const char* kLocalName = "Test";
  StaticByteBuffer raw_data{
      // Length - Type - Value formatted Local name
      0x05,
      static_cast<uint8_t>(DataType::kShortenedLocalName),
      kLocalName[0],
      kLocalName[1],
      kLocalName[2],
      kLocalName[3],
  };
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/32, raw_data, pw::chrono::SystemClock::time_point());
  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ(kLocalName, peer().name().value());
  EXPECT_EQ(Peer::NameSource::kAdvertisingDataShortened, peer().name_source());
  EXPECT_EQ(peer().MutLe().advertising_data().size(), raw_data.size());
}

TEST_F(PeerTest, SetInvalidAdvertisingData) {
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/32, kInvalidAdvData, pw::chrono::SystemClock::time_point());

#ifndef NINSPECT
  EXPECT_EQ(1, InspectAdvertisingDataParseFailureCount());
  EXPECT_EQ(AdvertisingData::ParseErrorToString(
                AdvertisingData::ParseError::kUuidsMalformed),
            InspectLastAdvertisingDataParseFailure());
#endif  // NINSPECT

  EXPECT_EQ(peer().MutLe().advertising_data().size(), 0u);
}

TEST_F(PeerTest, SetExtendedAdvertisingCheckDefaultValues) {
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/32, kInvalidAdvData, pw::chrono::SystemClock::time_point());
  ASSERT_TRUE(peer().le().has_value());
  EXPECT_EQ(peer().le()->advertising_sid(), hci_spec::kAdvertisingSidInvalid);
  EXPECT_EQ(peer().le()->periodic_advertising_interval(),
            hci_spec::kPeriodicAdvertisingIntervalInvalid);
}

TEST_F(PeerTest, SetExtendedAdvertisingData) {
  const uint8_t kAdvertisingSid = 0x0c;
  const uint16_t kPeriodicAdvertisingInterval = 0x1234;
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/32,
      kInvalidAdvData,
      pw::chrono::SystemClock::time_point(),
      kAdvertisingSid,
      kPeriodicAdvertisingInterval);
  ASSERT_TRUE(peer().le().has_value());
  EXPECT_EQ(peer().le()->advertising_sid(), kAdvertisingSid);
  EXPECT_EQ(peer().le()->periodic_advertising_interval(),
            kPeriodicAdvertisingInterval);
}

TEST_F(PeerDeathTest, RegisterTwoBrEdrConnectionsAsserts) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);
  std::optional<Peer::ConnectionToken> token_0 =
      peer().MutBrEdr().RegisterConnection();
  ASSERT_DEATH_IF_SUPPORTED(
      {
        std::optional<Peer::ConnectionToken> token_1 =
            peer().MutBrEdr().RegisterConnection();
      },
      ".*already registered.*");
}

TEST_F(PeerTest,
       RegisterAndUnregisterInitializingBrEdrConnectionLeavesPeerTemporary) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);
  EXPECT_TRUE(peer().identity_known());
  std::optional<Peer::InitializingConnectionToken> token =
      peer().MutBrEdr().RegisterInitializingConnection();
  EXPECT_FALSE(peer().temporary());
  token.reset();
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest, RegisterAndUnregisterBrEdrConnectionWithoutBonding) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutBrEdr().RegisterConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectBrEdrConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 3);
  // BR/EDR peers should become non-temporary after disconnecting if not bonded.
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest, RegisterAndUnregisterBrEdrConnectionWithBonding) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutBrEdr().RegisterConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectBrEdrConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 3);

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 4);
  // Bonded BR/EDR peers should remain non-temporary after disconnecting.
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest,
       RegisterAndUnregisterBrEdrConnectionDuringInitializingConnection) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::InitializingConnectionToken> init_token =
      peer().MutBrEdr().RegisterInitializingConnection();
  // Expiry is updated for state change + becoming non-temporary.
  EXPECT_EQ(update_expiry_count, 2);
  // 1 notification for becoming non-temporary.
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  // The connection state should not change when registering a connection
  // because the peer is still initializing.
  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutBrEdr().RegisterConnection();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  init_token.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 1);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(
    PeerTest,
    RegisterBrEdrConnectionDuringInitializingConnectionAndThenCompleteInitialization) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::InitializingConnectionToken> init_token =
      peer().MutBrEdr().RegisterInitializingConnection();
  // Expiry is updated for state change + becoming non-temporary.
  EXPECT_EQ(update_expiry_count, 2);
  // 1 notification for becoming non-temporary.
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  // The connection state should not change when registering a connection
  // because the peer is still initializing.
  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutBrEdr().RegisterConnection();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  // When initialization completes, the connection state should become
  // kConnected.
  init_token.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectBrEdrConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  conn_token.reset();
  EXPECT_EQ(update_expiry_count, 4);
  EXPECT_EQ(notify_count, 3);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  EXPECT_EQ(
      InspectBrEdrConnectionState(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerDeathTest,
       RegisterInitializingBrEdrConnectionDuringConnectionAsserts) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::ConnectionToken> conn_token =
      peer().MutBrEdr().RegisterConnection();
  // A notification and expiry update are sent when the peer becomes
  // non-temporary, and a second notification and update expiry are sent because
  // the initializing connection is registered.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 2);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kConnected);
#ifndef NINSPECT
  EXPECT_EQ(InspectBrEdrConnectionState(),
            Peer::ConnectionStateToString(Peer::ConnectionState::kConnected));
#endif  // NINSPECT

  // Registering an initializing connection when the peer is already connected
  // should assert.
  ASSERT_DEATH_IF_SUPPORTED(
      {
        Peer::InitializingConnectionToken init_token =
            peer().MutBrEdr().RegisterInitializingConnection();
      },
      ".*connected.*");
}

TEST_F(PeerTest, RegisterAndUnregisterTwoBrEdrInitializingConnections) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  int update_expiry_count = 0;
  set_update_expiry_cb([&](const Peer&) { update_expiry_count++; });
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](const Peer&, Peer::NotifyListenersChange) { notify_count++; });

  std::optional<Peer::InitializingConnectionToken> token_0 =
      peer().MutBrEdr().RegisterInitializingConnection();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  std::optional<std::string> inspect_conn_state = InspectBrEdrConnectionState();
  ASSERT_TRUE(inspect_conn_state);
  EXPECT_EQ(
      inspect_conn_state.value(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  std::optional<Peer::InitializingConnectionToken> token_1 =
      peer().MutBrEdr().RegisterInitializingConnection();
  // The second initializing connection should not update expiry or notify.
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  inspect_conn_state = InspectBrEdrConnectionState();
  ASSERT_TRUE(inspect_conn_state);
  EXPECT_EQ(
      inspect_conn_state.value(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  token_0.reset();
  EXPECT_EQ(update_expiry_count, 2);
  EXPECT_EQ(notify_count, 1);
  EXPECT_FALSE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kInitializing);
#ifndef NINSPECT
  inspect_conn_state = InspectBrEdrConnectionState();
  ASSERT_TRUE(inspect_conn_state);
  EXPECT_EQ(
      inspect_conn_state.value(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kInitializing));
#endif  // NINSPECT

  token_1.reset();
  EXPECT_EQ(update_expiry_count, 3);
  EXPECT_EQ(notify_count, 1);
  EXPECT_TRUE(peer().temporary());
  EXPECT_EQ(peer().bredr()->connection_state(),
            Peer::ConnectionState::kNotConnected);
#ifndef NINSPECT
  inspect_conn_state = InspectBrEdrConnectionState();
  ASSERT_TRUE(inspect_conn_state);
  EXPECT_EQ(
      inspect_conn_state.value(),
      Peer::ConnectionStateToString(Peer::ConnectionState::kNotConnected));
#endif  // NINSPECT
}

TEST_F(PeerTest, SettingLeAdvertisingDataOfBondedPeerDoesNotUpdateName) {
  peer().RegisterName("alice");
  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  EXPECT_TRUE(peer().MutLe().SetBondData(data));

  const StaticByteBuffer kBondedAdvData(0x08,  // Length
                                        0x09,  // AD type: Complete Local Name
                                        'M',
                                        'a',
                                        'l',
                                        'l',
                                        'o',
                                        'r',
                                        'y');
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/0,
      kBondedAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ(peer().name().value(), "alice");
}

TEST_F(PeerTest,
       SettingLeAdvertisingDataOfBondedPeerUpdatesScanDataWithoutNameChange) {
  sm::PairingData bond_data;
  bond_data.peer_ltk = kLTK;
  bond_data.local_ltk = kLTK;
  peer().RegisterName("alice");
  ASSERT_TRUE(peer().MutLe().SetBondData(bond_data));

  bool listener_notified = false;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange) {
    listener_notified = true;
  });

  constexpr uint8_t kSid = 0x09;
  constexpr uint16_t kPeriodicInterval = 0x0100;
  const StaticByteBuffer kSpoofedAdvData(
      // Tx Power: +20 dBm
      0x02,
      static_cast<uint8_t>(DataType::kTxPowerLevel),
      20,
      // Appearance: 0x03C1 (Keyboard)
      0x03,
      static_cast<uint8_t>(DataType::kAppearance),
      0xC1,
      0x03,
      // Spoofed Complete Local Name: "Mallory"
      0x08,
      static_cast<uint8_t>(DataType::kCompleteLocalName),
      'M',
      'a',
      'l',
      'l',
      'o',
      'r',
      'y');
  peer().MutLe().SetAdvertisingData(
      /*rssi=*/-20,
      kSpoofedAdvData,
      pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(5)),
      kSid,
      kPeriodicInterval);

  // Ephemeral LE scan fields update so reboot-restored bonded peers and
  // dual-mode peers remain discoverable via le.Central / Central::Scan, while
  // the bonded peer's identity name is preserved.
  EXPECT_EQ(-20, peer().rssi());
  ASSERT_TRUE(peer().le()->parsed_advertising_data().has_value());
  EXPECT_EQ(20, peer().le()->parsed_advertising_data()->get().tx_power());
  EXPECT_EQ(0x03C1u,
            peer().le()->parsed_advertising_data()->get().appearance());
  EXPECT_EQ(kSid, peer().le()->advertising_sid());
  EXPECT_EQ(kPeriodicInterval, peer().le()->periodic_advertising_interval());
  EXPECT_EQ(kSpoofedAdvData, peer().le()->advertising_data());
  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ("alice", *peer().name());
  EXPECT_TRUE(listener_notified);
}

TEST_F(PeerTest, SetAppearanceNotifiesListenersOnChange) {
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(0)));

  int notify_count = 0;
  int expiry_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange change) {
    EXPECT_EQ(Peer::NotifyListenersChange::kBondNotUpdated, change);
    EXPECT_EQ(peer().last_updated(), dispatcher().now());
    notify_count++;
  });
  set_update_expiry_cb([&](const Peer&) { expiry_count++; });

  constexpr uint16_t kKeyboardAppearance = 0x03C1;
  constexpr uint16_t kMouseAppearance = 0x03C2;
  RunFor(pw::chrono::SystemClock::duration(2));
  peer().SetAppearance(kKeyboardAppearance);
  EXPECT_EQ(kKeyboardAppearance, peer().appearance());
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_EQ(1, notify_count);
  EXPECT_EQ(1, expiry_count);

  // Setting the same appearance again does not re-notify listeners or advance
  // `last_updated()`.
  RunFor(pw::chrono::SystemClock::duration(2));
  peer().SetAppearance(kKeyboardAppearance);
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(2)));
  EXPECT_EQ(1, notify_count);
  EXPECT_EQ(1, expiry_count);

  RunFor(pw::chrono::SystemClock::duration(2));
  peer().SetAppearance(kMouseAppearance);
  EXPECT_EQ(kMouseAppearance, peer().appearance());
  EXPECT_EQ(peer().last_updated(),
            pw::chrono::SystemClock::time_point(std::chrono::nanoseconds(6)));
  EXPECT_EQ(2, notify_count);
  EXPECT_EQ(2, expiry_count);
}

TEST_F(PeerTest, SettingInquiryDataOfBondedPeerDoesNotUpdateName) {
  peer().RegisterName("alice");
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kLTK));

  const StaticByteBuffer kEirData(0x08,  // Length
                                  0x09,  // AD type: Complete Local Name
                                  'M',
                                  'a',
                                  'l',
                                  'l',
                                  'o',
                                  'r',
                                  'y');
  SendExtendedInquiryResult(kEirData);

  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ(peer().name().value(), "alice");
}

TEST_F(PeerTest, SettingInquiryDataOfBondedPeerDoesNotUpdateBrEdrData) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);

  // Populate the peer from an inquiry result prior to bonding.
  const DeviceClass kDeviceClass(0x000100);
  constexpr uint16_t kClockOffset = 0x1234;
  constexpr pw::bluetooth::emboss::PageScanRepetitionMode kPageScanRepMode =
      pw::bluetooth::emboss::PageScanRepetitionMode::R1_;
  const UUID kServiceUuid(uint16_t{0x1101});

  const StaticByteBuffer kEirData(
      0x03,  // Length
      static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x01,
      0x11);
  SendExtendedInquiryResult(
      kEirData, kDeviceClass, kClockOffset, kPageScanRepMode);

  ASSERT_TRUE(peer().bredr()->device_class().has_value());
  ASSERT_EQ(peer().bredr()->device_class().value(), kDeviceClass);
  ASSERT_TRUE(peer().bredr()->clock_offset().has_value());
  ASSERT_EQ(peer().bredr()->clock_offset().value(), kClockOffset);
  ASSERT_TRUE(peer().bredr()->page_scan_repetition_mode().has_value());
  ASSERT_EQ(peer().bredr()->page_scan_repetition_mode().value(),
            kPageScanRepMode);
  ASSERT_EQ(peer().bredr()->services().size(), 1u);
  ASSERT_EQ(peer().bredr()->services().count(kServiceUuid), 1u);

  ASSERT_TRUE(peer().MutBrEdr().SetBondData(kLTK));

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  // Inquiry results are unauthenticated and shouldn't update bonded peers.
  const StaticByteBuffer kBondedEirData(
      0x03,  // Length
      static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x02,
      0x11);
  SendExtendedInquiryResult(kBondedEirData,
                            DeviceClass(0x000200),
                            /*clock_offset=*/0x4321,
                            pw::bluetooth::emboss::PageScanRepetitionMode::R2_);

  EXPECT_EQ(peer().bredr()->device_class().value(), kDeviceClass);
  EXPECT_EQ(peer().bredr()->clock_offset().value(), kClockOffset);
  EXPECT_EQ(peer().bredr()->page_scan_repetition_mode().value(),
            kPageScanRepMode);
  EXPECT_EQ(peer().bredr()->services().size(), 1u);
  EXPECT_EQ(peer().bredr()->services().count(kServiceUuid), 1u);
  EXPECT_FALSE(listener_notified);
}

TEST_F(PeerTest, BrEdrDataSetEirDataDoesUpdatePeerName) {
  peer().MutBrEdr();  // Initialize BrEdrData.
  ASSERT_FALSE(peer().name().has_value());

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  const StaticByteBuffer kEirData(0x0D,  // Length (13)
                                  0x09,  // AD type: Complete Local Name
                                  'S',
                                  'a',
                                  'p',
                                  'p',
                                  'h',
                                  'i',
                                  'r',
                                  'e',
                                  0xf0,
                                  0x9f,
                                  0x92,
                                  0x96);

  SendExtendedInquiryResult(kEirData);

  EXPECT_TRUE(listener_notified);  // Fresh EIR data results in an update
  ASSERT_TRUE(peer().name().has_value());
  EXPECT_EQ(peer().name().value(), "Sapphire💖");
}

TEST_F(PeerTest, SetEirDataUpdatesServiceUUIDs) {
  peer().MutBrEdr();  // Initialize BrEdrData.
  const StaticByteBuffer kEirJustServiceUuids{
      // One 16-bit UUID: AudioSink
      0x03,
      static_cast<uint8_t>(DataType::kIncomplete16BitServiceUuids),
      0x0A,
      0x11,
  };

  SendExtendedInquiryResult(kEirJustServiceUuids);

  EXPECT_EQ(peer().bredr()->services().size(), 1u);
  EXPECT_EQ(peer().bredr()->services().count(UUID((uint16_t)0x110A)), 1u);
}

// 12345678-9abc-def0-1357-9bdf02468ace in little-endian wire order.
// clang-format off
constexpr UInt128 kTestUuid128Bytes = UInt128::FromLittleEndian({
    0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
    0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12});
// clang-format on

TEST_F(PeerTest, SetEirDataUpdates32BitServiceUUIDs) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // Two 32-bit UUIDs in little-endian: 0x12345678, 0x87654321.
  // clang-format off
  const StaticByteBuffer kIncompleteEir(
      0x09, static_cast<uint8_t>(DataType::kIncomplete32BitServiceUuids),
      0x78, 0x56, 0x34, 0x12,
      0x21, 0x43, 0x65, 0x87);
  // clang-format on
  SendExtendedInquiryResult(kIncompleteEir, kDeviceClass);

  EXPECT_EQ(notify_count, 1);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint32_t{0x12345678}),
                                              UUID(uint32_t{0x87654321})));

  // One 32-bit UUID in little-endian: 0x90ABCDEF.
  // clang-format off
  const StaticByteBuffer kCompleteEir(
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0xEF, 0xCD, 0xAB, 0x90);
  // clang-format on
  SendExtendedInquiryResult(kCompleteEir, kDeviceClass);

  EXPECT_EQ(notify_count, 2);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint32_t{0x12345678}),
                                              UUID(uint32_t{0x87654321}),
                                              UUID(uint32_t{0x90ABCDEF})));
}

TEST_F(PeerTest, SetEirDataUpdates128BitServiceUUIDs) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  const UUID kExpectedIncomplete(kTestUuid128Bytes);
  ASSERT_EQ(kExpectedIncomplete.ToString(),
            "12345678-9abc-def0-1357-9bdf02468ace");
  // clang-format off
  const UUID kExpectedComplete1(UInt128::FromLittleEndian({
      0x87, 0x96, 0xA5, 0xB4, 0xC3, 0xD2, 0xE1, 0xF0,
      0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE}));
  const UUID kExpectedComplete2(UInt128::FromLittleEndian({
      0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88,
      0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0x00}));
  // clang-format on
  ASSERT_EQ(kExpectedComplete1.ToString(),
            "fedcba98-7654-3210-f0e1-d2c3b4a59687");
  ASSERT_EQ(kExpectedComplete2.ToString(),
            "00112233-4455-6677-8899-aabbccddeeff");

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // 12345678-9abc-def0-1357-9bdf02468ace in little-endian byte order.
  // clang-format off
  const StaticByteBuffer kIncompleteEir(
      0x11, static_cast<uint8_t>(DataType::kIncomplete128BitServiceUuids),
      0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
      0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12);
  // clang-format on
  SendExtendedInquiryResult(kIncompleteEir, kDeviceClass);

  EXPECT_EQ(notify_count, 1);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(kExpectedIncomplete));
#ifndef NINSPECT
  EXPECT_EQ(InspectBrEdrServices(), "{ 12345678-9abc-def0-1357-9bdf02468ace }");
#endif  // NINSPECT

  // fedcba98-7654-3210-f0e1-d2c3b4a59687 and
  // 00112233-4455-6677-8899-aabbccddeeff in little-endian byte order.
  // clang-format off
  const StaticByteBuffer kCompleteEir(
      0x21, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0x87, 0x96, 0xA5, 0xB4, 0xC3, 0xD2, 0xE1, 0xF0,
      0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
      0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA, 0x99, 0x88,
      0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0x00);
  // clang-format on
  SendExtendedInquiryResult(kCompleteEir, kDeviceClass);

  EXPECT_EQ(notify_count, 2);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(
                  kExpectedIncomplete, kExpectedComplete1, kExpectedComplete2));
}

TEST_F(PeerTest, SetEirDataUpdatesMixedWidthServiceUUIDs) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  const UUID kExpected128(kTestUuid128Bytes);
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // clang-format off
  const StaticByteBuffer kMixedEir(
      0x03, static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x0B, 0x11,
      0x05, static_cast<uint8_t>(DataType::kIncomplete32BitServiceUuids),
      0x78, 0x56, 0x34, 0x12,
      0x11, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
      0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12);
  // clang-format on
  SendExtendedInquiryResult(kMixedEir, kDeviceClass);

  EXPECT_EQ(notify_count, 1);
  EXPECT_THAT(
      peer().bredr()->services(),
      ::testing::UnorderedElementsAre(
          UUID(uint16_t{0x110B}), UUID(uint32_t{0x12345678}), kExpected128));
}

TEST_F(PeerTest, SetEirDataDeduplicatesEquivalentServiceUUIDsAcrossWidths) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // Add 16-bit UUID 0x110A.
  const StaticByteBuffer kEir16(
      0x03,
      static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x0A,
      0x11);
  SendExtendedInquiryResult(kEir16, kDeviceClass);
  EXPECT_EQ(notify_count, 1);
  ASSERT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint16_t{0x110A})));

  // Re-receiving 0x110A as a 32-bit UUID (0x0000110A) is a no-op.
  // clang-format off
  const StaticByteBuffer kEir32Dup(
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x0A, 0x11, 0x00, 0x00);
  // clang-format on
  SendExtendedInquiryResult(kEir32Dup, kDeviceClass);
  EXPECT_EQ(notify_count, 1);
  EXPECT_EQ(peer().bredr()->services().size(), 1u);

  // Re-receiving 0x110A in full 128-bit Bluetooth Base UUID form is a no-op.
  // clang-format off
  const StaticByteBuffer kEir128DupOf16(
      0x11, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80,
      0x00, 0x10, 0x00, 0x00, 0x0A, 0x11, 0x00, 0x00);
  // clang-format on
  SendExtendedInquiryResult(kEir128DupOf16, kDeviceClass);
  EXPECT_EQ(notify_count, 1);
  EXPECT_EQ(peer().bredr()->services().size(), 1u);

  // Add 32-bit UUID 0x12345678.
  // clang-format off
  const StaticByteBuffer kEir32(
      0x05, static_cast<uint8_t>(DataType::kIncomplete32BitServiceUuids),
      0x78, 0x56, 0x34, 0x12);
  // clang-format on
  SendExtendedInquiryResult(kEir32, kDeviceClass);
  EXPECT_EQ(notify_count, 2);
  EXPECT_EQ(peer().bredr()->services().size(), 2u);

  // Re-receiving 0x12345678 in full 128-bit Bluetooth Base UUID form is a
  // no-op.
  // clang-format off
  const StaticByteBuffer kEir128DupOf32(
      0x11, static_cast<uint8_t>(DataType::kIncomplete128BitServiceUuids),
      0xFB, 0x34, 0x9B, 0x5F, 0x80, 0x00, 0x00, 0x80,
      0x00, 0x10, 0x00, 0x00, 0x78, 0x56, 0x34, 0x12);
  // clang-format on
  SendExtendedInquiryResult(kEir128DupOf32, kDeviceClass);
  EXPECT_EQ(notify_count, 2);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint16_t{0x110A}),
                                              UUID(uint32_t{0x12345678})));

  // Re-receiving the same custom 128-bit UUID does not notify a second time.
  // clang-format off
  const StaticByteBuffer kEir128Custom(
      0x11, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
      0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12);
  // clang-format on
  const UUID kExpected128(kTestUuid128Bytes);
  SendExtendedInquiryResult(kEir128Custom, kDeviceClass);
  EXPECT_EQ(notify_count, 3);
  SendExtendedInquiryResult(kEir128Custom, kDeviceClass);
  EXPECT_EQ(notify_count, 3);
  EXPECT_THAT(
      peer().bredr()->services(),
      ::testing::UnorderedElementsAre(
          UUID(uint16_t{0x110A}), UUID(uint32_t{0x12345678}), kExpected128));
}

TEST_F(PeerTest, SetEirDataIgnoresEmptyAndMalformedServiceUUIDs) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // Empty (length=1) service UUID TLVs for each width should be ignored.
  // clang-format off
  const StaticByteBuffer kEmptyUuidTlvs(
      0x01, static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x01, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x01, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids));
  // clang-format on
  SendExtendedInquiryResult(kEmptyUuidTlvs, kDeviceClass);
  EXPECT_EQ(notify_count, 0);
  EXPECT_TRUE(peer().bredr()->services().empty());

  // Malformed (non-multiple payload size) TLVs alone should be ignored without
  // notifying listeners.
  // clang-format off
  const StaticByteBuffer kMalformedOnly(
      0x04, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x01, 0x02, 0x03,
      0x10, static_cast<uint8_t>(DataType::kIncomplete128BitServiceUuids),
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F);
  // clang-format on
  SendExtendedInquiryResult(kMalformedOnly, kDeviceClass);
  EXPECT_EQ(notify_count, 0);
  EXPECT_TRUE(peer().bredr()->services().empty());

  // Malformed (non-multiple payload size) TLVs (1/3/15 bytes) and an empty TLV
  // should be skipped without dropping the subsequent valid 32-bit UUID TLV.
  // clang-format off
  const StaticByteBuffer kMalformedFollowedByValid(
      0x02, static_cast<uint8_t>(DataType::kIncomplete16BitServiceUuids),
      0xAA,
      0x04, static_cast<uint8_t>(DataType::kIncomplete32BitServiceUuids),
      0x01, 0x02, 0x03,
      0x10, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
      0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
      0x01, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x01, 0x02, 0x03, 0x04);
  // clang-format on
  SendExtendedInquiryResult(kMalformedFollowedByValid, kDeviceClass);
  EXPECT_EQ(notify_count, 1);
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint32_t{0x04030201})));
}

TEST_F(PeerTest,
       SettingInquiryDataOfBondedPeerDoesNotUpdate32BitOr128BitServices) {
  SetUpPeer(/*address=*/kAddrBrEdr, /*connectable=*/true);
  ASSERT_TRUE(peer().MutBrEdr().SetBondData(kLTK));

  bool listener_notified = false;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { listener_notified = true; });

  // clang-format off
  const StaticByteBuffer kBondedEirData(
      0x05, static_cast<uint8_t>(DataType::kIncomplete32BitServiceUuids),
      0x21, 0x43, 0x65, 0x87,
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x78, 0x56, 0x34, 0x12,
      0x11, static_cast<uint8_t>(DataType::kIncomplete128BitServiceUuids),
      0x87, 0x96, 0xA5, 0xB4, 0xC3, 0xD2, 0xE1, 0xF0,
      0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE,
      0x11, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
      0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12);
  // clang-format on
  SendExtendedInquiryResult(kBondedEirData);

  EXPECT_TRUE(peer().bredr()->services().empty());
  EXPECT_FALSE(listener_notified);
}

TEST_F(PeerTest,
       SetEirDataLocalNameDoesNotClobberServiceUuidChangeNotification) {
  const DeviceClass kDeviceClass(0x000100);
  peer().MutBrEdr().SetDeviceClass(kDeviceClass);

  // Establish an initial complete local name from inquiry result.
  // clang-format off
  const StaticByteBuffer kInitialNameEir(
      0x05, static_cast<uint8_t>(DataType::kCompleteLocalName),
      'T', 'e', 's', 't');
  // clang-format on
  SendExtendedInquiryResult(kInitialNameEir, kDeviceClass);
  ASSERT_EQ(peer().name(), "Test");

  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });

  // New 32-bit service UUID followed by the same local name must still notify.
  // clang-format off
  const StaticByteBuffer kUuidThenSameNameEir(
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0x78, 0x56, 0x34, 0x12,
      0x05, static_cast<uint8_t>(DataType::kCompleteLocalName),
      'T', 'e', 's', 't');
  // clang-format on
  SendExtendedInquiryResult(kUuidThenSameNameEir, kDeviceClass);
  EXPECT_EQ(notify_count, 1);
  EXPECT_EQ(peer().name(), "Test");
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint32_t{0x12345678})));

  // New 128-bit service UUID followed by an invalid UTF-8 local name must still
  // notify without updating the name.
  // clang-format off
  const StaticByteBuffer kUuidThenInvalidNameEir(
      0x11, static_cast<uint8_t>(DataType::kComplete128BitServiceUuids),
      0xCE, 0x8A, 0x46, 0x02, 0xDF, 0x9B, 0x57, 0x13,
      0xF0, 0xDE, 0xBC, 0x9A, 0x78, 0x56, 0x34, 0x12,
      0x05, static_cast<uint8_t>(DataType::kCompleteLocalName),
      'B', 'a', 'd', 0xFF);
  // clang-format on
  const UUID kExpected128(kTestUuid128Bytes);
  SendExtendedInquiryResult(kUuidThenInvalidNameEir, kDeviceClass);
  EXPECT_EQ(notify_count, 2);
  EXPECT_EQ(peer().name(), "Test");
  EXPECT_THAT(peer().bredr()->services(),
              ::testing::UnorderedElementsAre(UUID(uint32_t{0x12345678}),
                                              kExpected128));

  // New 16-bit service UUID followed by a lower-priority local name when a
  // higher-priority name is already registered must still notify.
  ASSERT_TRUE(peer().RegisterName("HigherPriority",
                                  Peer::NameSource::kNameDiscoveryProcedure));
  EXPECT_EQ(notify_count, 3);

  // clang-format off
  const StaticByteBuffer kUuidThenLowerPriorityNameEir(
      0x03, static_cast<uint8_t>(DataType::kComplete16BitServiceUuids),
      0x0B, 0x11,
      0x06, static_cast<uint8_t>(DataType::kCompleteLocalName),
      'L', 'o', 'w', 'e', 'r');
  // clang-format on
  SendExtendedInquiryResult(kUuidThenLowerPriorityNameEir, kDeviceClass);
  EXPECT_EQ(notify_count, 4);
  EXPECT_EQ(peer().name(), "HigherPriority");
  EXPECT_THAT(
      peer().bredr()->services(),
      ::testing::UnorderedElementsAre(
          UUID(uint16_t{0x110B}), UUID(uint32_t{0x12345678}), kExpected128));
}

TEST_F(PeerTest, LowEnergyStoreBondCallsCallback) {
  int cb_count = 0;
  set_store_le_bond_cb([&cb_count](const sm::PairingData&) {
    cb_count++;
    return true;
  });

  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  EXPECT_TRUE(peer().MutLe().StoreBond(data));
  EXPECT_EQ(cb_count, 1);
}

TEST_F(PeerTest, DowngradingBrEdrBondFails) {
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));
  EXPECT_FALSE(peer().MutBrEdr().SetBondData(kLessSecureBrEdrKey));
  ASSERT_TRUE(peer().MutBrEdr().link_key().has_value());
  EXPECT_EQ(peer().MutBrEdr().link_key().value(), kSecureBrEdrKey);
}

TEST_F(PeerTest, OverwritingBrEdrBondWithSameSecuritySucceeds) {
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey));
  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kSecureBrEdrKey2));
  ASSERT_TRUE(peer().MutBrEdr().link_key().has_value());
  EXPECT_EQ(peer().MutBrEdr().link_key().value(), kSecureBrEdrKey2);
}

TEST_F(PeerTest, LowEnergyPairingToken) {
  EXPECT_FALSE(peer().MutLe().is_pairing());
  int count_0 = 0;
  peer().MutLe().add_pairing_completion_callback([&count_0]() { count_0++; });
  EXPECT_EQ(count_0, 1);
  std::optional<Peer::PairingToken> token = peer().MutLe().RegisterPairing();
  int count_1 = 0;
  peer().MutLe().add_pairing_completion_callback([&count_1]() { count_1++; });
  int count_2 = 0;
  peer().MutLe().add_pairing_completion_callback([&count_2]() { count_2++; });
  EXPECT_EQ(count_1, 0);
  EXPECT_EQ(count_2, 0);
  token.reset();
  EXPECT_EQ(count_1, 1);
  EXPECT_EQ(count_2, 1);
}

TEST_F(PeerTest, BrEdrPairingToken) {
  EXPECT_FALSE(peer().MutBrEdr().is_pairing());
  int count_0 = 0;
  peer().MutBrEdr().add_pairing_completion_callback([&count_0] { count_0++; });
  EXPECT_EQ(count_0, 1);
  std::optional<Peer::PairingToken> token = peer().MutBrEdr().RegisterPairing();
  int count_1 = 0;
  peer().MutBrEdr().add_pairing_completion_callback([&count_1] { count_1++; });
  int count_2 = 0;
  peer().MutBrEdr().add_pairing_completion_callback([&count_2] { count_2++; });
  EXPECT_EQ(count_1, 0);
  EXPECT_EQ(count_2, 0);
  token.reset();
  EXPECT_EQ(count_1, 1);
  EXPECT_EQ(count_2, 1);
}

TEST_F(PeerTest,
       ClearBondDataDoesNotSetIdentityKnownToFalseIfAddressIsLEPublic) {
  ASSERT_EQ(peer().address().type(), DeviceAddress::Type::kLEPublic);
  EXPECT_TRUE(peer().identity_known());
  sm::PairingData data;
  data.peer_ltk = kLTK;
  data.local_ltk = kLTK;
  data.irk = sm::Key(sm::SecurityProperties(), UInt128::FromLittleEndian({4}));
  EXPECT_TRUE(peer().MutLe().SetBondData(data));
  EXPECT_TRUE(peer().identity_known());
  peer().MutLe().ClearBondData();
  EXPECT_TRUE(peer().identity_known());
}

TEST_F(PeerTest, SetInquiryDataWithInvalidRssiIgnored) {
  EXPECT_EQ(peer().rssi(), hci_spec::kRSSIInvalid);

  const StaticByteBuffer kEirData(0x05,  // Length
                                  0x09,  // AD type: Complete Local Name
                                  'T',
                                  'e',
                                  's',
                                  't');
  SendExtendedInquiryResult(kEirData,
                            /*device_class=*/std::nullopt,
                            /*clock_offset=*/std::nullopt,
                            /*page_scan_rep_mode=*/std::nullopt,
                            /*rssi=*/hci_spec::kMaxRssi + 1);
  EXPECT_EQ(peer().rssi(), hci_spec::kRSSIInvalid);

  StaticPacket<pw::bluetooth::emboss::InquiryResultWithRssiWriter>
      inquiry_result_rssi;
  inquiry_result_rssi.view().bd_addr().CopyFrom(
      peer().address().value().view());
  inquiry_result_rssi.view().rssi().UncheckedWrite(hci_spec::kMaxRssi + 1);
  peer().MutBrEdr().SetInquiryData(inquiry_result_rssi.view());
  EXPECT_EQ(peer().rssi(), hci_spec::kRSSIInvalid);
}

// One 240-byte EIR can carry one TLV: [len=0xEF][type=0x03][119 * uint16].
constexpr size_t kUuidsPerEir = 119;

class PeerEirServicesTest : public PeerTest {
 protected:
  void SetUp() override {
    SetUpPeer(kAddrBrEdr, /*connectable=*/true);
    set_update_expiry_cb([this](const Peer&) { update_expiry_count_++; });
  }

  int update_expiry_count() const { return update_expiry_count_; }

  // Builds a 240-byte EIR whose first (and only) TLV is a
  // Complete-16-bit-Service-UUIDs list of |kUuidsPerEir| consecutive values
  // starting at |first_uuid|, wraps it in an HCI Extended Inquiry Result
  // event, and feeds it through the production SetInquiryData() path.
  void InjectEirWithUuids(uint16_t first_uuid) {
    InjectEirWith16BitUuids(first_uuid, kUuidsPerEir);
  }

  void InjectEirWith16BitUuids(uint16_t first_uuid, size_t count) {
    ASSERT_LE(count, kUuidsPerEir);
    DynamicByteBuffer eir(2 + count * 2);
    eir[0] = static_cast<uint8_t>(1 + count * 2);
    eir[1] = static_cast<uint8_t>(DataType::kComplete16BitServiceUuids);
    for (size_t i = 0; i < count; ++i) {
      uint16_t uuid_value = static_cast<uint16_t>(first_uuid + i);
      eir[2 + 2 * i] = static_cast<uint8_t>(uuid_value & 0xFF);
      eir[2 + 2 * i + 1] = static_cast<uint8_t>(uuid_value >> 8);
    }
    SendExtendedInquiryResult(eir);
  }

  void InjectEirWith32BitUuids(uint32_t first_uuid, size_t count) {
    constexpr size_t kMax32BitPerEir =
        (hci_spec::kExtendedInquiryResponseBytes - 2) / 4;
    ASSERT_LE(count, kMax32BitPerEir);
    DynamicByteBuffer eir(2 + count * 4);
    eir[0] = static_cast<uint8_t>(1 + count * 4);
    eir[1] = static_cast<uint8_t>(DataType::kComplete32BitServiceUuids);
    for (size_t i = 0; i < count; ++i) {
      uint32_t uuid_value = first_uuid + static_cast<uint32_t>(i);
      eir[2 + 4 * i] = static_cast<uint8_t>(uuid_value & 0xFF);
      eir[2 + 4 * i + 1] = static_cast<uint8_t>((uuid_value >> 8) & 0xFF);
      eir[2 + 4 * i + 2] = static_cast<uint8_t>((uuid_value >> 16) & 0xFF);
      eir[2 + 4 * i + 3] = static_cast<uint8_t>((uuid_value >> 24) & 0xFF);
    }
    SendExtendedInquiryResult(eir);
  }

  static UInt128 Make128BitUuidBytes(uint32_t id) {
    // Non-SIG-base 128-bit UUID so entries never collide with 16/32-bit UUIDs.
    // clang-format off
    return UInt128::FromLittleEndian({
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x09, 0x0A, 0x0B, 0x0C,
        static_cast<uint8_t>(id & 0xFF),
        static_cast<uint8_t>((id >> 8) & 0xFF),
        static_cast<uint8_t>((id >> 16) & 0xFF),
        static_cast<uint8_t>((id >> 24) & 0xFF)});
    // clang-format on
  }

  void InjectEirWith128BitUuids(uint32_t first_id, size_t count) {
    constexpr size_t kMax128BitPerEir =
        (hci_spec::kExtendedInquiryResponseBytes - 2) / 16;
    ASSERT_LE(count, kMax128BitPerEir);
    DynamicByteBuffer eir(2 + count * 16);
    eir[0] = static_cast<uint8_t>(1 + count * 16);
    eir[1] = static_cast<uint8_t>(DataType::kComplete128BitServiceUuids);
    for (size_t i = 0; i < count; ++i) {
      const UInt128 bytes =
          Make128BitUuidBytes(first_id + static_cast<uint32_t>(i));
      std::copy(bytes.ToLittleEndian().begin(),
                bytes.ToLittleEndian().end(),
                eir.mutable_data() + 2 + 16 * i);
    }
    SendExtendedInquiryResult(eir);
  }

 private:
  int update_expiry_count_ = 0;
};

// Tests that when a single EIR containing more than kMaxPeerEirServices UUIDs
// is received, the services set size is capped at kMaxPeerEirServices.
TEST_F(PeerEirServicesTest, SingleEirIsCappedAtMaxServices) {
  peer().MutBrEdr();
  ASSERT_EQ(peer().bredr()->services().size(), 0u);

  InjectEirWithUuids(/*first_uuid=*/0x0000);

  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);
}

// Tests that across repeated EIR receptions with distinct UUIDs from the same
// peer, the services set size does not grow unboundedly and remains capped at
// kMaxPeerEirServices.
TEST_F(PeerEirServicesTest, ServicesSetIsCappedAcrossRepeatedEirReceptions) {
  peer().MutBrEdr();

  constexpr size_t kRounds = 50;  // 50 EIRs * 119 UUIDs = 5950 entries.
  for (size_t round = 0; round < kRounds; ++round) {
    InjectEirWithUuids(static_cast<uint16_t>(round * kUuidsPerEir));
  }

  const size_t final_size = peer().bredr()->services().size();
  EXPECT_EQ(final_size, kMaxPeerEirServices)
      << "Regression: Peer::BrEdrData::services_ grew to " << final_size
      << " entries across repeated EIR receptions; expected cap at "
      << kMaxPeerEirServices;

  // Expiry was refreshed on every reception, defeating the 60 s cache timeout.
  EXPECT_GE(update_expiry_count(), static_cast<int>(kRounds));
}

TEST_F(PeerEirServicesTest, ServicesSetIsCappedFor32BitUuids) {
  peer().MutBrEdr();
  // One 240-byte EIR fits at most 59 32-bit UUIDs; two fit 118 > 64.
  constexpr size_t kBatchSize = 59;
  InjectEirWith32BitUuids(/*first_uuid=*/0x00010000, kBatchSize);
  ASSERT_EQ(peer().bredr()->services().size(), kBatchSize);

  InjectEirWith32BitUuids(/*first_uuid=*/0x00020000, kBatchSize);
  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);
}

TEST_F(PeerEirServicesTest, ServicesSetIsCappedFor128BitUuids) {
  peer().MutBrEdr();
  // One 240-byte EIR fits at most 14 128-bit UUIDs; five fit 70 > 64.
  constexpr size_t kBatchSize = 14;
  for (uint32_t round = 0; round < 5; ++round) {
    InjectEirWith128BitUuids(/*first_id=*/round * kBatchSize, kBatchSize);
  }
  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);
}

TEST_F(PeerEirServicesTest, ServicesSetIsCappedAcrossMixedUuidWidths) {
  peer().MutBrEdr().SetDeviceClass(DeviceClass());

  // 40 16-bit + 20 32-bit + 10 128-bit = 70 distinct UUIDs; cap is 64.
  InjectEirWith16BitUuids(/*first_uuid=*/0x0100, /*count=*/40);
  ASSERT_EQ(peer().bredr()->services().size(), 40u);

  InjectEirWith32BitUuids(/*first_uuid=*/0x00010000, /*count=*/20);
  ASSERT_EQ(peer().bredr()->services().size(), 60u);

  InjectEirWith128BitUuids(/*first_id=*/0, /*count=*/10);
  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);

  // First 4 128-bit UUIDs should be kept; the rest dropped.
  for (uint32_t i = 0; i < 4; ++i) {
    EXPECT_EQ(peer().bredr()->services().count(UUID(Make128BitUuidBytes(i))),
              1u);
  }
  for (uint32_t i = 4; i < 10; ++i) {
    EXPECT_EQ(peer().bredr()->services().count(UUID(Make128BitUuidBytes(i))),
              0u);
  }

  // Subsequent EIR with only new UUIDs at cap must not notify listeners.
  int notify_count = 0;
  set_notify_listeners_cb(
      [&](auto&, Peer::NotifyListenersChange) { notify_count++; });
  InjectEirWith32BitUuids(/*first_uuid=*/0x00020000, /*count=*/4);
  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);
  EXPECT_EQ(notify_count, 0);

  // Subsequent fields (e.g. Complete Local Name) after an ignored UUID TLV
  // at cap must still be processed.
  // clang-format off
  const StaticByteBuffer kUuidAtCapThenName(
      0x05, static_cast<uint8_t>(DataType::kComplete32BitServiceUuids),
      0xEF, 0xCD, 0xAB, 0x90,
      0x05, static_cast<uint8_t>(DataType::kCompleteLocalName),
      'N', 'a', 'm', 'e');
  // clang-format on
  SendExtendedInquiryResult(kUuidAtCapThenName, DeviceClass());
  EXPECT_EQ(peer().bredr()->services().size(), kMaxPeerEirServices);
  EXPECT_EQ(peer().name(), "Name");
  EXPECT_EQ(notify_count, 1);
}

TEST_F(PeerTest, DowngradingLowEnergyBondFails) {
  sm::PairingData secure_data;
  secure_data.peer_ltk =
      sm::LTK(sm::SecurityProperties(/*encrypted=*/true,
                                     /*authenticated=*/true,
                                     /*secure_connections=*/true,
                                     sm::kMaxEncryptionKeySize),
              hci_spec::LinkKey(UInt128::FromLittleEndian({1}), 2, 3));

  sm::PairingData weak_data;
  weak_data.peer_ltk =
      sm::LTK(sm::SecurityProperties(/*encrypted=*/true,
                                     /*authenticated=*/false,
                                     /*secure_connections=*/false,
                                     sm::kMaxEncryptionKeySize),
              hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));

  EXPECT_TRUE(peer().MutLe().SetBondData(secure_data));
  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_EQ(peer().le()->bond_data()->peer_ltk->key().value(),
            secure_data.peer_ltk->key().value());

  // Attempt downgrade
  EXPECT_FALSE(peer().MutLe().SetBondData(weak_data));

  // Verify it was NOT downgraded
  ASSERT_TRUE(peer().le()->bond_data().has_value());
  ASSERT_TRUE(peer().le()->bond_data()->peer_ltk.has_value());
  EXPECT_TRUE(peer().le()->bond_data()->peer_ltk->security().authenticated());
  EXPECT_EQ(peer().le()->bond_data()->peer_ltk->key().value(),
            secure_data.peer_ltk->key().value());
}

TEST_F(PeerTest, AsymmetricDowngradePeerLtkToWeakerLocalLtkFails) {
  const sm::LTK kAuthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/true,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({1}), 2, 3));
  const sm::LTK kUnauthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/false,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));

  sm::PairingData initial_data;
  initial_data.peer_ltk = kAuthLtk;
  ASSERT_TRUE(peer().MutLe().SetBondData(initial_data));

  sm::PairingData weaker_opposite_slot;
  weaker_opposite_slot.local_ltk = kUnauthLtk;
  EXPECT_FALSE(peer().MutLe().SetBondData(weaker_opposite_slot));

  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_EQ(peer().le()->bond_data()->peer_ltk, kAuthLtk);
  EXPECT_FALSE(peer().le()->bond_data()->local_ltk.has_value());
}

TEST_F(PeerTest, AsymmetricDowngradeLocalLtkToWeakerPeerLtkFails) {
  const sm::LTK kAuthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/true,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({1}), 2, 3));
  const sm::LTK kUnauthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/false,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));

  sm::PairingData initial_data;
  initial_data.local_ltk = kAuthLtk;
  ASSERT_TRUE(peer().MutLe().SetBondData(initial_data));

  sm::PairingData weaker_opposite_slot;
  weaker_opposite_slot.peer_ltk = kUnauthLtk;
  EXPECT_FALSE(peer().MutLe().SetBondData(weaker_opposite_slot));

  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_EQ(peer().le()->bond_data()->local_ltk, kAuthLtk);
  EXPECT_FALSE(peer().le()->bond_data()->peer_ltk.has_value());
}

TEST_F(PeerTest, DroppingExistingLtkWithCsrkOnlyBondFails) {
  const sm::LTK kAuthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/true,
                             /*secure_connections=*/true,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({1}), 2, 3));

  sm::PairingData initial_data;
  initial_data.peer_ltk = kAuthLtk;
  ASSERT_TRUE(peer().MutLe().SetBondData(initial_data));

  sm::PairingData csrk_only_data;
  csrk_only_data.csrk =
      sm::Key(sm::SecurityProperties(/*encrypted=*/true,
                                     /*authenticated=*/true,
                                     /*secure_connections=*/true,
                                     sm::kMaxEncryptionKeySize),
              UInt128::FromLittleEndian({9}));
  EXPECT_FALSE(peer().MutLe().SetBondData(csrk_only_data));

  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_EQ(peer().le()->bond_data()->peer_ltk, kAuthLtk);
  EXPECT_FALSE(peer().le()->bond_data()->csrk.has_value());
}

TEST_F(PeerTest, AsymmetricEqualOrStrongerOppositeSlotLtkSucceeds) {
  const sm::LTK kUnauthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/false,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({1}), 2, 3));
  const sm::LTK kEqualUnauthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/false,
                             /*secure_connections=*/false,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({4}), 5, 6));
  const sm::LTK kStrongerAuthLtk(
      sm::SecurityProperties(/*encrypted=*/true,
                             /*authenticated=*/true,
                             /*secure_connections=*/true,
                             sm::kMaxEncryptionKeySize),
      hci_spec::LinkKey(UInt128::FromLittleEndian({7}), 8, 9));

  sm::PairingData initial_data;
  initial_data.peer_ltk = kUnauthLtk;
  ASSERT_TRUE(peer().MutLe().SetBondData(initial_data));

  sm::PairingData equal_local_data;
  equal_local_data.local_ltk = kEqualUnauthLtk;
  EXPECT_TRUE(peer().MutLe().SetBondData(equal_local_data));
  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_FALSE(peer().le()->bond_data()->peer_ltk.has_value());
  EXPECT_EQ(peer().le()->bond_data()->local_ltk, kEqualUnauthLtk);

  sm::PairingData stronger_peer_data;
  stronger_peer_data.peer_ltk = kStrongerAuthLtk;
  EXPECT_TRUE(peer().MutLe().SetBondData(stronger_peer_data));
  ASSERT_TRUE(peer().le()->bond_data().has_value());
  EXPECT_EQ(peer().le()->bond_data()->peer_ltk, kStrongerAuthLtk);
  EXPECT_FALSE(peer().le()->bond_data()->local_ltk.has_value());
}

TEST_F(PeerTest, StoreBondPreventsDowngrade) {
  int bond_updated_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange change) {
    if (change == Peer::NotifyListenersChange::kNewBond) {
      bond_updated_count++;
    }
  });
  // Initialize BrEdrData and set strong bond data.
  EXPECT_TRUE(peer().MutBrEdr().StoreBond(kSecureBrEdrKey2));
  EXPECT_EQ(bond_updated_count, 1);
  ASSERT_TRUE(peer().bredr()->bonded());
  ASSERT_TRUE(peer().bredr()->link_key().has_value());
  EXPECT_EQ(*peer().bredr()->link_key(), kSecureBrEdrKey2);

  // Try to update with weaker security level.
  EXPECT_FALSE(peer().MutBrEdr().StoreBond(kLessSecureBrEdrKey));
  EXPECT_EQ(bond_updated_count, 1);
  EXPECT_EQ(*peer().bredr()->link_key(), kSecureBrEdrKey2);
}

TEST_F(PeerTest, StoreBondUpgradesKeyAndSecurityProperties) {
  int bond_updated_count = 0;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange change) {
    if (change == Peer::NotifyListenersChange::kNewBond) {
      bond_updated_count++;
    }
  });

  // Initialize BrEdrData and set weak bond data.
  EXPECT_TRUE(peer().MutBrEdr().StoreBond(kLessSecureBrEdrKey));
  EXPECT_EQ(bond_updated_count, 1);
  ASSERT_TRUE(peer().bredr()->bonded());
  ASSERT_TRUE(peer().bredr()->link_key().has_value());
  EXPECT_EQ(*peer().bredr()->link_key(), kLessSecureBrEdrKey);

  // Upgrade with stronger security properties and new link key value.
  EXPECT_TRUE(peer().MutBrEdr().StoreBond(kSecureBrEdrKey2));
  EXPECT_EQ(bond_updated_count, 2);
  EXPECT_EQ(*peer().bredr()->link_key(), kSecureBrEdrKey2);
}

#ifndef NINSPECT
TEST_F(PeerTest, BrEdrBondMetrics) {
  EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 0u);
  EXPECT_EQ(MetricsBrEdrBondFailureEvents(), 0u);

  EXPECT_TRUE(peer().MutBrEdr().SetBondData(kLessSecureBrEdrKey));
  EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 0u);
  EXPECT_EQ(MetricsBrEdrBondFailureEvents(), 0u);

  bool listener_notified = false;
  set_notify_listeners_cb([&](const Peer&, Peer::NotifyListenersChange change) {
    if (change == Peer::NotifyListenersChange::kNewBond) {
      listener_notified = true;
      EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 1u);
    }
  });
  EXPECT_TRUE(peer().MutBrEdr().StoreBond(kSecureBrEdrKey2));
  EXPECT_TRUE(listener_notified);
  EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 1u);
  EXPECT_EQ(MetricsBrEdrBondFailureEvents(), 0u);

  EXPECT_FALSE(peer().MutBrEdr().StoreBond(kLessSecureBrEdrKey));
  EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 1u);
  EXPECT_EQ(MetricsBrEdrBondFailureEvents(), 1u);

  peer().MutBrEdr().RecordBondFailure();
  EXPECT_EQ(MetricsBrEdrBondSuccessEvents(), 1u);
  EXPECT_EQ(MetricsBrEdrBondFailureEvents(), 2u);
}
#endif  // NINSPECT

}  // namespace
}  // namespace bt::gap

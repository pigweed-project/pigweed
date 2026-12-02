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

#include "pw_bluetooth_sapphire/internal/host/hci/legacy_low_energy_scanner.h"

#include <cstring>
#include <vector>

#include "pw_bluetooth/hci_events.emb.h"
#include "pw_bluetooth_sapphire/internal/host/hci/advertising_packet_filter.h"
#include "pw_bluetooth_sapphire/internal/host/hci/fake_local_address_delegate.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_peer.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"

namespace bt::hci {

using bt::testing::FakeController;
using bt::testing::FakePeer;
using TestingBase = bt::testing::FakeDispatcherControllerTest<FakeController>;

constexpr pw::chrono::SystemClock::duration kPwScanResponseTimeout =
    std::chrono::seconds(2);

const StaticByteBuffer kPlainAdvDataBytes(
    5, bt::DataType::kCompleteLocalName, 'T', 'e', 's', 't');
const StaticByteBuffer kPlainScanRspBytes(
    5, bt::DataType::kCompleteLocalName, 'D', 'a', 't', 'a');

const DeviceAddress kPublicAddr(DeviceAddress::Type::kLEPublic, {1});

class LegacyLowEnergyScannerTest : public TestingBase,
                                   public LowEnergyScanner::Delegate {
 public:
  LegacyLowEnergyScannerTest() = default;
  ~LegacyLowEnergyScannerTest() override = default;

 protected:
  void SetUp() override {
    TestingBase::SetUp();

    FakeController::Settings settings;
    settings.ApplyLegacyLEConfig();
    test_device()->set_settings(settings);

    scanner_ = std::make_unique<LegacyLowEnergyScanner>(
        fake_address_delegate(),
        AdvertisingPacketFilter::Config(
            false,
            0,
            AdvertisingPacketFilter::Config::DeliveryMode::kImmediate),
        transport()->GetWeakPtr(),
        dispatcher());
    scanner_->SetPacketFilters(0, {});
    scanner_->set_delegate(this);

    auto p = std::make_unique<FakePeer>(kPublicAddr,
                                        dispatcher(),
                                        /*scannable=*/true,
                                        /*send_advertising_report=*/true);
    p->set_use_extended_advertising_pdus(true);
    p->set_advertising_data(kPlainAdvDataBytes);
    p->set_scan_response(kPlainScanRspBytes);
    peers_.push_back(std::move(p));
  }

  void TearDown() override {
    scanner_ = nullptr;
    test_device()->Stop();
    TestingBase::TearDown();
  }

  bool StartScan(bool active,
                 pw::chrono::SystemClock::duration period =
                     LowEnergyScanner::kPeriodInfinite) {
    LowEnergyScanner::ScanOptions options{
        .active = active,
        .filter_duplicates = true,
        .period = period,
        .scan_response_timeout = kPwScanResponseTimeout};
    return scanner()->StartScan(options, [](auto) {});
  }

  using PeerFoundCallback = fit::function<void(const LowEnergyScanResult&)>;
  void set_peer_found_callback(PeerFoundCallback cb) {
    peer_found_cb_ = std::move(cb);
  }

  // LowEnergyScanner::Delegate override:
  void OnPeerFound(const std::unordered_set<uint16_t>& /*scan_ids*/,
                   const LowEnergyScanResult& result) override {
    if (peer_found_cb_) {
      peer_found_cb_(result);
    }
  }

  LowEnergyScanner* scanner() const { return scanner_.get(); }
  FakeLocalAddressDelegate* fake_address_delegate() {
    return &fake_address_delegate_;
  }

  static constexpr size_t event_prefix_size =
      pw::bluetooth::emboss::LEAdvertisingReportSubevent::MinSizeInBytes();
  static constexpr size_t report_prefix_size =
      pw::bluetooth::emboss::LEAdvertisingReportData::MinSizeInBytes();

 private:
  std::unique_ptr<LowEnergyScanner> scanner_;
  PeerFoundCallback peer_found_cb_;
  std::vector<std::unique_ptr<FakePeer>> peers_;
  FakeLocalAddressDelegate fake_address_delegate_{dispatcher()};
};

// Ensure we can parse a single advertising report correctly
TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsSingleReport) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/false,
                                           /*scannable=*/false,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    test_device()->AddPeer(std::move(peer));
  }

  bool peer_found_callback_called = false;
  std::unordered_map<DeviceAddress, std::unique_ptr<DynamicByteBuffer>> map;

  set_peer_found_callback([&](const LowEnergyScanResult& result) {
    peer_found_callback_called = true;
    map[result.address()] =
        std::make_unique<DynamicByteBuffer>(result.data().size());
    result.data().Copy(&*map[result.address()]);
  });

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(false);
  test_device()->SendCommandChannelPacket(buffer);

  RunUntilIdle();
  ASSERT_TRUE(peer_found_callback_called);
  ASSERT_EQ(1u, map.count(peer->address()));
  ASSERT_TRUE(ContainersEqual(kPlainAdvDataBytes, *map[peer->address()]));
}

// Ensure we can parse multiple extended advertising reports correctly
TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsMultipleReports) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/true,
                                           /*scannable=*/true,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    peer->set_scan_response(kPlainScanRspBytes);
    test_device()->AddPeer(std::move(peer));
  }

  bool peer_found_callback_called = false;
  std::unordered_map<DeviceAddress, std::unique_ptr<DynamicByteBuffer>> map;

  set_peer_found_callback([&](const LowEnergyScanResult& result) {
    peer_found_callback_called = true;
    map[result.address()] =
        std::make_unique<DynamicByteBuffer>(result.data().size());
    result.data().Copy(&*map[result.address()]);
  });

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(true);
  test_device()->SendCommandChannelPacket(buffer);

  RunUntilIdle();
  ASSERT_TRUE(peer_found_callback_called);
  ASSERT_EQ(1u, map.count(peer->address()));
  ASSERT_EQ(kPlainAdvDataBytes.ToString() + kPlainScanRspBytes.ToString(),
            map[peer->address()]->ToString());
}

// Test that we check for enough data being present before constructing a view
// on top of it. This case hopefully should never happen since the
// Controller should always send back valid data but it's better to be
// careful and avoid a crash.
TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsNotEnoughData) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/true,
                                           /*scannable=*/true,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    test_device()->AddPeer(std::move(peer));
  }

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(false);
  auto params = pw::bluetooth::emboss::LEAdvertisingReportSubeventWriter(
      buffer.mutable_data(), buffer.size());
  auto report = pw::bluetooth::emboss::LEAdvertisingReportDataWriter(
      params.BackingStorage().data(), params.BackingStorage().SizeInBytes());
  report.data_length().Write(report.data_length().Read() + 1);
  test_device()->SendCommandChannelPacket(buffer);

  // there wasn't enough data available so we shouldn't have parsed out any
  // advertising reports
  set_peer_found_callback([&](const LowEnergyScanResult&) { FAIL(); });

  RunUntilIdle();
}

TEST_F(LegacyLowEnergyScannerTest,
       ParseAdvertisingReportsResidualBytesLessThanMinSize) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/false,
                                           /*scannable=*/false,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    test_device()->AddPeer(std::move(peer));
  }

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(false);

  // The buffer currently has 1 report. Let's expand it to have 1 extra byte,
  // but claim num_reports = 2.
  size_t original_size = buffer.size();
  DynamicByteBuffer expanded_buffer(original_size + 1);
  expanded_buffer.Write(buffer);
  expanded_buffer[original_size] = 0x00;  // extra trailing byte
  expanded_buffer[1] =
      expanded_buffer[1] + 1;  // update parameter total length in event header

  auto params = pw::bluetooth::emboss::LEAdvertisingReportSubeventWriter(
      expanded_buffer.mutable_data(), expanded_buffer.size());
  params.num_reports().Write(2);

  test_device()->SendCommandChannelPacket(expanded_buffer);

  // We should still successfully parse the first report, but gracefully ignore
  // the remaining 1 byte.
  bool peer_found_callback_called = false;
  set_peer_found_callback([&](const LowEnergyScanResult& result) {
    peer_found_callback_called = true;
    EXPECT_EQ(peer->address(), result.address());
  });

  RunUntilIdle();
  EXPECT_TRUE(peer_found_callback_called);
}

TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsInvalidAddressType) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/false,
                                           /*scannable=*/false,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    test_device()->AddPeer(std::move(peer));
  }

  // Verify that the scanner delegate is not called for the malformed report.
  set_peer_found_callback([&](const LowEnergyScanResult&) { FAIL(); });

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(false);

  // Overwrite the address type of the first report (at offset 5) to an invalid
  // value.
  buffer[5] = 0x04;

  test_device()->SendCommandChannelPacket(buffer);
  RunUntilIdle();

  // 0xFF (anonymous in extended advertising) is also invalid in legacy reports.
  buffer[5] = 0xFF;
  test_device()->SendCommandChannelPacket(buffer);
  RunUntilIdle();
}

TEST_F(LegacyLowEnergyScannerTest,
       ParseAdvertisingReportsSkipsInvalidAddressTypeAndDeliversValidReport) {
  const size_t report_size = report_prefix_size + kPlainAdvDataBytes.size();
  const size_t packet_size = event_prefix_size + 2 * report_size;

  auto event = hci::EventPacket::New<
      pw::bluetooth::emboss::LEAdvertisingReportSubeventWriter>(
      hci_spec::kLEMetaEventCode, packet_size);
  auto packet = event.view_t();
  packet.le_meta_event().subevent_code().Write(
      hci_spec::kLEAdvertisingReportSubeventCode);
  packet.num_reports().Write(2);

  uint8_t* reports_base = packet.reports().BackingStorage().begin();
  const DeviceAddress kRandomAddr(DeviceAddress::Type::kLERandom, {2});

  // First report has out-of-range address_type 0x05.
  pw::bluetooth::emboss::LEAdvertisingReportDataWriter bad_report(reports_base,
                                                                  report_size);
  bad_report.event_type().Write(pw::bluetooth::emboss::LEAdvertisingEventType::
                                    CONNECTABLE_AND_SCANNABLE_UNDIRECTED);
  bad_report.address_type().UncheckedWrite(
      static_cast<pw::bluetooth::emboss::LEAddressType>(0x05));
  bad_report.address().CopyFrom(kRandomAddr.value().view());
  bad_report.data_length().Write(kPlainAdvDataBytes.size());
  std::memcpy(bad_report.data().BackingStorage().begin(),
              kPlainAdvDataBytes.data(),
              kPlainAdvDataBytes.size());
  bad_report.rssi().Write(-60);

  // Second report has a valid public address.
  pw::bluetooth::emboss::LEAdvertisingReportDataWriter good_report(
      reports_base + report_size, report_size);
  good_report.event_type().Write(pw::bluetooth::emboss::LEAdvertisingEventType::
                                     CONNECTABLE_AND_SCANNABLE_UNDIRECTED);
  good_report.address_type().Write(
      pw::bluetooth::emboss::LEAddressType::PUBLIC);
  good_report.address().CopyFrom(kPublicAddr.value().view());
  good_report.data_length().Write(kPlainAdvDataBytes.size());
  std::memcpy(good_report.data().BackingStorage().begin(),
              kPlainAdvDataBytes.data(),
              kPlainAdvDataBytes.size());
  good_report.rssi().Write(-50);

  std::vector<DeviceAddress> found_peers;
  set_peer_found_callback([&](const LowEnergyScanResult& result) {
    found_peers.push_back(result.address());
  });

  ASSERT_TRUE(StartScan(/*active=*/false));
  RunUntilIdle();

  test_device()->SendCommandChannelPacket(event.data());
  RunUntilIdle();

  ASSERT_EQ(1u, found_peers.size());
  EXPECT_EQ(kPublicAddr, found_peers[0]);
}

// Verify that receiving a truncated LE Advertising Report event packet
// (smaller than the minimum subevent size) is handled gracefully without
// asserting or crashing.
TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsTruncatedEvent) {
  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  // Construct a 3-byte LE Meta Event with kLEAdvertisingReportSubeventCode and
  // no num_reports byte so CommandChannel dispatches it to the scanner.
  auto event = hci::EventPacket::New<pw::bluetooth::emboss::LEMetaEventWriter>(
      hci_spec::kLEMetaEventCode);
  event.view_t().subevent_code().Write(
      hci_spec::kLEAdvertisingReportSubeventCode);

  test_device()->SendCommandChannelPacket(event.data());

  set_peer_found_callback([&](const LowEnergyScanResult&) { FAIL(); });
  RunUntilIdle();
}

// Verify that an LE Advertising Report event with an invalid num_reports field
// (outside [1, 0x0A]) is safely dropped without crashing.
TEST_F(LegacyLowEnergyScannerTest, ParseAdvertisingReportsInvalidNumReports) {
  {
    auto peer = std::make_unique<FakePeer>(kPublicAddr,
                                           dispatcher(),
                                           /*connectable=*/false,
                                           /*scannable=*/false,
                                           /*send_advertising_report=*/false);
    peer->set_advertising_data(kPlainAdvDataBytes);
    test_device()->AddPeer(std::move(peer));
  }

  set_peer_found_callback([&](const LowEnergyScanResult&) { FAIL(); });

  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  auto peer = test_device()->FindPeer(kPublicAddr);
  DynamicByteBuffer buffer = peer->BuildLegacyAdvertisingReportEvent(false);

  auto packet = pw::bluetooth::emboss::LEAdvertisingReportSubeventWriter(
      buffer.mutable_data(), buffer.size());
  packet.num_reports().UncheckedWrite(0);

  test_device()->SendCommandChannelPacket(buffer);
  RunUntilIdle();
}

// Verify that an LE Advertising Report event with insufficient buffer for the
// fixed report header is safely dropped without reading out of bounds.
TEST_F(LegacyLowEnergyScannerTest,
       ParseAdvertisingReportsTruncatedReportHeader) {
  ASSERT_TRUE(StartScan(true));
  RunUntilIdle();

  // Allocate an event with num_reports=1 but only 2 bytes of reports buffer
  // (less than LEAdvertisingReportData::MinSizeInBytes()).
  constexpr size_t kEventPrefixSize =
      pw::bluetooth::emboss::LEAdvertisingReportSubevent::MinSizeInBytes();
  size_t packet_size = kEventPrefixSize + 2;

  auto event = hci::EventPacket::New<
      pw::bluetooth::emboss::LEAdvertisingReportSubeventWriter>(
      hci_spec::kLEMetaEventCode, packet_size);
  auto packet = event.view_t();
  packet.le_meta_event().subevent_code().Write(
      hci_spec::kLEAdvertisingReportSubeventCode);
  packet.num_reports().Write(1);

  test_device()->SendCommandChannelPacket(event.data());

  set_peer_found_callback([&](const LowEnergyScanResult&) { FAIL(); });
  RunUntilIdle();
}

}  // namespace bt::hci

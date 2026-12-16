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

#include "pw_bluetooth_sapphire/internal/host/hci/legacy_low_energy_advertiser.h"

#include <lib/fit/defer.h>

#include "pw_bluetooth_sapphire/internal/host/common/advertising_data.h"
#include "pw_bluetooth_sapphire/internal/host/common/device_address.h"
#include "pw_bluetooth_sapphire/internal/host/common/macros.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/fake_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_helpers.h"
#include "pw_bluetooth_sapphire/internal/host/transport/control_packets.h"

namespace bt {

using testing::FakeController;

namespace hci {

using AdvertisingOptions = LowEnergyAdvertiser::AdvertisingOptions;

namespace {

namespace pwemb = pw::bluetooth::emboss;
using TestingBase = bt::testing::FakeDispatcherControllerTest<FakeController>;

const DeviceAddress kPublicAddress(DeviceAddress::Type::kLEPublic, {1});
const DeviceAddress kRandomAddress(DeviceAddress::Type::kLERandom, {2});

constexpr AdvertisingIntervalRange kTestInterval(
    hci_spec::kLEAdvertisingIntervalMin, hci_spec::kLEAdvertisingIntervalMax);

class LegacyLowEnergyAdvertiserTest : public TestingBase {
 public:
  LegacyLowEnergyAdvertiserTest() = default;
  ~LegacyLowEnergyAdvertiserTest() override = default;

 protected:
  // TestingBase overrides:
  void SetUp() override {
    TestingBase::SetUp();

    // ACL data channel needs to be present for production hci::Connection
    // objects.
    TestingBase::InitializeACLDataChannel(
        hci::DataBufferInfo(),
        hci::DataBufferInfo(hci_spec::kMaxACLPayloadSize, 10));

    FakeController::Settings settings;
    settings.ApplyLegacyLEConfig();
    settings.bd_addr = kPublicAddress;
    test_device()->set_settings(settings);

    advertiser_ = std::make_unique<LegacyLowEnergyAdvertiser>(
        transport()->GetWeakPtr(), dispatcher());
  }

  void TearDown() override {
    advertiser_ = nullptr;
    test_device()->Stop();
    TestingBase::TearDown();
  }

  LegacyLowEnergyAdvertiser* advertiser() const { return advertiser_.get(); }

  void DestroyAdvertiser() { advertiser_.reset(); }

  ResultFunction<AdvertisementId> MakeExpectSuccessCallback() {
    return [this](Result<AdvertisementId> status) {
      last_status_ = status;
      EXPECT_EQ(fit::ok(), status);
    };
  }

  ResultFunction<AdvertisementId> MakeExpectErrorCallback() {
    return [this](Result<AdvertisementId> status) {
      last_status_ = status;
      EXPECT_EQ(fit::failed(), status);
    };
  }

  // Retrieves the last status, and resets the last status to empty.
  std::optional<Result<AdvertisementId>> last_status() { return last_status_; }

  // Makes some fake advertising data.
  // |include_flags| signals whether to include flag encoding size in the data
  // calculation.
  AdvertisingData GetExampleData(bool include_flags = true) {
    AdvertisingData result;

    auto name = "fuchsia";
    EXPECT_TRUE(result.SetLocalName(name));

    uint16_t appearance = 0x1234;
    result.SetAppearance(appearance);

    EXPECT_LE(result.CalculateBlockSize(include_flags),
              hci_spec::kMaxLEAdvertisingDataLength);

    return result;
  }

  // Makes fake advertising data that is too large.
  // |include_flags| signals whether to include flag encoding size in the data
  // calculation.
  AdvertisingData GetTooLargeExampleData(bool include_tx_power,
                                         bool include_flags) {
    AdvertisingData result;

    std::string name;
    if (include_tx_power && include_flags) {
      // |name| is 24 bytes. In TLV Format, this would require 1 + 1 + 24 = 26
      // bytes to serialize. The TX Power is encoded as 3 bytes. The flags are
      // encoded |kFlagsSize| = 3 bytes. Total = 32 bytes.
      result.SetTxPower(3);
      name = "fuchsiafuchsiafuchsia123";
    } else if (!include_tx_power && !include_flags) {
      // |name| is 30 bytes. In TLV Format, this would require 32 bytes to
      // serialize.
      name = "fuchsiafuchsiafuchsiafuchsia12";
    } else {
      if (include_tx_power)
        result.SetTxPower(3);
      // |name| 27 bytes: 29 bytes to serialize.
      // |TX Power| OR |flags|: 3 bytes to serialize.
      // Total = 32 bytes.
      name = "fuchsiafuchsiafuchsia123456";
    }
    EXPECT_TRUE(result.SetLocalName(name));

    // The maximum advertisement packet is:
    // |hci_spec::kMaxLEAdvertisingDataLength| = 31, and |result| = 32 bytes.
    // |result| should be too large to advertise.
    EXPECT_GT(result.CalculateBlockSize(include_flags),
              hci_spec::kMaxLEAdvertisingDataLength);

    return result;
  }

  void SetRandomAddress(DeviceAddress random_address) {
    auto emboss_packet =
        CommandPacket::New<pwemb::LESetRandomAddressCommandWriter>(
            hci_spec::kLESetRandomAddress);
    emboss_packet.view_t().random_address().CopyFrom(
        random_address.value().view());

    test_device()->SendCommand(emboss_packet.data().subspan());
    RunUntilIdle();
  }

 private:
  std::unique_ptr<LegacyLowEnergyAdvertiser> advertiser_;

  std::optional<Result<AdvertisementId>> last_status_;

  BT_DISALLOW_COPY_AND_ASSIGN_ALLOW_MOVE(LegacyLowEnergyAdvertiserTest);
};

// Rejects StartAdvertising for a different address when Advertising already
TEST_F(LegacyLowEnergyAdvertiserTest, NoAdvertiseTwice) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(kRandomAddress);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();

  EXPECT_TRUE(last_status());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);

  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
  EXPECT_EQ(pw::bluetooth::emboss::LEOwnAddressType::RANDOM,
            test_device()->legacy_advertising_state().own_address_type);

  uint16_t new_appearance = 0x6789;
  ad.SetAppearance(new_appearance);
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectErrorCallback());
  RunUntilIdle();

  // Should still be using the random address.
  EXPECT_EQ(pw::bluetooth::emboss::LEOwnAddressType::RANDOM,
            test_device()->legacy_advertising_state().own_address_type);
  EXPECT_TRUE(last_status());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
}

TEST_F(LegacyLowEnergyAdvertiserTest, AdvertiseWithSameAddressFails) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(kRandomAddress);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();

  EXPECT_TRUE(last_status());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);

  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
  EXPECT_EQ(pw::bluetooth::emboss::LEOwnAddressType::RANDOM,
            test_device()->legacy_advertising_state().own_address_type);

  uint16_t new_appearance = 0x6789;
  ad.SetAppearance(new_appearance);
  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectErrorCallback());
  RunUntilIdle();
  EXPECT_EQ(pw::bluetooth::emboss::LEOwnAddressType::RANDOM,
            test_device()->legacy_advertising_state().own_address_type);
  EXPECT_TRUE(last_status());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
}

// Tests starting and stopping an advertisement when the TX power is requested.
// Validates the advertising and scan response data are correctly populated with
// the TX power.
TEST_F(LegacyLowEnergyAdvertiserTest, StartAndStopWithTxPower) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/true);
  SetRandomAddress(kRandomAddress);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();
  ASSERT_TRUE(last_status());
  ASSERT_TRUE(last_status()->is_ok());
  AdvertisementId adv_id = last_status()->value();
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);

  // Verify the advertising and scan response data contains the newly populated
  // TX Power Level. See |../testing/fake_controller.cc:1585| for return value.
  ad.SetTxPower(0x9);
  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));

  scan_data.SetTxPower(0x9);
  DynamicByteBuffer expected_scan_rsp(
      scan_data.CalculateBlockSize(/*include_flags=*/false));
  scan_data.WriteBlock(&expected_scan_rsp, std::nullopt);
  EXPECT_TRUE(
      ContainersEqual(test_device()->legacy_advertising_state().scan_rsp_view(),
                      expected_scan_rsp));

  advertiser()->StopAdvertising(adv_id);
  RunUntilIdle();
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
}

// Tests sending a second StartAdvertising command while the first one is
// outstanding, with TX power enabled.
TEST_F(LegacyLowEnergyAdvertiserTest, StartWhileStartingWithTxPower) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  DeviceAddress addr = kRandomAddress;

  const AdvertisingIntervalRange old_interval = kTestInterval;
  AdvertisingOptions options(old_interval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange new_interval(kTestInterval.min() + 1,
                                              kTestInterval.max() - 1);
  AdvertisingOptions new_options(new_interval,
                                 kDefaultNoAdvFlags,
                                 /*extended_pdu=*/false,
                                 /*anonymous=*/false,
                                 /*include_adv_tx_power_level=*/true,
                                 /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(addr);

  std::optional<Result<AdvertisementId>> result_0;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_0 = result; });
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);

  std::optional<Result<AdvertisementId>> result_1;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      new_options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_1 = result; });
  RunUntilIdle();
  ASSERT_TRUE(result_0.has_value());
  EXPECT_TRUE(result_0->is_ok());
  ASSERT_TRUE(result_1.has_value());
  EXPECT_TRUE(result_1->is_error());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(old_interval.max(),
            test_device()->legacy_advertising_state().interval_max);

  // Verify the advertising data contains the newly populated TX Power Level.
  // Since the scan response data is empty, it's power level should not be
  // populated. See |../testing/fake_controller.cc:1585| for return value.
  ad.SetTxPower(0x9);
  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
  EXPECT_TRUE(
      ContainersEqual(test_device()->legacy_advertising_state().scan_rsp_view(),
                      DynamicByteBuffer()));
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StartWhileStartingTxPowerRequestedThenNotRequested) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  DeviceAddress addr = kRandomAddress;

  const AdvertisingIntervalRange old_interval = kTestInterval;
  AdvertisingOptions options(old_interval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange new_interval(kTestInterval.min() + 1,
                                              kTestInterval.max() - 1);
  AdvertisingOptions new_options(new_interval,
                                 kDefaultNoAdvFlags,
                                 /*extended_pdu=*/false,
                                 /*anonymous=*/false,
                                 /*include_adv_tx_power_level=*/false,
                                 /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(addr);

  std::optional<Result<AdvertisementId>> result_0;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_0 = result; });
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);

  std::optional<Result<AdvertisementId>> result_1;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      new_options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_1 = result; });
  RunUntilIdle();
  ASSERT_TRUE(result_0.has_value());
  EXPECT_TRUE(result_0->is_ok());
  ASSERT_TRUE(result_1.has_value());
  EXPECT_TRUE(result_1->is_error());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(old_interval.max(),
            test_device()->legacy_advertising_state().interval_max);

  // Verify the advertising data contains a new TX Power Level.
  ad.SetTxPower(0x9);
  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StartingWhileStartingTxPowerNotRequestedThenRequested) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  DeviceAddress addr = kRandomAddress;

  const AdvertisingIntervalRange old_interval = kTestInterval;
  AdvertisingOptions options(old_interval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange new_interval(kTestInterval.min() + 1,
                                              kTestInterval.max() - 1);
  AdvertisingOptions new_options(new_interval,
                                 kDefaultNoAdvFlags,
                                 /*extended_pdu=*/false,
                                 /*anonymous=*/false,
                                 /*include_adv_tx_power_level=*/true,
                                 /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(addr);

  std::optional<Result<AdvertisementId>> result_0;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_0 = result; });
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);

  std::optional<Result<AdvertisementId>> result_1;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      new_options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_1 = result; });
  RunUntilIdle();
  ASSERT_TRUE(result_0.has_value());
  EXPECT_TRUE(result_0->is_ok());
  ASSERT_TRUE(result_1.has_value());
  EXPECT_TRUE(result_1->is_error());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(old_interval.max(),
            test_device()->legacy_advertising_state().interval_max);

  // Verify the advertising data doesn't contain a new TX Power Level.
  DynamicByteBuffer expected_ad(ad.CalculateBlockSize(/*include_flags=*/true));
  ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
  EXPECT_TRUE(
      ContainersEqual(test_device()->legacy_advertising_state().scan_rsp_view(),
                      DynamicByteBuffer()));
}

// Tests that advertising gets enabled successfully
// if StartAdvertising is called during a TX Power Level read.
TEST_F(LegacyLowEnergyAdvertiserTest, StartWhileTxPowerReadSuccess) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  DeviceAddress addr = kRandomAddress;

  const AdvertisingIntervalRange old_interval = kTestInterval;
  AdvertisingOptions options(old_interval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange new_interval(kTestInterval.min() + 1,
                                              kTestInterval.max() - 1);
  AdvertisingOptions new_options(new_interval,
                                 kDefaultNoAdvFlags,
                                 /*extended_pdu=*/false,
                                 /*anonymous=*/false,
                                 /*include_adv_tx_power_level=*/true,
                                 /*include_scan_rsp_tx_power_level=*/false);

  // Hold off on responding to the first TX Power Level Read command.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/false);
  SetRandomAddress(addr);

  std::optional<Result<AdvertisementId>> result_0;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_0 = result; });
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);

  RunUntilIdle();
  // At this point in time, the first StartAdvertising call is still waiting on
  // the TX Power Level Read response.

  // Queue up the next StartAdvertising call.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/true);
  std::optional<Result<AdvertisementId>> result_1;
  advertiser()->StartAdvertising(
      addr,
      ad,
      scan_data,
      new_options,
      nullptr,
      [&](Result<AdvertisementId> result) { result_1 = result; });

  // Explicitly respond to the first TX Power Level read command.
  test_device()->OnLEReadAdvertisingChannelTxPower();

  RunUntilIdle();
  ASSERT_TRUE(result_0);
  EXPECT_TRUE(result_0->is_ok());
  ASSERT_TRUE(result_1);
  EXPECT_TRUE(result_1->is_error());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(old_interval.max(),
            test_device()->legacy_advertising_state().interval_max);
}

// Tests that advertising does not get enabled if the TX Power read fails when
// requested only for scan response data.
TEST_F(LegacyLowEnergyAdvertiserTest, StartAdvertisingReadScanRspTxPowerFails) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/true);

  // Simulate failure for Read TX Power operation.
  test_device()->SetDefaultResponseStatus(
      pwemb::OpCode::LE_READ_ADVERTISING_CHANNEL_TX_POWER,
      pw::bluetooth::emboss::StatusCode::HARDWARE_FAILURE);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectErrorCallback());
  RunUntilIdle();
  auto status = last_status();
  ASSERT_TRUE(status.has_value());
  ASSERT_TRUE(status->is_error());
  EXPECT_TRUE(status->error_value().is(
      pw::bluetooth::emboss::StatusCode::HARDWARE_FAILURE));
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  EXPECT_FALSE(advertiser()->IsAdvertising());
}

// Tests that advertising does not get enabled if the TX Power read fails.
TEST_F(LegacyLowEnergyAdvertiserTest, StartAdvertisingReadTxPowerFails) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  // Simulate failure for Read TX Power operation.
  test_device()->SetDefaultResponseStatus(
      pwemb::OpCode::LE_READ_ADVERTISING_CHANNEL_TX_POWER,
      pw::bluetooth::emboss::StatusCode::HARDWARE_FAILURE);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectErrorCallback());
  RunUntilIdle();
  auto status = last_status();
  ASSERT_TRUE(status.has_value());
  ASSERT_TRUE(status->is_error());
  EXPECT_TRUE(status->error_value().is(
      pw::bluetooth::emboss::StatusCode::HARDWARE_FAILURE));
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  EXPECT_FALSE(advertiser()->IsAdvertising());
}

// TODO(fsareshwala): This test should really belong in LowEnergyAdvertiser's
// unittest file
// ($dir_pw_bluetooth_sapphire/host/hci/low_energy_advertiser_test.cc)
// because all low energy advertisers should follow this convention. However,
// this requires that all low energy advertisers implement random address
// rotation. Currently, the only other low energy advertiser is the
// ExtendedLowEnergyAdvertiser. For ExtendedLowEnergyAdvertiser, we will
// implement random address rotation in a future project. When that is done, we
// should move this test to the general LowEnergyAdvertiser unit test file.
TEST_F(LegacyLowEnergyAdvertiserTest, AllowsRandomAddressChange) {
  AdvertisingData scan_rsp;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);

  // The random address can be changed while not advertising.
  EXPECT_TRUE(advertiser()->AllowsRandomAddressChange());
  SetRandomAddress(kRandomAddress);

  // The random address cannot be changed while starting to advertise.
  advertiser()->StartAdvertising(kRandomAddress,
                                 GetExampleData(),
                                 scan_rsp,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  EXPECT_FALSE(advertiser()->AllowsRandomAddressChange());

  // The random address cannot be changed while advertising is enabled.
  RunUntilIdle();
  ASSERT_TRUE(last_status());
  ASSERT_TRUE(last_status()->is_ok());
  AdvertisementId adv_id = last_status()->value();
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_FALSE(advertiser()->AllowsRandomAddressChange());

  // The advertiser allows changing the address while advertising is getting
  // stopped.
  advertiser()->StopAdvertising(adv_id);
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_TRUE(advertiser()->AllowsRandomAddressChange());

  RunUntilIdle();
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  EXPECT_TRUE(advertiser()->AllowsRandomAddressChange());
}

TEST_F(LegacyLowEnergyAdvertiserTest, StopWhileStarting) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);

  this->advertiser()->StartAdvertising(kPublicAddress,
                                       ad,
                                       scan_data,
                                       options,
                                       nullptr,
                                       MakeExpectErrorCallback());

  this->advertiser()->StopAdvertising();

  this->RunUntilIdle();
  EXPECT_TRUE(last_status());
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
}

TEST_F(LegacyLowEnergyAdvertiserTest, StopWhileStartingWithId) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);

  this->advertiser()->StartAdvertising(kPublicAddress,
                                       ad,
                                       scan_data,
                                       options,
                                       nullptr,
                                       MakeExpectErrorCallback());

  this->advertiser()->StopAdvertising(AdvertisementId(1));

  this->RunUntilIdle();
  EXPECT_TRUE(last_status());
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
}

TEST_F(LegacyLowEnergyAdvertiserTest, StartAndStopSendsEnableCommandTwiceOnly) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);
  SetRandomAddress(kRandomAddress);

  advertiser()->StartAdvertising(kRandomAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();
  ASSERT_TRUE(last_status());
  ASSERT_TRUE(last_status()->is_ok());
  AdvertisementId adv_id = last_status()->value();
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  std::vector<bool> expected_enables = {true};
  EXPECT_EQ(test_device()->legacy_advertising_state().enable_history,
            expected_enables);

  advertiser()->StopAdvertising(adv_id);
  RunUntilIdle();
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  expected_enables = {true, false};
  EXPECT_EQ(test_device()->legacy_advertising_state().enable_history,
            expected_enables);
}

TEST_F(LegacyLowEnergyAdvertiserTest, DestroyWhileTxPowerReadInFlight) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data = GetExampleData();
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  test_device()->set_tx_power_level_read_response_flag(/*respond=*/false);
  bool cb_called = false;
  advertiser()->StartAdvertising(
      kPublicAddress, ad, scan_data, options, nullptr, [&](auto) {
        cb_called = true;
      });
  RunUntilIdle();

  DestroyAdvertiser();

  // Controller responds to TX power read after advertiser destruction; weak
  // pointer prevents use-after-free and no advertising commands are sent.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/true);
  test_device()->OnLEReadAdvertisingChannelTxPower();
  RunUntilIdle();

  EXPECT_FALSE(cb_called);
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
  EXPECT_TRUE(test_device()->legacy_advertising_state().enable_history.empty());
  EXPECT_EQ(FakeController::ExtendedOperationType::kUnknown,
            test_device()->advertising_procedure());
}

TEST_F(LegacyLowEnergyAdvertiserTest, DestroyInTxPowerReadFailureCallback) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  test_device()->SetDefaultResponseStatus(
      pwemb::OpCode::LE_READ_ADVERTISING_CHANNEL_TX_POWER,
      pw::bluetooth::emboss::StatusCode::HARDWARE_FAILURE);

  std::optional<Result<AdvertisementId>> status;
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 [&](Result<AdvertisementId> result) {
                                   status = result;
                                   DestroyAdvertiser();
                                 });
  RunUntilIdle();

  ASSERT_TRUE(status.has_value());
  EXPECT_TRUE(status->is_error());
  EXPECT_FALSE(advertiser());
}

TEST_F(LegacyLowEnergyAdvertiserTest, StopWhileTxPowerReadInFlight) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  test_device()->set_tx_power_level_read_response_flag(/*respond=*/false);
  bool cb_called = false;
  advertiser()->StartAdvertising(
      kPublicAddress, ad, scan_data, options, nullptr, [&](auto) {
        cb_called = true;
      });
  RunUntilIdle();

  advertiser()->StopAdvertising();
  RunUntilIdle();

  // Controller replies to the canceled TX power read; callback should ignore
  // it cleanly without crashing or starting advertising.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/true);
  test_device()->OnLEReadAdvertisingChannelTxPower();
  RunUntilIdle();

  EXPECT_FALSE(cb_called);
  EXPECT_FALSE(advertiser()->IsAdvertising());
  EXPECT_FALSE(test_device()->legacy_advertising_state().enabled);
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StopThenStartWithTxPowerWhileTxPowerReadInFlight) {
  AdvertisingData first_ad = GetExampleData();
  AdvertisingData second_ad;
  EXPECT_TRUE(second_ad.SetLocalName("second"));
  AdvertisingData scan_data;

  const AdvertisingIntervalRange first_interval = kTestInterval;
  AdvertisingOptions first_options(first_interval,
                                   kDefaultNoAdvFlags,
                                   /*extended_pdu=*/false,
                                   /*anonymous=*/false,
                                   /*include_adv_tx_power_level=*/true,
                                   /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange second_interval(kTestInterval.min() + 1,
                                                 kTestInterval.max() - 1);
  AdvertisingOptions second_options(second_interval,
                                    kDefaultNoAdvFlags,
                                    /*extended_pdu=*/false,
                                    /*anonymous=*/false,
                                    /*include_adv_tx_power_level=*/true,
                                    /*include_scan_rsp_tx_power_level=*/false);

  test_device()->set_tx_power_level_read_response_flag(/*respond=*/false);
  bool first_cb_called = false;
  advertiser()->StartAdvertising(
      kPublicAddress, first_ad, scan_data, first_options, nullptr, [&](auto) {
        first_cb_called = true;
      });
  RunUntilIdle();

  // Cancel the first request while its TX power read is still pending, then
  // immediately start a second request that also asks for TX power. Because
  // CommandChannel serializes commands with the same opcode, the second TX
  // power read remains queued until the first completes.
  advertiser()->StopAdvertising();

  std::optional<Result<AdvertisementId>> second_result;
  advertiser()->StartAdvertising(
      kPublicAddress,
      second_ad,
      scan_data,
      second_options,
      nullptr,
      [&](Result<AdvertisementId> result) { second_result = result; });
  RunUntilIdle();

  // Complete the first (canceled) TX power read; once it completes,
  // CommandChannel dispatches the queued second read and FakeController replies
  // to it. The first callback must ignore the canceled request without crashing
  // or consuming the second request's staged_params_.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/true);
  test_device()->OnLEReadAdvertisingChannelTxPower();
  RunUntilIdle();

  EXPECT_FALSE(first_cb_called);
  ASSERT_TRUE(second_result.has_value());
  EXPECT_TRUE(second_result->is_ok());
  EXPECT_TRUE(advertiser()->IsAdvertising());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(second_interval.min(),
            test_device()->legacy_advertising_state().interval_min);
  EXPECT_EQ(second_interval.max(),
            test_device()->legacy_advertising_state().interval_max);

  second_ad.SetTxPower(0x9);
  DynamicByteBuffer expected_ad(
      second_ad.CalculateBlockSize(/*include_flags=*/true));
  second_ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StopThenStartWithoutTxPowerWhileTxPowerReadInFlight) {
  AdvertisingData first_ad = GetExampleData();
  AdvertisingData second_ad;
  EXPECT_TRUE(second_ad.SetLocalName("second"));
  AdvertisingData scan_data;

  const AdvertisingIntervalRange first_interval = kTestInterval;
  AdvertisingOptions first_options(first_interval,
                                   kDefaultNoAdvFlags,
                                   /*extended_pdu=*/false,
                                   /*anonymous=*/false,
                                   /*include_adv_tx_power_level=*/true,
                                   /*include_scan_rsp_tx_power_level=*/false);
  const AdvertisingIntervalRange second_interval(kTestInterval.min() + 1,
                                                 kTestInterval.max() - 1);
  AdvertisingOptions second_options(second_interval,
                                    kDefaultNoAdvFlags,
                                    /*extended_pdu=*/false,
                                    /*anonymous=*/false,
                                    /*include_adv_tx_power_level=*/false,
                                    /*include_scan_rsp_tx_power_level=*/false);

  test_device()->set_tx_power_level_read_response_flag(/*respond=*/false);
  bool first_cb_called = false;
  advertiser()->StartAdvertising(
      kPublicAddress, first_ad, scan_data, first_options, nullptr, [&](auto) {
        first_cb_called = true;
      });
  RunUntilIdle();

  // Hold the SetAdvertisingParameters response so the second request's
  // SequentialCommandRunner is actively running when the first (canceled)
  // TX power read finishes.
  fit::closure resume_set_params;
  test_device()->pause_responses_for_opcode(
      static_cast<hci_spec::OpCode>(
          pwemb::OpCode::LE_SET_ADVERTISING_PARAMETERS),
      [&resume_set_params](fit::closure resume) {
        resume_set_params = std::move(resume);
      });
  auto clear_pause = fit::defer([this] {
    test_device()->clear_pause_listener_for_opcode(
        static_cast<hci_spec::OpCode>(
            pwemb::OpCode::LE_SET_ADVERTISING_PARAMETERS));
  });

  advertiser()->StopAdvertising();

  std::optional<Result<AdvertisementId>> second_result;
  advertiser()->StartAdvertising(
      kPublicAddress,
      second_ad,
      scan_data,
      second_options,
      nullptr,
      [&](Result<AdvertisementId> result) { second_result = result; });
  RunUntilIdle();
  ASSERT_FALSE(second_result.has_value());

  // Deliver the stale TX power read while the second start is still in flight;
  // it must be ignored without re-entering StartAdvertisingInternal.
  test_device()->set_tx_power_level_read_response_flag(/*respond=*/true);
  test_device()->OnLEReadAdvertisingChannelTxPower();
  RunUntilIdle();

  EXPECT_FALSE(first_cb_called);
  ASSERT_TRUE(resume_set_params);
  resume_set_params();
  RunUntilIdle();

  EXPECT_FALSE(first_cb_called);
  ASSERT_TRUE(second_result.has_value());
  EXPECT_TRUE(second_result->is_ok());
  EXPECT_TRUE(advertiser()->IsAdvertising());
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);
  EXPECT_EQ(second_interval.min(),
            test_device()->legacy_advertising_state().interval_min);
  EXPECT_EQ(second_interval.max(),
            test_device()->legacy_advertising_state().interval_max);

  DynamicByteBuffer expected_ad(
      second_ad.CalculateBlockSize(/*include_flags=*/true));
  second_ad.WriteBlock(&expected_ad, kDefaultNoAdvFlags);
  EXPECT_TRUE(ContainersEqual(
      test_device()->legacy_advertising_state().advertised_view(),
      expected_ad));
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       DestroyInStartAdvertisingWithTxPowerSuccessCallback) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  std::optional<Result<AdvertisementId>> status;
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 [&](Result<AdvertisementId> result) {
                                   status = result;
                                   DestroyAdvertiser();
                                 });
  RunUntilIdle();

  ASSERT_TRUE(status.has_value());
  EXPECT_TRUE(status->is_ok());
  EXPECT_FALSE(advertiser());
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       TxPowerSendCommandFailureReportsErrorAndResetsState) {
  transport()->command_channel()->DeactivateForTesting();

  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  std::optional<Result<AdvertisementId>> status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { status = result; });

  ASSERT_TRUE(status.has_value());
  ASSERT_TRUE(status->is_error());
  EXPECT_EQ(Error(HostError::kFailed), status->error_value());
  EXPECT_FALSE(advertiser()->IsAdvertising());
  EXPECT_TRUE(advertiser()->AllowsRandomAddressChange());
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       DestroyInTxPowerSendCommandFailureCallback) {
  transport()->command_channel()->DeactivateForTesting();

  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  std::optional<Result<AdvertisementId>> status;
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 [&](Result<AdvertisementId> result) {
                                   status = result;
                                   DestroyAdvertiser();
                                 });

  ASSERT_TRUE(status.has_value());
  ASSERT_TRUE(status->is_error());
  EXPECT_EQ(Error(HostError::kFailed), status->error_value());
  EXPECT_FALSE(advertiser());
}

TEST_F(LegacyLowEnergyAdvertiserTest, TxPowerReadErrorDrainsOpQueue) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions plain_options(kTestInterval,
                                   kDefaultNoAdvFlags,
                                   /*extended_pdu=*/false,
                                   /*anonymous=*/false,
                                   /*include_adv_tx_power_level=*/false,
                                   /*include_scan_rsp_tx_power_level=*/false);
  AdvertisingOptions tx_power_options(
      kTestInterval,
      kDefaultNoAdvFlags,
      /*extended_pdu=*/false,
      /*anonymous=*/false,
      /*include_adv_tx_power_level=*/true,
      /*include_scan_rsp_tx_power_level=*/false);

  // Start advertising so a subsequent StopAdvertising occupies hci_cmd_runner.
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 plain_options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();
  auto start_status = last_status();
  ASSERT_TRUE(start_status.has_value());
  ASSERT_TRUE(start_status->is_ok());

  test_device()->SetDefaultResponseStatus(
      pwemb::OpCode::LE_READ_ADVERTISING_CHANNEL_TX_POWER,
      pwemb::StatusCode::HARDWARE_FAILURE);

  // StopAdvertising occupies hci_cmd_runner until RunUntilIdle(), so both
  // StartAdvertising calls below are queued in op_queue_.
  advertiser()->StopAdvertising(start_status->value());

  std::optional<Result<AdvertisementId>> first_queued_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      tx_power_options,
      nullptr,
      [&](Result<AdvertisementId> result) { first_queued_status = result; });

  std::optional<Result<AdvertisementId>> second_queued_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      plain_options,
      nullptr,
      [&](Result<AdvertisementId> result) { second_queued_status = result; });

  RunUntilIdle();

  ASSERT_TRUE(first_queued_status.has_value());
  EXPECT_TRUE(first_queued_status->is_error());
  ASSERT_TRUE(second_queued_status.has_value());
  EXPECT_TRUE(second_queued_status->is_ok());
  EXPECT_TRUE(advertiser()->IsAdvertising());
}

TEST_F(LegacyLowEnergyAdvertiserTest, TxPowerSendCommandFailureDrainsOpQueue) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions plain_options(kTestInterval,
                                   kDefaultNoAdvFlags,
                                   /*extended_pdu=*/false,
                                   /*anonymous=*/false,
                                   /*include_adv_tx_power_level=*/false,
                                   /*include_scan_rsp_tx_power_level=*/false);
  AdvertisingOptions tx_power_options(
      kTestInterval,
      kDefaultNoAdvFlags,
      /*extended_pdu=*/false,
      /*anonymous=*/false,
      /*include_adv_tx_power_level=*/true,
      /*include_scan_rsp_tx_power_level=*/false);

  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 plain_options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();
  auto start_status = last_status();
  ASSERT_TRUE(start_status.has_value());
  ASSERT_TRUE(start_status->is_ok());

  // When StopAdvertising completes, deactivate CommandChannel inside its
  // callback so it is inactive right before OnCurrentOperationComplete() pops
  // the queued StartAdvertising operations.
  advertiser()->StopAdvertising(start_status->value(), [&](Result<> result) {
    EXPECT_TRUE(result.is_ok());
    transport()->command_channel()->DeactivateForTesting();
  });

  std::optional<Result<AdvertisementId>> first_queued_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      tx_power_options,
      nullptr,
      [&](Result<AdvertisementId> result) { first_queued_status = result; });

  std::optional<Result<AdvertisementId>> second_queued_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      plain_options,
      nullptr,
      [&](Result<AdvertisementId> result) { second_queued_status = result; });

  RunUntilIdle();

  ASSERT_TRUE(first_queued_status.has_value());
  ASSERT_TRUE(first_queued_status->is_error());
  EXPECT_EQ(Error(HostError::kFailed), first_queued_status->error_value());
  ASSERT_TRUE(second_queued_status.has_value());
  EXPECT_TRUE(second_queued_status->is_error());
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       DestroyInCanceledStartCallbackFromStopById) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);

  std::optional<Result<AdvertisementId>> start_status;
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 [&](Result<AdvertisementId> result) {
                                   start_status = result;
                                   DestroyAdvertiser();
                                 });

  // Cancel the in-flight StartAdvertising by ID before RunUntilIdle().
  advertiser()->StopAdvertising(AdvertisementId(1));

  ASSERT_TRUE(start_status.has_value());
  ASSERT_TRUE(start_status->is_error());
  EXPECT_EQ(Error(HostError::kCanceled), start_status->error_value());
  EXPECT_FALSE(advertiser());
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StopByIdWhileStartingPreservesQueuedStart) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/false,
                             /*include_scan_rsp_tx_power_level=*/false);

  // Start an initial advertisement so a subsequent StopAdvertising occupies
  // hci_cmd_runner() and lets us queue two StartAdvertising calls behind it.
  advertiser()->StartAdvertising(kPublicAddress,
                                 ad,
                                 scan_data,
                                 options,
                                 nullptr,
                                 MakeExpectSuccessCallback());
  RunUntilIdle();
  auto first_status = last_status();
  ASSERT_TRUE(first_status.has_value());
  ASSERT_TRUE(first_status->is_ok());

  fit::closure resume_set_params;
  test_device()->pause_responses_for_opcode(
      hci_spec::kLESetAdvertisingParameters,
      [&](fit::closure resume) { resume_set_params = std::move(resume); });
  auto clear_pause = fit::defer([this] {
    test_device()->clear_pause_listener_for_opcode(
        hci_spec::kLESetAdvertisingParameters);
  });

  advertiser()->StopAdvertising(first_status->value());

  std::optional<Result<AdvertisementId>> second_start_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { second_start_status = result; });

  std::optional<Result<AdvertisementId>> third_start_status;
  advertiser()->StartAdvertising(
      kPublicAddress,
      ad,
      scan_data,
      options,
      nullptr,
      [&](Result<AdvertisementId> result) { third_start_status = result; });

  // Stop #1 completes and pops Start #2 from op_queue_, which pauses on
  // LE_Set_Advertising_Parameters while Start #3 remains queued.
  RunUntilIdle();
  ASSERT_TRUE(resume_set_params);
  EXPECT_FALSE(second_start_status.has_value());
  EXPECT_FALSE(third_start_status.has_value());

  // Cancel Start #2 by ID. Canceling Start #2 pops Start #3 synchronously;
  // StopAdvertising must not clobber Start #3's state afterward.
  std::optional<Result<>> stop_second_status;
  advertiser()->StopAdvertising(AdvertisementId(2), [&](Result<> result) {
    stop_second_status = result;
  });

  ASSERT_TRUE(second_start_status.has_value());
  ASSERT_TRUE(second_start_status->is_error());
  EXPECT_EQ(Error(HostError::kCanceled), second_start_status->error_value());
  ASSERT_TRUE(stop_second_status.has_value());
  EXPECT_TRUE(stop_second_status->is_error());
  EXPECT_FALSE(advertiser()->AllowsRandomAddressChange());

  clear_pause.call();
  std::exchange(resume_set_params, nullptr)();
  RunUntilIdle();

  ASSERT_TRUE(third_start_status.has_value());
  ASSERT_TRUE(third_start_status->is_ok());
  AdvertisementId third_id = third_start_status->value();
  EXPECT_TRUE(advertiser()->IsAdvertising(third_id));
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);

  // Stopping Start #3 by ID succeeds only if active_advertisement_id_ was not
  // cleared after Start #3 began.
  std::optional<Result<>> stop_third_status;
  advertiser()->StopAdvertising(
      third_id, [&](Result<> result) { stop_third_status = result; });
  RunUntilIdle();
  ASSERT_TRUE(stop_third_status.has_value());
  EXPECT_TRUE(stop_third_status->is_ok());
  EXPECT_FALSE(advertiser()->IsAdvertising());
}

TEST_F(LegacyLowEnergyAdvertiserTest,
       StartInSynchronousStopCallbackPreservesState) {
  AdvertisingData ad = GetExampleData();
  AdvertisingData scan_data;
  AdvertisingOptions options(kTestInterval,
                             kDefaultNoAdvFlags,
                             /*extended_pdu=*/false,
                             /*anonymous=*/false,
                             /*include_adv_tx_power_level=*/true,
                             /*include_scan_rsp_tx_power_level=*/false);

  std::optional<Result<>> stop_status;
  std::optional<Result<AdvertisementId>> start_status;
  // When idle, StopAdvertising invokes result_cb synchronously. Starting a new
  // advertisement inside that callback must not have its starting_,
  // staged_params_, or active_advertisement_id_ clobbered on return.
  advertiser()->StopAdvertising([&](Result<> result) {
    stop_status = result;
    advertiser()->StartAdvertising(kPublicAddress,
                                   ad,
                                   scan_data,
                                   options,
                                   nullptr,
                                   [&](Result<AdvertisementId> start_result) {
                                     start_status = start_result;
                                   });
  });

  ASSERT_TRUE(stop_status.has_value());
  EXPECT_TRUE(stop_status->is_ok());
  EXPECT_FALSE(advertiser()->AllowsRandomAddressChange());

  RunUntilIdle();
  ASSERT_TRUE(start_status.has_value());
  ASSERT_TRUE(start_status->is_ok());
  AdvertisementId adv_id = start_status->value();
  EXPECT_TRUE(advertiser()->IsAdvertising(adv_id));
  EXPECT_TRUE(test_device()->legacy_advertising_state().enabled);

  std::optional<Result<>> stop_new_status;
  advertiser()->StopAdvertising(
      adv_id, [&](Result<> result) { stop_new_status = result; });
  RunUntilIdle();
  ASSERT_TRUE(stop_new_status.has_value());
  EXPECT_TRUE(stop_new_status->is_ok());
  EXPECT_FALSE(advertiser()->IsAdvertising());
}

}  // namespace
}  // namespace hci
}  // namespace bt

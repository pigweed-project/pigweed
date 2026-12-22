// Copyright 2026 The Pigweed Authors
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

#include "pw_bluetooth_sapphire/internal/host/hci/fake_local_address_delegate.h"

#include <pw_async/fake_dispatcher_fixture.h>

#include "pw_unit_test/framework.h"

namespace bt::hci {
namespace {

const DeviceAddress kPublicAddress(DeviceAddress::Type::kLEPublic,
                                   {0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
const DeviceAddress kRandomAddress1(DeviceAddress::Type::kLERandom,
                                    {0x11, 0x22, 0x33, 0x44, 0x55, 0x66});
const DeviceAddress kRandomAddress2(DeviceAddress::Type::kLERandom,
                                    {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF});

class FakeLocalAddressDelegateTest
    : public pw::async::test::FakeDispatcherFixture {
 public:
  void SetUp() override {
    delegate_.set_identity_address(kPublicAddress);
    delegate_.set_local_address(kRandomAddress1);
  }

 protected:
  FakeLocalAddressDelegate& delegate() { return delegate_; }

 private:
  FakeLocalAddressDelegate delegate_{dispatcher()};
};

TEST_F(FakeLocalAddressDelegateTest, CurrentLocalAddressWithPrivacyDisabled) {
  EXPECT_EQ(kPublicAddress, delegate().CurrentLocalAddress(std::nullopt));
  EXPECT_EQ(kPublicAddress,
            delegate().CurrentLocalAddress(DeviceAddress::Type::kLEPublic));
  EXPECT_EQ(std::nullopt,
            delegate().CurrentLocalAddress(DeviceAddress::Type::kLERandom));

  delegate().set_stalled(true);
  EXPECT_EQ(std::nullopt, delegate().CurrentLocalAddress(std::nullopt));
}

TEST_F(FakeLocalAddressDelegateTest,
       CurrentLocalAddressRequiresRefreshAfterEnablePrivacy) {
  DeviceAddress prior_random = kRandomAddress1;
  delegate().UpdateRandomAddress(prior_random);

  delegate().EnablePrivacy(true);
  EXPECT_EQ(std::nullopt, delegate().CurrentLocalAddress(std::nullopt));
  EXPECT_EQ(std::nullopt,
            delegate().CurrentLocalAddress(DeviceAddress::Type::kLERandom));
  EXPECT_EQ(kPublicAddress,
            delegate().CurrentLocalAddress(DeviceAddress::Type::kLEPublic));

  // Requesting the public address must not mark the random address as active.
  std::optional<DeviceAddress> resolved;
  delegate().EnsureLocalAddress(
      DeviceAddress::Type::kLEPublic,
      [&](fit::result<HostError, const DeviceAddress> result) {
        ASSERT_TRUE(result.is_ok());
        resolved = result.value();
      });
  EXPECT_EQ(kPublicAddress, resolved);
  EXPECT_EQ(std::nullopt, delegate().CurrentLocalAddress(std::nullopt));

  // Refreshing the random address activates CurrentLocalAddress().
  resolved.reset();
  delegate().EnsureLocalAddress(
      std::nullopt, [&](fit::result<HostError, const DeviceAddress> result) {
        ASSERT_TRUE(result.is_ok());
        resolved = result.value();
      });
  EXPECT_EQ(kRandomAddress1, resolved);
  EXPECT_EQ(kRandomAddress1, delegate().CurrentLocalAddress(std::nullopt));
  EXPECT_EQ(kRandomAddress1,
            delegate().CurrentLocalAddress(DeviceAddress::Type::kLERandom));

  // Redundant EnablePrivacy(true) keeps the active random address.
  delegate().EnablePrivacy(true);
  EXPECT_EQ(kRandomAddress1, delegate().CurrentLocalAddress(std::nullopt));

  // Updating local_address_ makes the active random address stale until
  // refreshed again.
  delegate().set_local_address(kRandomAddress2);
  EXPECT_EQ(std::nullopt, delegate().CurrentLocalAddress(std::nullopt));
}

TEST_F(FakeLocalAddressDelegateTest,
       CurrentLocalAddressPendingWhileAsyncEnsureInFlight) {
  delegate().EnablePrivacy(true);
  delegate().set_async(true);

  std::optional<DeviceAddress> resolved;
  delegate().EnsureLocalAddress(
      std::nullopt, [&](fit::result<HostError, const DeviceAddress> result) {
        ASSERT_TRUE(result.is_ok());
        resolved = result.value();
      });

  EXPECT_FALSE(resolved.has_value());
  EXPECT_EQ(std::nullopt, delegate().CurrentLocalAddress(std::nullopt));

  RunUntilIdle();
  EXPECT_EQ(kRandomAddress1, resolved);
  EXPECT_EQ(kRandomAddress1, delegate().CurrentLocalAddress(std::nullopt));
}

}  // namespace
}  // namespace bt::hci

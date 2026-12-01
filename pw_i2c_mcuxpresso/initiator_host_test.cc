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

// Host unit tests for McuxpressoInitiator against a scripted MCUXpresso SDK
// mock.

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "fsl_clock.h"
#include "fsl_i2c.h"
#include "mocks.h"
#include "pw_chrono/system_clock.h"
#include "pw_clock_tree/clock_tree.h"
#include "pw_i2c/address.h"
#include "pw_i2c_mcuxpresso/initiator.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

namespace pw::i2c {
namespace {

using test::Completion;

constexpr Address kAddress = Address::SevenBit<0x36>();
constexpr std::array<std::byte, 1> kRegister{std::byte{0x21}};
constexpr std::array<std::byte, 2> kData{std::byte{0xA5}, std::byte{0x5A}};

constexpr chrono::SystemClock::duration kShortTimeout =
    chrono::SystemClock::for_at_least(std::chrono::milliseconds(25));
constexpr chrono::SystemClock::duration kLongTimeout =
    chrono::SystemClock::for_at_least(std::chrono::seconds(10));

constexpr McuxpressoInitiator::Config kConfig = {
    .flexcomm_address = I2C11_BASE,
    .clock_name = kCLOCK_Flexcomm11Clk,
    .baud_rate_bps = 400000,
};

// Notifies the SDK mock whenever the driver enables or disables the Flexcomm
// peripheral clock so the mock can catch unclocked register or IRQ activity.
class MockClock final : public clock_tree::ClockSourceNonBlocking {
 private:
  Status DoEnable() override {
    test::SdkMock().SetClockEnabled(true);
    return OkStatus();
  }

  Status DoDisable() override {
    test::SdkMock().SetClockEnabled(false);
    return OkStatus();
  }
};

class InitiatorHostTest : public ::testing::Test {
 protected:
  void SetUp() override { Init(kConfig); }

  void Init(const McuxpressoInitiator::Config& config) {
    if (initiator_.has_value()) {
      initiator_.reset();
      EXPECT_FALSE(sdk_.clock_violation());
    }
    sdk_.Reset();
    initiator_.emplace(config, clock_);
    initiator_->Enable();
  }

  // Every test verifies that destruction deinits the peripheral, balances the
  // clock tree, never turns off the clock with transfer interrupts enabled, and
  // consumes every scripted transfer plan.
  void TearDown() override {
    initiator_.reset();
    EXPECT_FALSE(sdk_.clock_violation());
    EXPECT_FALSE(sdk_.controller_enabled());
    EXPECT_EQ(clock_.ref_count(), 0u);
    EXPECT_EQ(sdk_.remaining_plans(), 0u);
  }

  test::MockI2cSdk& sdk_ = test::SdkMock();
  MockClock clock_;
  std::optional<McuxpressoInitiator> initiator_;
  std::array<std::byte, 2> rx_{};
};

// Baseline single-message read copies data and uses default START+STOP framing.
TEST_F(InitiatorHostTest, ReadReturnsData) {
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_flags(0),
            static_cast<uint32_t>(kI2C_TransferDefaultFlag));
}

// Baseline 2-message register read holds the bus with NoStop on the write,
// then sends RepeatedStart and releases the bus with STOP on the read.
TEST_F(InitiatorHostTest, RegisterReadReturnsDataAndReleasesBus) {
  sdk_.ExpectTransfer({});
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(
      initiator_->WriteReadFor(kAddress, kRegister, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_flags(0),
            static_cast<uint32_t>(kI2C_TransferNoStopFlag));
  EXPECT_EQ(sdk_.transfer_flags(1),
            static_cast<uint32_t>(kI2C_TransferRepeatedStartFlag));
  EXPECT_FALSE(sdk_.bus_held());
}

// A newly constructed or disabled initiator rejects transfers without touching
// the bus; also exercises the clockless single-argument constructor overload.
TEST_F(InitiatorHostTest, DisabledInitiatorRejectsTransfer) {
  initiator_.reset();
  sdk_.Reset();
  sdk_.SetClockEnabled(true);

  McuxpressoInitiator unclocked{kConfig};
  EXPECT_EQ(unclocked.ReadFor(kAddress, rx_, kLongTimeout),
            Status::FailedPrecondition());

  unclocked.Enable();
  unclocked.Disable();
  EXPECT_EQ(unclocked.ReadFor(kAddress, rx_, kLongTimeout),
            Status::FailedPrecondition());
}

// If the deadline already expired before message 0 starts (for example while
// waiting on mutex_), bail out without starting a transfer or touching the bus.
TEST_F(InitiatorHostTest, ExpiredDeadlineBeforeFirstMessageDoesNotTouchBus) {
  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, -kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.transfer_count(), 0u);
  EXPECT_EQ(sdk_.abort_count(), 0u);
  EXPECT_FALSE(sdk_.bus_held());
}

// On software wait timeout, abort the in-flight transfer without restarting
// the interface.
TEST_F(InitiatorHostTest, TimeoutAbortsTransfer) {
  sdk_.ExpectTransfer({.completion = Completion::kNever});

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.abort_count(), 1u);
  EXPECT_EQ(sdk_.init_count(), 1u);
}

// Retry on arbitration loss while time remains.
TEST_F(InitiatorHostTest, ArbitrationLossRetriesUntilSuccess) {
  sdk_.ExpectTransfer({.status = kStatus_I2C_ArbitrationLost});
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
}

}  // namespace
}  // namespace pw::i2c

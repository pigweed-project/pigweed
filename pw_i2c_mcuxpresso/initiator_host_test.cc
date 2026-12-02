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
// mock, exercising timeout, interrupt-masking, and multi-message STOP paths.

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
#include "pw_i2c/message.h"
#include "pw_i2c_mcuxpresso/initiator.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

namespace pw::i2c {
namespace {

using test::Completion;
using test::StopOutcome;

constexpr Address kAddress = Address::SevenBit<0x36>();
constexpr std::array<std::byte, 1> kRegister{std::byte{0x21}};
constexpr std::array<std::byte, 2> kTwoByteRegister{std::byte{0x12},
                                                    std::byte{0x34}};
// Exceeds the 4-byte SDK subaddress field, so WriteReadFor runs as two separate
// SDK transfers (write with NoStop, then read with RepeatedStart).
constexpr std::array<std::byte, 5> kLongWrite{std::byte{0x01},
                                              std::byte{0x02},
                                              std::byte{0x03},
                                              std::byte{0x04},
                                              std::byte{0x05}};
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

constexpr McuxpressoInitiator::Config kAutoRestartConfig = {
    .flexcomm_address = I2C11_BASE,
    .clock_name = kCLOCK_Flexcomm11Clk,
    .baud_rate_bps = 400000,
    .auto_restart_interface = true,
};

constexpr McuxpressoInitiator::Config kHardwareTimeoutConfig = {
    .flexcomm_address = I2C11_BASE,
    .clock_name = kCLOCK_Flexcomm11Clk,
    .baud_rate_bps = 400000,
    .use_hardware_timeouts = true,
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

  // Runs a 2-transfer WriteReadFor (using a 5-byte write so it is not coalesced
  // into `subaddress`) where message 0 (sent with NoStop) sleeps past
  // `deadline` inside try_acquire_until() and then completes right before
  // interrupts are masked. Message 0 therefore succeeds with the bus still
  // held, and the loop sees an expired deadline before starting message 1.
  Status ExpireDeadlineBetweenWriteAndRead() {
    sdk_.ExpectTransfer({.completion = Completion::kJustAfterWaitTimeout});
    return initiator_->WriteReadFor(kAddress, kLongWrite, rx_, kShortTimeout);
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

// A 1-to-4 byte register-address write followed by a read to the same target
// packs the address MSB-first into `subaddress` and runs as a single SDK
// transfer that releases the bus with STOP.
TEST_F(InitiatorHostTest, RegisterReadReturnsDataAndReleasesBus) {
  sdk_.ExpectTransfer({.read_data = kData});
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(
      initiator_->WriteReadFor(kAddress, kRegister, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_count(), 1u);
  EXPECT_EQ(sdk_.transfer_flags(0),
            static_cast<uint32_t>(kI2C_TransferDefaultFlag));
  EXPECT_EQ(sdk_.transfer_subaddress(0), 0x21u);
  EXPECT_EQ(sdk_.transfer_subaddress_size(0), 1u);
  EXPECT_FALSE(sdk_.bus_held());

  rx_ = {};
  PW_TEST_EXPECT_OK(
      initiator_->WriteReadFor(kAddress, kTwoByteRegister, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_count(), 2u);
  EXPECT_EQ(sdk_.transfer_flags(1),
            static_cast<uint32_t>(kI2C_TransferDefaultFlag));
  EXPECT_EQ(sdk_.transfer_subaddress(1), 0x1234u);
  EXPECT_EQ(sdk_.transfer_subaddress_size(1), 2u);
  EXPECT_FALSE(sdk_.bus_held());
}

// A write larger than 4 bytes cannot fit in `subaddress`, so WriteReadFor sends
// two SDK transfers: NoStop on the write, then RepeatedStart + STOP on the
// read.
TEST_F(InitiatorHostTest, UncombinedWriteReadUsesNoStopAndRepeatedStart) {
  sdk_.ExpectTransfer({});
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(
      initiator_->WriteReadFor(kAddress, kLongWrite, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_count(), 2u);
  EXPECT_EQ(sdk_.transfer_flags(0),
            static_cast<uint32_t>(kI2C_TransferNoStopFlag));
  EXPECT_EQ(sdk_.transfer_subaddress_size(0), 0u);
  EXPECT_EQ(sdk_.transfer_flags(1),
            static_cast<uint32_t>(kI2C_TransferRepeatedStartFlag));
  EXPECT_EQ(sdk_.transfer_subaddress_size(1), 0u);
  EXPECT_FALSE(sdk_.bus_held());
}

// When a coalesced register read is followed by another message in the same
// sequence, the coalesced transfer sets NoStop, the trailing message uses
// RepeatedStart, and a deadline expiring after the coalesced pair still polls a
// STOP to release the bus.
TEST_F(InitiatorHostTest,
       CoalescedPrefixInMultiMessageSequencePreservesFramingAndStopOnTimeout) {
  const std::array<Message, 3> messages = {
      Message::WriteMessage(kAddress, kRegister),
      Message::ReadMessage(kAddress, rx_),
      Message::WriteMessage(kAddress, kData),
  };

  sdk_.ExpectTransfer({.read_data = kData});
  sdk_.ExpectTransfer({});
  PW_TEST_EXPECT_OK(initiator_->TransferFor(messages, kLongTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.transfer_count(), 2u);
  EXPECT_EQ(sdk_.transfer_flags(0),
            static_cast<uint32_t>(kI2C_TransferNoStopFlag));
  EXPECT_EQ(sdk_.transfer_subaddress(0), 0x21u);
  EXPECT_EQ(sdk_.transfer_subaddress_size(0), 1u);
  EXPECT_EQ(sdk_.transfer_flags(1),
            static_cast<uint32_t>(kI2C_TransferRepeatedStartFlag));
  EXPECT_EQ(sdk_.transfer_subaddress_size(1), 0u);
  EXPECT_FALSE(sdk_.bus_held());

  Init(kConfig);
  sdk_.ExpectTransfer(
      {.completion = Completion::kJustAfterWaitTimeout, .read_data = kData});
  EXPECT_EQ(initiator_->TransferFor(messages, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.transfer_count(), 1u);
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_GE(sdk_.stop_poll_count(), 3u);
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
  EXPECT_EQ(sdk_.stop_count(), 0u);
  EXPECT_FALSE(sdk_.bus_held());
}

// On software wait timeout, mask transfer interrupts before releasing the clock
// and abort the in-flight transfer without restarting the interface.
TEST_F(InitiatorHostTest, TimeoutAbortsTransfer) {
  sdk_.ExpectTransfer({.completion = Completion::kNever});

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.abort_count(), 1u);
  EXPECT_EQ(sdk_.init_count(), 1u);
}

// If the transfer finishes in the window between try_acquire_until() expiring
// and interrupts being masked, report its payload without aborting.
TEST_F(InitiatorHostTest, CompletionJustAfterWaitTimeoutIsReported) {
  sdk_.ExpectTransfer(
      {.completion = Completion::kJustAfterWaitTimeout, .read_data = kData});

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.abort_count(), 0u);
}

// A bus error (NACK) arriving in that same post-timeout window reports the real
// HAL error (UNAVAILABLE) and does not trigger an auto_restart_interface reset.
TEST_F(InitiatorHostTest, ErrorJustAfterWaitTimeoutIsReportedWithoutRestart) {
  Init(kAutoRestartConfig);
  sdk_.ExpectTransfer({.completion = Completion::kJustAfterWaitTimeout,
                       .status = kStatus_I2C_Addr_Nak});

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::Unavailable());
  EXPECT_EQ(sdk_.abort_count(), 0u);
  EXPECT_EQ(sdk_.init_count(), 1u);
}

// With auto_restart_interface, mask interrupts before the per-transfer clock
// guard gates off the clock, skip TransferAbort, and reset the peripheral.
TEST_F(InitiatorHostTest, AutoRestartTimeoutMasksInterruptsAndRestarts) {
  Init(kAutoRestartConfig);
  sdk_.ExpectTransfer({.completion = Completion::kNever});
  sdk_.ExpectTransfer({.read_data = kData});

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.abort_count(), 0u);
  EXPECT_EQ(sdk_.init_count(), 2u);

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);
  EXPECT_EQ(sdk_.init_count(), 2u);
}

// If the SDK's bounded abort gives up (for example while SCL is stretched),
// reset the peripheral so it is not left mid-transfer on the next call.
TEST_F(InitiatorHostTest, FailedAbortRestartsInterface) {
  sdk_.ExpectTransfer({.completion = Completion::kNever});
  sdk_.ExpectTransfer({.read_data = kData});
  sdk_.FailNextAbort();

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.init_count(), 2u);

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);
}

// When message 0 completes with NoStop after the deadline has passed, send a
// polled STOP with interrupts masked (without invoking the ISR or leaving a
// completion signal behind) so the shared bus is not left held open.
TEST_F(InitiatorHostTest, DeadlineBetweenMessagesSendsStop) {
  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_GE(sdk_.stop_poll_count(), 3u);
  EXPECT_EQ(sdk_.transfer_count(), 1u);
  EXPECT_EQ(sdk_.abort_count(), 0u);
  EXPECT_FALSE(sdk_.bus_held());
  EXPECT_EQ(sdk_.init_count(), 1u);

  // Polling STOP never posts a completion signal, so a subsequent hanging
  // transfer still waits for its full timeout and aborts normally.
  sdk_.ExpectTransfer({.completion = Completion::kNever});
  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.abort_count(), 1u);
}

// With auto_restart_interface, still transmit a polled STOP on mid-sequence
// deadline expiry before DoTransferFor() resets the peripheral, because
// clearing MSTEN alone does not put a STOP on the wire.
TEST_F(InitiatorHostTest, AutoRestartDeadlineBetweenMessagesSendsStop) {
  Init(kAutoRestartConfig);

  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_GE(sdk_.stop_poll_count(), 3u);
  EXPECT_EQ(sdk_.abort_count(), 0u);
  EXPECT_FALSE(sdk_.bus_held());
  EXPECT_EQ(sdk_.init_count(), 2u);
}

// If issuing STOP times out on a mid-sequence deadline expiry, reset the
// interface once (avoiding a double reset under auto_restart_interface) so
// subsequent transfers recover.
TEST_F(InitiatorHostTest, FailedStopBetweenMessagesRestartsInterface) {
  sdk_.SetNextStopOutcome(StopOutcome::kFailStop);

  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_EQ(sdk_.init_count(), 2u);

  sdk_.ExpectTransfer({.read_data = kData});
  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);

  Init(kAutoRestartConfig);
  sdk_.SetNextStopOutcome(StopOutcome::kFailStop);
  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_EQ(sdk_.init_count(), 2u);
}

// If issuing STOP succeeds but polling status flags hits its timeout bound or
// sees a bus error flag, fall back to resetting the interface.
TEST_F(InitiatorHostTest, StuckStopPollBetweenMessagesRestartsInterface) {
  sdk_.SetNextStopOutcome(StopOutcome::kPollTimeout);

  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 1u);
  EXPECT_GE(sdk_.stop_poll_count(), 1u);
  EXPECT_EQ(sdk_.init_count(), 2u);

  sdk_.ExpectTransfer({.read_data = kData});
  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);

  sdk_.SetNextStopOutcome(StopOutcome::kPollError);

  EXPECT_EQ(ExpireDeadlineBetweenWriteAndRead(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.stop_count(), 2u);
  EXPECT_EQ(sdk_.init_count(), 3u);

  sdk_.ExpectTransfer({.read_data = kData});
  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kShortTimeout));
  EXPECT_EQ(rx_, kData);
}

// With use_hardware_timeouts, clamp sub-millisecond and long deadlines into the
// SDK's valid [1, 255] ms range, map hardware timeout statuses, and reset the
// stuck controller once per timeout whether auto_restart_interface is off or
// on.
TEST_F(InitiatorHostTest, HardwareTimeoutClampsDeadlineAndResetsController) {
  Init(kHardwareTimeoutConfig);
  sdk_.ExpectTransfer({.status = kStatus_I2C_EventTimeout});
  sdk_.ExpectTransfer({.status = kStatus_I2C_SclLowTimeout});
  sdk_.ExpectTransfer({.read_data = kData});

  EXPECT_EQ(initiator_->ReadFor(kAddress,
                                rx_,
                                chrono::SystemClock::for_at_least(
                                    std::chrono::microseconds(900))),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.last_timeout_ms(), 1u);
  EXPECT_EQ(sdk_.init_count(), 2u);

  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kLongTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.last_timeout_ms(), 255u);
  EXPECT_EQ(sdk_.init_count(), 3u);

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);

  McuxpressoInitiator::Config both_config = kHardwareTimeoutConfig;
  both_config.auto_restart_interface = true;
  Init(both_config);
  sdk_.ExpectTransfer({.status = kStatus_I2C_EventTimeout});
  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.init_count(), 2u);
}

// Retry on arbitration loss while time remains.
TEST_F(InitiatorHostTest, ArbitrationLossRetriesUntilSuccess) {
  sdk_.ExpectTransfer({.status = kStatus_I2C_ArbitrationLost});
  sdk_.ExpectTransfer({.read_data = kData});

  PW_TEST_EXPECT_OK(initiator_->ReadFor(kAddress, rx_, kLongTimeout));
  EXPECT_EQ(rx_, kData);
}

// Stop retrying on arbitration loss once the deadline has passed.
TEST_F(InitiatorHostTest, ArbitrationLossStopsRetryingAfterDeadline) {
  sdk_.ExpectTransfer({.completion = Completion::kJustAfterWaitTimeout,
                       .status = kStatus_I2C_ArbitrationLost});
  EXPECT_EQ(initiator_->ReadFor(kAddress, rx_, kShortTimeout),
            Status::DeadlineExceeded());
}

}  // namespace
}  // namespace pw::i2c

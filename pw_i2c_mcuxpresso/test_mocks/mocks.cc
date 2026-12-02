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

#include "mocks.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <vector>

#include "fsl_clock.h"
#include "pw_assert/check.h"

namespace pw::i2c::test {
namespace {

constexpr uint8_t kHandleIdle = 0;
constexpr uint8_t kHandleBusy = 1;

// inclusive-language: disable
constexpr uint32_t kTransferInterrupts = kI2C_MasterAllInterruptEnable |
                                         kI2C_EventTimeoutInterruptEnable |
                                         kI2C_SclTimeoutInterruptEnable;

struct SdkState {
  bool clock_enabled = false;
  bool clock_violation = false;
  bool controller_enabled = false;
  uint32_t enabled_interrupts = 0;
  bool bus_held = false;
  bool controller_stuck = false;
  bool fail_next_abort = false;
  bool pending_late_completion = false;
  StopOutcome next_stop_outcome = StopOutcome::kComplete;
  StopOutcome active_stop_outcome = StopOutcome::kComplete;
  uint32_t stop_polls_remaining = 0;

  uint32_t init_count = 0;
  uint32_t abort_count = 0;
  uint32_t stop_count = 0;
  uint32_t stop_poll_count = 0;
  uint32_t transfer_count = 0;
  uint8_t last_timeout_ms = 0;

  std::deque<TransferPlan> plans;
  std::vector<i2c_master_transfer_t> transfers;

  I2C_Type* base = nullptr;
  i2c_master_handle_t* handle = nullptr;
  i2c_master_transfer_t active_transfer{};
  TransferPlan active_plan{};

  void TouchPeripheral() {
    if (!clock_enabled) {
      clock_violation = true;
    }
  }

  void CompleteTransfer(bool allow_latched_irq = false) {
    if (!allow_latched_irq) {
      PW_CHECK_UINT_NE(enabled_interrupts, 0u);
    }

    if (active_plan.status == kStatus_Success &&
        active_transfer.direction == kI2C_Read &&
        active_transfer.data != nullptr) {
      const size_t copy_size =
          std::min(active_transfer.dataSize, active_plan.read_data.size());
      if (copy_size > 0) {
        std::memcpy(
            active_transfer.data, active_plan.read_data.data(), copy_size);
      }
    }
    handle->transferCount = static_cast<uint32_t>(
        active_plan.status == kStatus_Success ? active_transfer.dataSize
                                              : active_plan.read_data.size());
    handle->state = kHandleIdle;
    if (active_plan.status == kStatus_I2C_EventTimeout ||
        active_plan.status == kStatus_I2C_SclLowTimeout) {
      // Without FSL_FEATURE_I2C_TIMEOUT_RECOVERY (such as on RT595), hardware
      // timeout interrupts leave the controller mid-transfer.
      controller_stuck = true;
      bus_held = true;
    } else {
      bus_held = active_plan.status == kStatus_Success &&
                 (active_transfer.flags & kI2C_TransferNoStopFlag) != 0;
    }
    // The SDK interrupt handler masks transfer interrupts before calling back.
    enabled_interrupts = 0;
    handle->completionCallback(
        base, handle, active_plan.status, handle->userData);
  }
};
// inclusive-language: enable

SdkState g_sdk;

}  // namespace

MockI2cSdk& SdkMock() {
  static MockI2cSdk instance;
  return instance;
}

void MockI2cSdk::Reset() { g_sdk = SdkState{}; }

void MockI2cSdk::SetClockEnabled(bool enabled) {
  if (!enabled) {
    if (g_sdk.pending_late_completion) {
      // Clock turned off before a peripheral readback flushed INTENCLR.
      g_sdk.clock_violation = true;
      g_sdk.pending_late_completion = false;
      g_sdk.CompleteTransfer(/*allow_latched_irq=*/true);
    }
    if (g_sdk.enabled_interrupts != 0) {
      g_sdk.clock_violation = true;
    }
  }
  g_sdk.clock_enabled = enabled;
}

void MockI2cSdk::ExpectTransfer(const TransferPlan& plan) {
  g_sdk.plans.push_back(plan);
}

void MockI2cSdk::FailNextAbort() { g_sdk.fail_next_abort = true; }

void MockI2cSdk::SetNextStopOutcome(StopOutcome outcome) {
  g_sdk.next_stop_outcome = outcome;
}

uint32_t MockI2cSdk::init_count() const { return g_sdk.init_count; }
uint32_t MockI2cSdk::abort_count() const { return g_sdk.abort_count; }
uint32_t MockI2cSdk::stop_count() const { return g_sdk.stop_count; }
uint32_t MockI2cSdk::stop_poll_count() const { return g_sdk.stop_poll_count; }
uint32_t MockI2cSdk::transfer_count() const { return g_sdk.transfer_count; }
size_t MockI2cSdk::remaining_plans() const { return g_sdk.plans.size(); }
uint8_t MockI2cSdk::last_timeout_ms() const { return g_sdk.last_timeout_ms; }
uint32_t MockI2cSdk::transfer_flags(size_t index) const {
  return g_sdk.transfers.at(index).flags;
}
uint32_t MockI2cSdk::transfer_subaddress(size_t index) const {
  return g_sdk.transfers.at(index).subaddress;
}
size_t MockI2cSdk::transfer_subaddress_size(size_t index) const {
  return g_sdk.transfers.at(index).subaddressSize;
}
bool MockI2cSdk::controller_enabled() const { return g_sdk.controller_enabled; }
bool MockI2cSdk::bus_held() const { return g_sdk.bus_held; }
bool MockI2cSdk::clock_violation() const { return g_sdk.clock_violation; }

}  // namespace pw::i2c::test

extern "C" {

using pw::i2c::test::Completion;
using pw::i2c::test::g_sdk;
using pw::i2c::test::kHandleBusy;
using pw::i2c::test::kHandleIdle;
using pw::i2c::test::kTransferInterrupts;
using pw::i2c::test::StopOutcome;

uint32_t CLOCK_GetFreq(clock_name_t) { return 48000000U; }

// inclusive-language: disable
void I2C_MasterGetDefaultConfig(i2c_master_config_t* master_config) {
  *master_config = i2c_master_config_t{
      .enableMaster = true,
      .baudRate_Bps = 100000U,
      .enableTimeout = false,
      .timeout_Ms = 35U,
  };
}

void I2C_MasterInit(I2C_Type*, const i2c_master_config_t*, uint32_t) {
  g_sdk.TouchPeripheral();
  g_sdk.controller_enabled = true;
  g_sdk.enabled_interrupts = 0;
  // Matches fsl_i2c.c: clearing MSTEN resets the local controller without
  // putting a STOP on the wire, so bus_held is only cleared by a completed
  // STOP or abort.
  g_sdk.controller_stuck = false;
  g_sdk.active_stop_outcome = StopOutcome::kComplete;
  g_sdk.stop_polls_remaining = 0;
  ++g_sdk.init_count;
}

// Matches fsl_i2c.c: I2C_MasterDeinit clears MSTEN without clearing INTENSET.
void I2C_MasterDeinit(I2C_Type*) {
  g_sdk.TouchPeripheral();
  g_sdk.controller_enabled = false;
}

void I2C_DisableInterrupts(I2C_Type*, uint32_t interrupt_mask) {
  g_sdk.TouchPeripheral();
  const bool transfer_in_flight =
      g_sdk.handle != nullptr && g_sdk.handle->state != kHandleIdle;
  if (transfer_in_flight &&
      g_sdk.active_plan.completion == Completion::kJustAfterWaitTimeout) {
    // Model a posted APB INTENCLR store: an interrupt latched just before the
    // write reaches the peripheral is only guaranteed to have run once a
    // peripheral readback flushes the bus bridge.
    g_sdk.pending_late_completion = true;
  }
  g_sdk.enabled_interrupts &= ~interrupt_mask;
}

uint32_t I2C_GetEnabledInterrupts(I2C_Type*) {
  g_sdk.TouchPeripheral();
  if (g_sdk.pending_late_completion) {
    g_sdk.pending_late_completion = false;
    g_sdk.CompleteTransfer(/*allow_latched_irq=*/true);
  }
  return g_sdk.enabled_interrupts;
}

uint32_t I2C_GetStatusFlags(I2C_Type*) {
  g_sdk.TouchPeripheral();
  ++g_sdk.stop_poll_count;
  if (g_sdk.active_stop_outcome == StopOutcome::kPollTimeout) {
    g_sdk.controller_stuck = true;
    return 0u;
  }
  if (g_sdk.active_stop_outcome == StopOutcome::kPollError) {
    g_sdk.controller_stuck = true;
    // Match real hardware: STOP/arb errors also transition the controller to
    // pending + idle, so callers must check error flags before completion.
    return kI2C_MasterStartStopErrorFlag | kI2C_MasterPendingFlag |
           kI2C_MasterIdleFlag;
  }
  if (g_sdk.stop_polls_remaining == 2) {
    --g_sdk.stop_polls_remaining;
    return kI2C_MasterPendingFlag;
  }
  if (g_sdk.stop_polls_remaining == 1) {
    --g_sdk.stop_polls_remaining;
    return kI2C_MasterIdleFlag;
  }
  g_sdk.bus_held = false;
  return kI2C_MasterPendingFlag | kI2C_MasterIdleFlag;
}

status_t I2C_MasterStop(I2C_Type*) {
  g_sdk.TouchPeripheral();
  // Polled STOP must run with transfer interrupts kept masked.
  PW_CHECK_UINT_EQ(g_sdk.enabled_interrupts, 0u);
  ++g_sdk.stop_count;
  const StopOutcome outcome = g_sdk.next_stop_outcome;
  g_sdk.next_stop_outcome = StopOutcome::kComplete;
  if (outcome == StopOutcome::kFailStop) {
    g_sdk.controller_stuck = true;
    return kStatus_I2C_Timeout;
  }
  g_sdk.active_stop_outcome = outcome;
  g_sdk.stop_polls_remaining = 2;
  return kStatus_Success;
}

void I2C_MasterSetTimeoutValue(I2C_Type*,
                               uint8_t timeout_ms,
                               uint32_t src_clock_hz) {
  g_sdk.TouchPeripheral();
  // Matches assert((timeout_Ms != 0U) && (srcClock_Hz != 0U)) in fsl_i2c.c.
  PW_CHECK_UINT_NE(timeout_ms, 0u);
  PW_CHECK_UINT_NE(src_clock_hz, 0u);
  g_sdk.last_timeout_ms = timeout_ms;
}

void I2C_MasterTransferCreateHandle(I2C_Type* base,
                                    i2c_master_handle_t* handle,
                                    i2c_master_transfer_callback_t callback,
                                    void* user_data) {
  g_sdk.TouchPeripheral();
  *handle = i2c_master_handle_t{};
  handle->completionCallback = callback;
  handle->userData = user_data;
  g_sdk.base = base;
  g_sdk.handle = handle;
  g_sdk.enabled_interrupts = 0;
}

status_t I2C_MasterTransferNonBlocking(I2C_Type*,
                                       i2c_master_handle_t* handle,
                                       i2c_master_transfer_t* xfer) {
  g_sdk.TouchPeripheral();
  if (handle->state != kHandleIdle) {
    return kStatus_I2C_Busy;
  }

  PW_CHECK(!g_sdk.plans.empty());
  g_sdk.active_transfer = *xfer;
  g_sdk.active_plan = g_sdk.plans.front();
  g_sdk.plans.pop_front();
  g_sdk.transfers.push_back(*xfer);
  ++g_sdk.transfer_count;
  if (g_sdk.controller_stuck) {
    g_sdk.active_plan.completion = Completion::kNever;
  }
  handle->state = kHandleBusy;
  g_sdk.enabled_interrupts = kTransferInterrupts;

  if (g_sdk.active_plan.completion == Completion::kOnTime) {
    g_sdk.CompleteTransfer();
  }
  return kStatus_Success;
}

status_t I2C_MasterTransferAbort(I2C_Type*, i2c_master_handle_t* handle) {
  g_sdk.TouchPeripheral();
  ++g_sdk.abort_count;
  if (g_sdk.pending_late_completion) {
    g_sdk.pending_late_completion = false;
    g_sdk.CompleteTransfer(/*allow_latched_irq=*/true);
  }
  // With no transfer in flight, the SDK returns without sending a STOP.
  if (handle->state == kHandleIdle) {
    return kStatus_Success;
  }

  g_sdk.enabled_interrupts = 0;
  handle->state = kHandleIdle;
  if (g_sdk.fail_next_abort) {
    g_sdk.fail_next_abort = false;
    g_sdk.controller_stuck = true;
    return kStatus_I2C_Timeout;
  }
  g_sdk.bus_held = false;
  return kStatus_Success;
}
// inclusive-language: enable

}  // extern "C"

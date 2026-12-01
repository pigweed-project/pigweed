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

  uint32_t init_count = 0;
  uint32_t abort_count = 0;
  uint32_t transfer_count = 0;

  std::deque<TransferPlan> plans;
  std::vector<uint32_t> transfer_flags;

  I2C_Type* base = nullptr;
  i2c_master_handle_t* handle = nullptr;
  i2c_master_transfer_t active_transfer{};
  TransferPlan active_plan{};

  void TouchPeripheral() {
    if (!clock_enabled) {
      clock_violation = true;
    }
  }

  void CompleteTransfer() {
    PW_CHECK_UINT_NE(enabled_interrupts, 0u);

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
    bus_held = active_plan.status == kStatus_Success &&
               (active_transfer.flags & kI2C_TransferNoStopFlag) != 0;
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
  if (!enabled && g_sdk.enabled_interrupts != 0) {
    g_sdk.clock_violation = true;
  }
  g_sdk.clock_enabled = enabled;
}

void MockI2cSdk::ExpectTransfer(const TransferPlan& plan) {
  g_sdk.plans.push_back(plan);
}

uint32_t MockI2cSdk::init_count() const { return g_sdk.init_count; }
uint32_t MockI2cSdk::abort_count() const { return g_sdk.abort_count; }
uint32_t MockI2cSdk::transfer_count() const { return g_sdk.transfer_count; }
size_t MockI2cSdk::remaining_plans() const { return g_sdk.plans.size(); }
uint32_t MockI2cSdk::transfer_flags(size_t index) const {
  return g_sdk.transfer_flags.at(index);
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
  g_sdk.bus_held = false;
  ++g_sdk.init_count;
}

// Matches fsl_i2c.c: I2C_MasterDeinit clears MSTEN without clearing INTENSET.
void I2C_MasterDeinit(I2C_Type*) {
  g_sdk.TouchPeripheral();
  g_sdk.controller_enabled = false;
}

void I2C_MasterSetTimeoutValue(I2C_Type*,
                               uint8_t timeout_ms,
                               uint32_t src_clock_hz) {
  g_sdk.TouchPeripheral();
  PW_CHECK_UINT_NE(timeout_ms, 0u);
  PW_CHECK_UINT_NE(src_clock_hz, 0u);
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
  g_sdk.transfer_flags.push_back(xfer->flags);
  ++g_sdk.transfer_count;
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
  if (handle->state == kHandleIdle) {
    return kStatus_Success;
  }

  g_sdk.enabled_interrupts = 0;
  handle->state = kHandleIdle;
  g_sdk.bus_held = false;
  return kStatus_Success;
}
// inclusive-language: enable

}  // extern "C"

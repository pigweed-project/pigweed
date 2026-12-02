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
#pragma once

#include <cstddef>
#include <cstdint>

#include "fsl_i2c.h"
#include "pw_bytes/span.h"

namespace pw::i2c::test {

// When the completion interrupt of a mocked transfer fires.
enum class Completion {
  // Before the call that starts the transfer returns, as for a transfer that
  // finishes within its deadline.
  kOnTime,
  // Right after the software wait times out, before interrupts are masked.
  kJustAfterWaitTimeout,
  // Never (the transfer hangs on the bus).
  kNever,
};

// Outcome of a polled STOP sequence.
enum class StopOutcome {
  // Issuing STOP succeeds and status polling reaches pending + idle.
  kComplete,
  // Issuing STOP times out before the STOP command can be written.
  kFailStop,
  // Issuing STOP succeeds, but status polling stays busy past the poll bound.
  kPollTimeout,
  // Issuing STOP succeeds, then status polling reports a bus error flag.
  kPollError,
};

struct TransferPlan {
  Completion completion = Completion::kOnTime;
  status_t status = kStatus_Success;
  ConstByteSpan read_data{};
};

// Test control interface for the single-threaded MCUXpresso I2C SDK stand-in.
// Completion callbacks fire synchronously from inside SDK calls according to
// each scripted TransferPlan.
class MockI2cSdk {
 public:
  void Reset();
  void SetClockEnabled(bool enabled);
  void ExpectTransfer(const TransferPlan& plan);

  // Makes the next abort of an active transfer return kStatus_I2C_Timeout
  // without sending STOP, matching the SDK when I2C_RETRY_TIMES runs out.
  void FailNextAbort();

  // Controls how the next polled STOP sequence behaves.
  void SetNextStopOutcome(StopOutcome outcome);

  uint32_t init_count() const;
  uint32_t abort_count() const;
  uint32_t stop_count() const;
  uint32_t stop_poll_count() const;
  uint32_t transfer_count() const;
  size_t remaining_plans() const;
  uint8_t last_timeout_ms() const;
  uint32_t transfer_flags(size_t index) const;
  uint32_t transfer_subaddress(size_t index) const;
  size_t transfer_subaddress_size(size_t index) const;

  bool controller_enabled() const;
  bool bus_held() const;
  bool clock_violation() const;
};

MockI2cSdk& SdkMock();

}  // namespace pw::i2c::test

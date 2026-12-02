// Copyright 2022 The Pigweed Authors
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

#define PW_LOG_MODULE_NAME "I2C"

#include "pw_i2c_mcuxpresso/initiator.h"

#include <algorithm>
#include <chrono>
#include <mutex>

#include "fsl_i2c.h"
#include "pw_assert/check.h"
#include "pw_chrono/system_clock.h"
#include "pw_function/scope_guard.h"
#include "pw_i2c_mcuxpresso_private/subaddress.h"
#include "pw_log/log.h"
#include "pw_status/status.h"
#include "pw_status/try.h"

namespace pw::i2c {
namespace {

Status HalStatusToPwStatus(status_t status) {
  switch (status) {
    case kStatus_Success:
      return OkStatus();
    case kStatus_I2C_Nak:
    case kStatus_I2C_Addr_Nak:
      return Status::Unavailable();
    case kStatus_I2C_InvalidParameter:
      return Status::InvalidArgument();
    case kStatus_I2C_EventTimeout:
    case kStatus_I2C_SclLowTimeout:
    case kStatus_I2C_Timeout:
      return Status::DeadlineExceeded();
    case kStatus_I2C_ArbitrationLost:
      return Status::Aborted();
    default:
      return Status::Unknown();
  }
}

// inclusive-language: disable
// Masks all transfer and timeout interrupts on the I2C peripheral and waits for
// the disable to take effect before returning. This guarantees the Flexcomm ISR
// cannot fire after thread mode checks completion or releases the peripheral
// clock.
inline void DisableTransferInterrupts(I2C_Type* base) {
  constexpr uint32_t kTransferInterrupts = kI2C_MasterAllInterruptEnable |
                                           kI2C_EventTimeoutInterruptEnable |
                                           kI2C_SclTimeoutInterruptEnable;
  I2C_DisableInterrupts(base, kTransferInterrupts);
  // Read back from the peripheral so the posted APB write lands before any
  // subsequent barrier or completion check.
  static_cast<void>(I2C_GetEnabledInterrupts(base));
#if defined(__CORTEX_M)
  // On Cortex-M, __DSB() ensures the peripheral readback completes on the bus
  // and __ISB() flushes the pipeline so any interrupt that was already pending
  // in the NVIC before INTENCLR took effect is taken here rather than after the
  // caller checks completion or gates off the peripheral clock.
  __DSB();
  __ISB();
#endif
}

}  // namespace

void McuxpressoInitiator::Enable() {
  std::lock_guard lock(mutex_);
  EnableLocked();
}

void McuxpressoInitiator::EnableLocked() {
  // Acquire the clock_tree element. Note that this function only requires the
  // IP clock and not the functional clock. However, ClockMcuxpressoClockIp
  // only provides the combined element, so that's what we use here.
  // Make sure it's released on any function exits through a scoped guard.
  PW_CHECK_OK(clock_tree_element_.Acquire());
  pw::ScopeGuard guard([this] { clock_tree_element_.Release().IgnoreError(); });

  i2c_master_config_t master_config;
  I2C_MasterGetDefaultConfig(&master_config);
  master_config.baudRate_Bps = config_.baud_rate_bps;
  master_config.enableTimeout = config_.use_hardware_timeouts;
  I2C_MasterInit(base_, &master_config, CLOCK_GetFreq(config_.clock_name));

  // Create the handle for the non-blocking transfer and register callback.
  I2C_MasterTransferCreateHandle(
      base_, &handle_, McuxpressoInitiator::TransferCompleteCallback, this);

  enabled_ = true;
}

void McuxpressoInitiator::Disable() {
  std::lock_guard lock(mutex_);
  DisableLocked();
}

void McuxpressoInitiator::DisableLocked() {
  // Acquire the clock_tree element. Note that this function only requires the
  // IP clock and not the functional clock. However, ClockMcuxpressoClockIp
  // only provides the combined element, so that's what we use here.
  // Make sure it's released on any function exits through a scoped guard.
  PW_CHECK_OK(clock_tree_element_.Acquire());
  pw::ScopeGuard guard([this] { clock_tree_element_.Release().IgnoreError(); });

  DisableTransferInterrupts(base_);
  I2C_MasterDeinit(base_);
  enabled_ = false;
}

void McuxpressoInitiator::ResetLocked() {
  PW_LOG_WARN("Resetting I2C interface");
  DisableLocked();
  EnableLocked();
}

void McuxpressoInitiator::SendStopLocked() {
  PW_CHECK_OK(clock_tree_element_.Acquire());
  pw::ScopeGuard guard([this] { clock_tree_element_.Release().IgnoreError(); });

  // Send STOP by polling so transfer interrupts stay masked and the ISR never
  // runs or posts a completion.
  if (I2C_MasterStop(base_) == kStatus_Success) {
    // I2C_MasterStop() writes MSTSTOP without waiting for STOP to finish on
    // the wire. Poll until the controller is pending and idle, or fall back
    // to a reset if STOP errors out or does not complete in time.
    constexpr uint32_t kStopCompleteFlags =
        kI2C_MasterPendingFlag | kI2C_MasterIdleFlag;
    constexpr uint32_t kStopErrorFlags =
        kI2C_MasterArbitrationLostFlag | kI2C_MasterStartStopErrorFlag |
        kI2C_EventTimeoutFlag | kI2C_SclTimeoutFlag;
    const chrono::SystemClock::time_point stop_deadline =
        chrono::SystemClock::TimePointAfterAtLeast(
            chrono::SystemClock::for_at_least(std::chrono::milliseconds(1)));
    while (true) {
      const uint32_t flags = I2C_GetStatusFlags(base_);
      if ((flags & kStopErrorFlags) != 0) {
        break;
      }
      if ((flags & kStopCompleteFlags) == kStopCompleteFlags) {
        return;
      }
      if (chrono::SystemClock::now() >= stop_deadline) {
        break;
      }
    }
  }

  // With auto_restart_interface, DoTransferFor() resets the interface on the
  // DeadlineExceeded return immediately following this call.
  if (!config_.auto_restart_interface) {
    ResetLocked();
  }
}

McuxpressoInitiator::~McuxpressoInitiator() { Disable(); }

void McuxpressoInitiator::TransferCompleteCallback(I2C_Type*,
                                                   i2c_master_handle_t*,
                                                   status_t status,
                                                   void* initiator_ptr) {
  McuxpressoInitiator& initiator =
      *static_cast<McuxpressoInitiator*>(initiator_ptr);
  initiator.callback_isl_.lock();
  initiator.transfer_status_ = status;
  initiator.callback_isl_.unlock();

  // We cannot release clock_tree_element_ here since we are in an ISR.
  // It is released where callback_complete_notification_ is waited on.
  initiator.callback_complete_notification_.release();
}

Status McuxpressoInitiator::InitiateNonBlockingTransferUntil(
    chrono::SystemClock::time_point deadline, i2c_master_transfer_t* transfer) {
  // Acquire the clock_tree_element. Use a scoped guard so it's released from
  // any function return.
  PW_CHECK_OK(clock_tree_element_.Acquire());
  pw::ScopeGuard guard([this] { clock_tree_element_.Release().IgnoreError(); });

  chrono::SystemClock::time_point soft_deadline = deadline;
  if (config_.use_hardware_timeouts) {
    const auto time_left_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - chrono::SystemClock::now())
            .count();
    const uint8_t deadline_ms =
        static_cast<uint8_t>(std::clamp<int64_t>(time_left_ms, 1, 255));
    const uint32_t clockfreq = CLOCK_GetFreq(config_.clock_name);
    I2C_MasterSetTimeoutValue(base_, deadline_ms, clockfreq);

    // Ensure the try_acquire_until below doesn't race with the hardware IRQs
    // in the face of a timeout by bumping the deadline at least 10ms past the
    // hardware timeout.
    constexpr auto kDeadlineFudgeFactor =
        chrono::SystemClock::for_at_least(std::chrono::milliseconds(10));
    soft_deadline += kDeadlineFudgeFactor;
  }

  // Clear any unexpected leftover completion before starting a new transfer.
  static_cast<void>(callback_complete_notification_.try_acquire());

  const status_t status =
      I2C_MasterTransferNonBlocking(base_, &handle_, transfer);
  if (status != kStatus_Success) {
    return HalStatusToPwStatus(status);
  }

  if (!callback_complete_notification_.try_acquire_until(soft_deadline)) {
    // Mask the transfer's interrupts so that it can no longer complete, then
    // check whether it completed just after the wait timed out. The interrupts
    // must be masked before the Flexcomm clock is released on return: an
    // interrupt that fires without the clock can neither be handled nor
    // masked, and repeats forever.
    DisableTransferInterrupts(base_);
    if (!callback_complete_notification_.try_acquire()) {
      // If we're going to restart the interface for this bus, ignore trying to
      // abort the transfer. Otherwise, we need to keep things synced, so wait
      // for the transfer to abort.
      //
      // Caveat emptor: the abort busy-waits for the controller. The SDK bounds
      // that wait with I2C_RETRY_TIMES, whose default of 0 means an unbounded
      // wait if a peripheral is stuck. When a bounded wait runs out, the abort
      // gives up without sending STOP, so reset the interface rather than
      // leave it mid-transfer.
      if (!config_.auto_restart_interface &&
          I2C_MasterTransferAbort(base_, &handle_) != kStatus_Success) {
        ResetLocked();
      }
      return Status::DeadlineExceeded();
    }
    // The transfer completed after all, so report its real status.
  }

  callback_isl_.lock();
  const status_t transfer_status = transfer_status_;
  callback_isl_.unlock();

  if (transfer_status == kStatus_I2C_EventTimeout ||
      transfer_status == kStatus_I2C_SclLowTimeout) {
    if (transfer_status == kStatus_I2C_EventTimeout) {
      PW_LOG_WARN("I2C event timeout! Possible stuck Flexcomm!");
    } else {
      PW_LOG_WARN("SCL stuck low timeout! Is a peripheral misbehaving?");
    }
    // Without FSL_FEATURE_I2C_TIMEOUT_RECOVERY (such as on RT595), the SDK
    // interrupt handler clears the flag and idles the handle without sending
    // STOP or resetting the controller.
    if (!config_.auto_restart_interface) {
      ResetLocked();
    }
  }

  if (config_.treat_arb_loss_on_full_read_as_ok &&
      transfer_status == kStatus_I2C_ArbitrationLost &&
      transfer->direction == kI2C_Read &&
      handle_.transferCount == transfer->dataSize) {
    return pw::OkStatus();
  }

  return HalStatusToPwStatus(transfer_status);
}

Status McuxpressoInitiator::TransferSequenceUntilLocked(
    span<const Message> messages, chrono::SystemClock::time_point deadline) {
  for (unsigned int i = 0; i < messages.size(); ++i) {
    // Bail out if our deadline has already been reached (matching
    // try_acquire_until(), which returns immediately when now() >= deadline).
    if (chrono::SystemClock::now() >= deadline) {
      // The earlier messages left the bus held without a STOP. Send it now so
      // the target and any other controller on the bus see the transaction end
      // (ResetLocked() alone only clears MSTEN without putting STOP on the
      // wire).
      if (i > 0) {
        SendStopLocked();
      }
      return Status::DeadlineExceeded();
    }

    const Message& msg = messages[i];

    uint32_t i2c_flags = kI2C_TransferDefaultFlag;

    if (msg.IsWriteContinuation()) {
      i2c_flags |= kI2C_TransferNoStartFlag;
    } else if (i > 0) {
      // Use repeated start flag for all but the first message.
      i2c_flags |= kI2C_TransferRepeatedStartFlag;
    }

    // Pack a 1-4 byte register-address write into `subaddress` so the write
    // and following read run as one SDK transfer, advancing `i` past the write.
    uint32_t subaddress = 0;
    size_t subaddress_size = 0;
    if (const std::optional<internal::CoalescedSubaddressRead> coalesced =
            internal::TryCoalesceSubaddressRead(messages, i);
        coalesced.has_value()) {
      subaddress = coalesced->subaddress;
      subaddress_size = coalesced->subaddress_size;
      ++i;
    }
    const Message& data_msg = messages[i];

    // No stop flag prior to the final message.
    if (i < messages.size() - 1) {
      i2c_flags |= kI2C_TransferNoStopFlag;
    }
    i2c_master_transfer_t transfer{
        .flags = i2c_flags,
        .slaveAddress =
            msg.GetAddress().GetSevenBit(),  // Will CHECK if >7 bits.
        .direction = data_msg.IsRead() ? kI2C_Read : kI2C_Write,
        .subaddress = subaddress,
        .subaddressSize = subaddress_size,
        // Cast GetData() here because GetMutableData() is for Reads only.
        .data = const_cast<std::byte*>(data_msg.GetData().data()),
        .dataSize = data_msg.GetData().size()};
    static_assert(sizeof(transfer.subaddress) ==
                  sizeof(internal::CoalescedSubaddressRead::subaddress));

    PW_TRY(InitiateNonBlockingTransferUntil(deadline, &transfer));
  }
  return pw::OkStatus();
}

// Performs a sequence of non-blocking I2C reads and writes.
Status McuxpressoInitiator::DoTransferFor(
    span<const Message> messages, chrono::SystemClock::duration timeout) {
  chrono::SystemClock::time_point deadline =
      chrono::SystemClock::TimePointAfterAtLeast(timeout);

  std::lock_guard lock(mutex_);
  if (!enabled_) {
    return Status::FailedPrecondition();
  }

  do {
    auto status = TransferSequenceUntilLocked(messages, deadline);

    if (status.IsAborted()) {
      // Arbitration loss. Attempt the transaction again.
      continue;
    }

    if (status.IsDeadlineExceeded() && config_.auto_restart_interface) {
      // If we've exceeded our deadline, our transaction never
      // successfully completed. This could indicate a stuck I2C
      // interface, a device that stretched the clock beyond the deadline,
      // or repeated arbitration losses (followed by one of the previous
      // issues).
      //
      // Unfortunately, we have observed on RT595 platforms that the I2C
      // interface can get stuck and fail to transmit at all, with no
      // indication in the status registers that anything is wrong,
      // requiring a full reset.
      ResetLocked();
    }

    return status;
  } while (chrono::SystemClock::now() < deadline);

  return Status::DeadlineExceeded();
}
// inclusive-language: enable

}  // namespace pw::i2c

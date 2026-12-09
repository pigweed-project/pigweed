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

#include "fsl_common.h"
#include "fsl_usart.h"
#include "fsl_usart_dma.h"
#include "pw_bytes/span.h"
#include "pw_sync/thread_notification.h"

namespace pw::uart::test {

// Test control interface for the host MCUXpresso USART and DMA SDK stand-in.
class MockUsartSdk {
 public:
  static constexpr size_t kMaxCapturedTxBytes = 2048;

  using ReceiveStartHook = void (*)(void* context);

  // Controls how the next USART_TransferSendDMA() call behaves before
  // returning, without invoking the TX completion callback.
  enum class TxStartBehavior {
    // Keep the TX DMA transfer active until completed or aborted.
    kKeepActive,
    // Finish the DMA copy and latch the channel INTA flag (before
    // USART_TransferSendDMACallback() runs).
    kCompleteWithDmaIntAPending,
    // Finish the DMA copy, disable TX DMA, and enable the TX idle interrupt
    // (modeling USART_TransferSendDMACallback() while the TX FIFO drains).
    kCompleteWithTxIdleIrqEnabled,
    // Finish the DMA copy and mark handle->txState idle (modeling an SMP
    // USART_TransferDMAHandleIRQ() waiting on interrupt_lock_).
    kCompleteWithHandleIdle,
  };

  void Reset();

  USART_Type* usart_base();
  uintptr_t dma_base_address();

  // Shared peripheral configuration and fault injection.
  void SetClockEnabled(bool enabled);
  void SetInitStatus(status_t status);
  void SetCreateHandleStatus(status_t status);
  void SetBaudRateStatus(status_t status);

  bool usart_initialized() const;
  bool clock_violation() const;
  bool deinit_violation() const;
  uint32_t baud_rate() const;
  bool cts_enabled() const;

  // Non-DMA interrupt/ring-buffer USART controls (fsl_usart).
  void SetOnReceiveStart(ReceiveStartHook hook, void* context);
  void InjectRxBytes(ConstByteSpan data);
  void CompleteNonBlockingTx();

  bool rx_transfer_active() const;
  bool tx_transfer_active() const;
  bool ring_buffer_active() const;
  size_t CopyLastTxBytes(ByteSpan out) const;

  // DMA USART controls (fsl_usart_dma and fsl_dma).
  void DeliverRxBytes(ConstByteSpan data);
  size_t StageRxBytesWithoutIrq(ConstByteSpan data, bool mark_rx_idle = false);
  bool FirePendingRxDmaIrq();
  void InvokePendingRxCallback();
  void SimulateNextRxRemainingRollover();
  void StageRxBytesAfterNextRemainingQuery(ConstByteSpan data);
  void NotifyOnNextRxStart(sync::ThreadNotification& notification,
                           size_t expected_size = 0);

  void SetNextTxStartBehavior(TxStartBehavior behavior);
  bool CompleteTxDmaTransfer();
  void AdvanceTxDmaTransfer(size_t bytes);
  void InvokePendingTxCallback(bool clobber_tx_state = false);
  bool FirePendingTxDmaIntAIrq();
  bool FireTxIdleIrqIfEnabled();
  void NotifyOnNextTxStart(sync::ThreadNotification& notification,
                           size_t expected_size = 0);
  void ClearTransmittedBytes();

  bool dma_channel_enabled(uint32_t channel) const;
  bool rx_dma_active() const;
  uint32_t rx_dma_start_count() const;
  bool tx_dma_active() const;
  bool tx_dma_enabled() const;
  bool tx_dma_inta_pending() const;
  bool tx_idle_irq_enabled() const;
  size_t tx_transfer_count() const;
  size_t tx_abort_count() const;
  ConstByteSpan transmitted_bytes() const;
};

MockUsartSdk& SdkMock();

}  // namespace pw::uart::test

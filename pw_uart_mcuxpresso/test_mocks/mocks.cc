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
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

#include "fsl_clock.h"
#include "fsl_common.h"
#include "fsl_dma.h"
#include "fsl_flexcomm.h"
#include "fsl_inputmux.h"
#include "fsl_usart.h"
#include "fsl_usart_dma.h"
#include "pw_assert/check.h"
#include "pw_bytes/span.h"
#include "pw_containers/vector.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/mutex.h"
#include "pw_sync/thread_notification.h"

namespace pw::uart::test {
namespace {

constexpr uint8_t kUsartTxIdle = 0;
constexpr uint8_t kUsartTxBusy = 1;
constexpr uint8_t kUsartRxIdle = 2;
constexpr uint8_t kUsartRxBusy = 3;

constexpr uint32_t kDefaultFlexcommClockHz = 48000000U;

// FIFOSTAT value that satisfies USART_FIFOSTAT_TXEMPTY(FIFOSTAT) while
// modeling an empty TX FIFO.
constexpr uint32_t kTxFifoEmptyStat = 0x11U;

int g_mock_inputmux_storage = 0;

uint32_t ChannelBit(uint32_t channel) {
  PW_CHECK_UINT_LT(channel, 32u);
  return uint32_t{1} << channel;
}

struct PendingDmaCallback {
  usart_dma_transfer_callback_t callback = nullptr;
  USART_Type* base = nullptr;
  usart_dma_handle_t* handle = nullptr;
  status_t status = kStatus_Success;
  void* user_data = nullptr;

  void Invoke() const {
    if (callback != nullptr) {
      callback(base, handle, status, user_data);
    }
  }
};

struct PendingUsartCallback {
  usart_transfer_callback_t callback = nullptr;
  USART_Type* base = nullptr;
  usart_handle_t* handle = nullptr;
  status_t status = kStatus_Success;
  void* user_data = nullptr;

  void Invoke() const {
    if (callback != nullptr) {
      callback(base, handle, status, user_data);
    }
  }
};

struct DmaChannelState {
  bool active = false;
  uint8_t* data = nullptr;
  const uint8_t* tx_data = nullptr;
  size_t transferred = 0;
  size_t remaining = 0;
  uint32_t start_count = 0;
};

struct SdkState {
  sync::Mutex mutex;

  USART_Type usart_regs{};
  DMA_Type dma_regs{};

  // Shared peripheral state.
  bool clock_enabled PW_GUARDED_BY(mutex) = false;
  bool clock_violation PW_GUARDED_BY(mutex) = false;
  bool deinit_violation PW_GUARDED_BY(mutex) = false;
  bool usart_initialized PW_GUARDED_BY(mutex) = false;
  uint32_t baud_rate PW_GUARDED_BY(mutex) = 0;
  bool cts_enabled PW_GUARDED_BY(mutex) = false;

  status_t init_status PW_GUARDED_BY(mutex) = kStatus_Success;
  status_t create_handle_status PW_GUARDED_BY(mutex) = kStatus_Success;
  status_t baud_rate_status PW_GUARDED_BY(mutex) = kStatus_Success;

  USART_Type* handle_base PW_GUARDED_BY(mutex) = nullptr;

  // Non-DMA USART transfer state.
  usart_handle_t* usart_handle PW_GUARDED_BY(mutex) = nullptr;
  Vector<std::byte, MockUsartSdk::kMaxCapturedTxBytes> last_nonblocking_tx
      PW_GUARDED_BY(mutex);
  MockUsartSdk::ReceiveStartHook on_receive_start PW_GUARDED_BY(mutex) =
      nullptr;
  void* on_receive_start_context PW_GUARDED_BY(mutex) = nullptr;

  // DMA controller register mirrors (guarded by mutex for TSan safety).
  uint32_t dma_enableset PW_GUARDED_BY(mutex) = 0;
  uint32_t dma_active PW_GUARDED_BY(mutex) = 0;
  uint32_t dma_busy PW_GUARDED_BY(mutex) = 0;
  uint32_t dma_intenset PW_GUARDED_BY(mutex) = 0;
  uint32_t dma_inta PW_GUARDED_BY(mutex) = 0;
  uint32_t dma_intb PW_GUARDED_BY(mutex) = 0;

  // DMA USART transfer state.
  usart_dma_handle_t* dma_handle PW_GUARDED_BY(mutex) = nullptr;
  DmaChannelState rx PW_GUARDED_BY(mutex){};
  DmaChannelState tx PW_GUARDED_BY(mutex){};
  bool rx_callback_pending PW_GUARDED_BY(mutex) = false;
  bool simulate_rx_remaining_rollover PW_GUARDED_BY(mutex) = false;
  Vector<std::byte, 64> rx_bytes_after_next_remaining_query
      PW_GUARDED_BY(mutex);
  sync::ThreadNotification* rx_start_notification PW_GUARDED_BY(mutex) =
      nullptr;
  size_t rx_start_expected_size PW_GUARDED_BY(mutex) = 0;

  bool tx_dma_enabled PW_GUARDED_BY(mutex) = false;
  bool tx_idle_irq_enabled PW_GUARDED_BY(mutex) = false;
  bool tx_callback_pending PW_GUARDED_BY(mutex) = false;
  MockUsartSdk::TxStartBehavior next_tx_start_behavior PW_GUARDED_BY(mutex) =
      MockUsartSdk::TxStartBehavior::kKeepActive;
  sync::ThreadNotification* tx_start_notification PW_GUARDED_BY(mutex) =
      nullptr;
  size_t tx_start_expected_size PW_GUARDED_BY(mutex) = 0;
  size_t tx_abort_count PW_GUARDED_BY(mutex) = 0;
  Vector<std::byte, MockUsartSdk::kMaxCapturedTxBytes> tx_bytes
      PW_GUARDED_BY(mutex);

  void TouchPeripheralLocked(bool require_initialized)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex) {
    if (!clock_enabled) {
      clock_violation = true;
    }
    if (require_initialized && !usart_initialized) {
      deinit_violation = true;
    }
  }

  void RecordTxBytesLocked(const uint8_t* src, size_t count)
      PW_EXCLUSIVE_LOCKS_REQUIRED(mutex) {
    for (size_t i = 0; i < count; ++i) {
      PW_CHECK_UINT_LT(tx_bytes.size(), tx_bytes.max_size());
      tx_bytes.push_back(static_cast<std::byte>(src[i]));
    }
  }

  static size_t RingBufferLengthLocked(const usart_handle_t* handle) {
    const uint16_t head = handle->rxRingBufferHead;
    const uint16_t tail = handle->rxRingBufferTail;
    if (tail > head) {
      return static_cast<size_t>(head) + handle->rxRingBufferSize -
             static_cast<size_t>(tail);
    }
    return static_cast<size_t>(head) - static_cast<size_t>(tail);
  }

  static bool RingBufferFullLocked(const usart_handle_t* handle) {
    return handle->rxRingBufferSize <= 1U ||
           RingBufferLengthLocked(handle) == (handle->rxRingBufferSize - 1U);
  }

  void ResetLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(mutex) {
    usart_regs.FIFOSTAT = kTxFifoEmptyStat;
    // Preserve dma_intenset for statically initialized DMA channels while
    // clearing transfer activity and pending interrupt flags between tests.
    dma_enableset = 0;
    dma_active = 0;
    dma_busy = 0;
    dma_inta = 0;
    dma_intb = 0;

    clock_enabled = false;
    clock_violation = false;
    deinit_violation = false;
    usart_initialized = false;
    baud_rate = 0;
    cts_enabled = false;
    init_status = kStatus_Success;
    create_handle_status = kStatus_Success;
    baud_rate_status = kStatus_Success;
    handle_base = nullptr;

    usart_handle = nullptr;
    last_nonblocking_tx.clear();
    on_receive_start = nullptr;
    on_receive_start_context = nullptr;

    dma_handle = nullptr;
    rx = DmaChannelState{};
    tx = DmaChannelState{};
    rx_callback_pending = false;
    simulate_rx_remaining_rollover = false;
    rx_bytes_after_next_remaining_query.clear();
    rx_start_notification = nullptr;
    rx_start_expected_size = 0;

    tx_dma_enabled = false;
    tx_idle_irq_enabled = false;
    tx_callback_pending = false;
    next_tx_start_behavior = MockUsartSdk::TxStartBehavior::kKeepActive;
    tx_start_notification = nullptr;
    tx_start_expected_size = 0;
    tx_abort_count = 0;
    tx_bytes.clear();
  }
};

SdkState g_sdk;

}  // namespace

MockUsartSdk& SdkMock() {
  static MockUsartSdk instance;
  return instance;
}

void MockUsartSdk::Reset() {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.ResetLocked();
}

USART_Type* MockUsartSdk::usart_base() { return &g_sdk.usart_regs; }

uintptr_t MockUsartSdk::dma_base_address() {
  return reinterpret_cast<uintptr_t>(&g_sdk.dma_regs);
}

void MockUsartSdk::SetClockEnabled(bool enabled) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.clock_enabled = enabled;
}

void MockUsartSdk::SetInitStatus(status_t status) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.init_status = status;
}

void MockUsartSdk::SetCreateHandleStatus(status_t status) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.create_handle_status = status;
}

void MockUsartSdk::SetBaudRateStatus(status_t status) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.baud_rate_status = status;
}

bool MockUsartSdk::usart_initialized() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.usart_initialized;
}

bool MockUsartSdk::clock_violation() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.clock_violation;
}

bool MockUsartSdk::deinit_violation() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.deinit_violation;
}

uint32_t MockUsartSdk::baud_rate() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.baud_rate;
}

bool MockUsartSdk::cts_enabled() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.cts_enabled;
}

void MockUsartSdk::SetOnReceiveStart(ReceiveStartHook hook, void* context) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.on_receive_start = hook;
  g_sdk.on_receive_start_context = context;
}

void MockUsartSdk::InjectRxBytes(ConstByteSpan data) {
  for (std::byte byte : data) {
    PendingUsartCallback pending{};
    {
      std::lock_guard lock(g_sdk.mutex);
      if (!g_sdk.usart_initialized || g_sdk.usart_handle == nullptr) {
        return;
      }

      usart_handle_t* handle = g_sdk.usart_handle;
      const uint8_t rx_byte = static_cast<uint8_t>(byte);

      if (handle->rxDataSize != 0U) {
        *handle->rxData = rx_byte;
        handle->rxDataSize = handle->rxDataSize - 1U;
        handle->rxData = handle->rxData + 1;
        if (handle->rxDataSize == 0U) {
          handle->rxState = kUsartRxIdle;
          pending = PendingUsartCallback{
              .callback = handle->callback,
              .base = g_sdk.handle_base,
              .handle = handle,
              .status = kStatus_USART_RxIdle,
              .user_data = handle->userData,
          };
        }
      } else if (handle->rxRingBuffer != nullptr &&
                 handle->rxRingBufferSize > 1U) {
        if (SdkState::RingBufferFullLocked(handle)) {
          if (static_cast<size_t>(handle->rxRingBufferTail) + 1U ==
              handle->rxRingBufferSize) {
            handle->rxRingBufferTail = 0U;
          } else {
            handle->rxRingBufferTail =
                static_cast<uint16_t>(handle->rxRingBufferTail + 1U);
          }
        }
        handle->rxRingBuffer[handle->rxRingBufferHead] = rx_byte;
        if (static_cast<size_t>(handle->rxRingBufferHead) + 1U ==
            handle->rxRingBufferSize) {
          handle->rxRingBufferHead = 0U;
        } else {
          handle->rxRingBufferHead =
              static_cast<uint16_t>(handle->rxRingBufferHead + 1U);
        }
      }
    }
    pending.Invoke();
  }
}

void MockUsartSdk::CompleteNonBlockingTx() {
  PendingUsartCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    if (!g_sdk.usart_initialized || g_sdk.usart_handle == nullptr ||
        g_sdk.usart_handle->txState != kUsartTxBusy) {
      return;
    }

    usart_handle_t* handle = g_sdk.usart_handle;
    g_sdk.last_nonblocking_tx.clear();
    const size_t tx_size = handle->txDataSize;
    const size_t copy_len =
        std::min(tx_size, g_sdk.last_nonblocking_tx.max_size());
    for (size_t i = 0; i < copy_len; ++i) {
      g_sdk.last_nonblocking_tx.push_back(
          static_cast<std::byte>(handle->txData[i]));
    }
    handle->txData = handle->txData + tx_size;
    handle->txDataSize = 0U;
    handle->txState = kUsartTxIdle;
    g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;

    pending = PendingUsartCallback{
        .callback = handle->callback,
        .base = g_sdk.handle_base,
        .handle = handle,
        .status = kStatus_USART_TxIdle,
        .user_data = handle->userData,
    };
  }
  pending.Invoke();
}

bool MockUsartSdk::rx_transfer_active() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.usart_handle != nullptr &&
         g_sdk.usart_handle->rxState == kUsartRxBusy;
}

bool MockUsartSdk::tx_transfer_active() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.usart_handle != nullptr &&
         g_sdk.usart_handle->txState == kUsartTxBusy;
}

bool MockUsartSdk::ring_buffer_active() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.usart_handle != nullptr &&
         g_sdk.usart_handle->rxRingBuffer != nullptr;
}

size_t MockUsartSdk::CopyLastTxBytes(ByteSpan out) const {
  std::lock_guard lock(g_sdk.mutex);
  const size_t count = std::min(out.size(), g_sdk.last_nonblocking_tx.size());
  if (count > 0) {
    std::memcpy(out.data(), g_sdk.last_nonblocking_tx.data(), count);
  }
  return count;
}

void MockUsartSdk::DeliverRxBytes(ConstByteSpan data) {
  size_t offset = 0;
  while (offset < data.size()) {
    PendingDmaCallback pending{};
    {
      std::lock_guard lock(g_sdk.mutex);
      PW_CHECK(g_sdk.rx.active);
      PW_CHECK_NOTNULL(g_sdk.rx.data);
      PW_CHECK_NOTNULL(g_sdk.dma_handle);
      PW_CHECK_UINT_GT(g_sdk.rx.remaining, 0u);

      const size_t chunk = std::min(data.size() - offset, g_sdk.rx.remaining);
      std::memcpy(
          g_sdk.rx.data + g_sdk.rx.transferred, data.data() + offset, chunk);
      g_sdk.rx.transferred += chunk;
      g_sdk.rx.remaining -= chunk;
      offset += chunk;

      if (g_sdk.rx.remaining == 0) {
        g_sdk.rx.active = false;
        const uint8_t channel = g_sdk.dma_handle->rxDmaHandle->channel;
        g_sdk.dma_active &= ~ChannelBit(channel);
        g_sdk.dma_handle->rxState = kUsartRxIdle;
        pending = PendingDmaCallback{
            .callback = g_sdk.dma_handle->callback,
            .base = g_sdk.handle_base,
            .handle = g_sdk.dma_handle,
            .status = kStatus_USART_RxIdle,
            .user_data = g_sdk.dma_handle->userData,
        };
      }
    }
    pending.Invoke();
  }
}

size_t MockUsartSdk::StageRxBytesWithoutIrq(ConstByteSpan data,
                                            bool mark_rx_idle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK(g_sdk.rx.active);
  PW_CHECK_NOTNULL(g_sdk.rx.data);
  PW_CHECK_NOTNULL(g_sdk.dma_handle);

  const size_t chunk = std::min(data.size(), g_sdk.rx.remaining);
  if (chunk > 0) {
    std::memcpy(g_sdk.rx.data + g_sdk.rx.transferred, data.data(), chunk);
    g_sdk.rx.transferred += chunk;
    g_sdk.rx.remaining -= chunk;
  }

  if (g_sdk.rx.remaining == 0) {
    const uint8_t channel = g_sdk.dma_handle->rxDmaHandle->channel;
    const uint32_t mask = ChannelBit(channel);
    g_sdk.dma_active &= ~mask;
    g_sdk.dma_inta |= mask;
    g_sdk.rx_callback_pending = true;
    if (mark_rx_idle) {
      g_sdk.rx.active = false;
      g_sdk.dma_handle->rxState = kUsartRxIdle;
    }
  }
  return chunk;
}

bool MockUsartSdk::FirePendingRxDmaIrq() {
  PendingDmaCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    if (g_sdk.dma_handle == nullptr ||
        g_sdk.dma_handle->rxDmaHandle == nullptr) {
      return false;
    }
    const uint8_t channel = g_sdk.dma_handle->rxDmaHandle->channel;
    const uint32_t mask = ChannelBit(channel);
    const bool enabled = (g_sdk.dma_intenset & mask) != 0U;
    const bool pending_irq = (g_sdk.dma_inta & mask) != 0U;
    if (!enabled || !pending_irq) {
      return false;
    }
    g_sdk.dma_inta &= ~mask;
    g_sdk.rx_callback_pending = false;
    g_sdk.rx.active = false;
    g_sdk.dma_handle->rxState = kUsartRxIdle;
    pending = PendingDmaCallback{
        .callback = g_sdk.dma_handle->callback,
        .base = g_sdk.handle_base,
        .handle = g_sdk.dma_handle,
        .status = kStatus_USART_RxIdle,
        .user_data = g_sdk.dma_handle->userData,
    };
  }
  pending.Invoke();
  return true;
}

void MockUsartSdk::InvokePendingRxCallback() {
  PendingDmaCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    PW_CHECK(g_sdk.rx_callback_pending);
    PW_CHECK_NOTNULL(g_sdk.dma_handle);
    g_sdk.rx_callback_pending = false;
    if (g_sdk.dma_handle->rxDmaHandle != nullptr) {
      g_sdk.dma_inta &= ~ChannelBit(g_sdk.dma_handle->rxDmaHandle->channel);
    }
    g_sdk.rx.active = false;
    g_sdk.dma_handle->rxState = kUsartRxIdle;
    pending = PendingDmaCallback{
        .callback = g_sdk.dma_handle->callback,
        .base = g_sdk.handle_base,
        .handle = g_sdk.dma_handle,
        .status = kStatus_USART_RxIdle,
        .user_data = g_sdk.dma_handle->userData,
    };
  }
  pending.Invoke();
}

void MockUsartSdk::SimulateNextRxRemainingRollover() {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.simulate_rx_remaining_rollover = true;
}

void MockUsartSdk::StageRxBytesAfterNextRemainingQuery(ConstByteSpan data) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_UINT_LE(data.size(),
                   g_sdk.rx_bytes_after_next_remaining_query.max_size());
  g_sdk.rx_bytes_after_next_remaining_query.assign(data.begin(), data.end());
}

void MockUsartSdk::NotifyOnNextRxStart(sync::ThreadNotification& notification,
                                       size_t expected_size) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.rx_start_notification = &notification;
  g_sdk.rx_start_expected_size = expected_size;
}

void MockUsartSdk::SetNextTxStartBehavior(TxStartBehavior behavior) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.next_tx_start_behavior = behavior;
}

bool MockUsartSdk::CompleteTxDmaTransfer() {
  PendingDmaCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    if (!g_sdk.tx.active) {
      return false;
    }
    PW_CHECK_NOTNULL(g_sdk.tx.tx_data);
    PW_CHECK_NOTNULL(g_sdk.dma_handle);

    g_sdk.RecordTxBytesLocked(g_sdk.tx.tx_data + g_sdk.tx.transferred,
                              g_sdk.tx.remaining);
    g_sdk.tx.transferred += g_sdk.tx.remaining;
    g_sdk.tx.remaining = 0;
    g_sdk.tx.active = false;
    g_sdk.tx_dma_enabled = false;
    g_sdk.tx_idle_irq_enabled = false;
    const uint8_t channel = g_sdk.dma_handle->txDmaHandle->channel;
    g_sdk.dma_active &= ~ChannelBit(channel);
    g_sdk.dma_handle->txState = kUsartTxIdle;
    g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
    pending = PendingDmaCallback{
        .callback = g_sdk.dma_handle->callback,
        .base = g_sdk.handle_base,
        .handle = g_sdk.dma_handle,
        .status = kStatus_USART_TxIdle,
        .user_data = g_sdk.dma_handle->userData,
    };
  }
  pending.Invoke();
  return true;
}

void MockUsartSdk::AdvanceTxDmaTransfer(size_t bytes) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK(g_sdk.tx.active);
  PW_CHECK_NOTNULL(g_sdk.tx.tx_data);
  PW_CHECK_UINT_LT(bytes, g_sdk.tx.remaining);

  g_sdk.RecordTxBytesLocked(g_sdk.tx.tx_data + g_sdk.tx.transferred, bytes);
  g_sdk.tx.transferred += bytes;
  g_sdk.tx.remaining -= bytes;
}

void MockUsartSdk::InvokePendingTxCallback(bool clobber_tx_state) {
  PendingDmaCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    PW_CHECK(g_sdk.tx_callback_pending);
    PW_CHECK_NOTNULL(g_sdk.dma_handle);
    g_sdk.tx_callback_pending = false;
    if (clobber_tx_state) {
      g_sdk.dma_handle->txState = kUsartTxIdle;
    }
    pending = PendingDmaCallback{
        .callback = g_sdk.dma_handle->callback,
        .base = g_sdk.handle_base,
        .handle = g_sdk.dma_handle,
        .status = kStatus_USART_TxIdle,
        .user_data = g_sdk.dma_handle->userData,
    };
  }
  pending.Invoke();
}

bool MockUsartSdk::FirePendingTxDmaIntAIrq() {
  std::lock_guard lock(g_sdk.mutex);
  if (g_sdk.dma_handle == nullptr || g_sdk.dma_handle->txDmaHandle == nullptr) {
    return false;
  }
  const uint8_t channel_index =
      DMA_CHANNEL_INDEX(g_sdk.dma_handle->txDmaHandle->base,
                        g_sdk.dma_handle->txDmaHandle->channel);
  const uint32_t mask = ChannelBit(channel_index);
  if ((g_sdk.dma_inta & mask) == 0U) {
    return false;
  }
  g_sdk.dma_inta &= ~mask;
  // Model USART_TransferSendDMACallback(): disable TX DMA and enable TXIDLE.
  g_sdk.tx_dma_enabled = false;
  g_sdk.tx_idle_irq_enabled = true;
  return true;
}

bool MockUsartSdk::FireTxIdleIrqIfEnabled() {
  PendingDmaCallback pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    if (!g_sdk.tx_idle_irq_enabled) {
      return false;
    }
    PW_CHECK_NOTNULL(g_sdk.dma_handle);
    g_sdk.tx_idle_irq_enabled = false;
    g_sdk.tx_callback_pending = false;
    g_sdk.dma_handle->txState = kUsartTxIdle;
    g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
    pending = PendingDmaCallback{
        .callback = g_sdk.dma_handle->callback,
        .base = g_sdk.handle_base,
        .handle = g_sdk.dma_handle,
        .status = kStatus_USART_TxIdle,
        .user_data = g_sdk.dma_handle->userData,
    };
  }
  pending.Invoke();
  return true;
}

void MockUsartSdk::NotifyOnNextTxStart(sync::ThreadNotification& notification,
                                       size_t expected_size) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.tx_start_notification = &notification;
  g_sdk.tx_start_expected_size = expected_size;
}

void MockUsartSdk::ClearTransmittedBytes() {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.tx_bytes.clear();
}

bool MockUsartSdk::dma_channel_enabled(uint32_t channel) const {
  std::lock_guard lock(g_sdk.mutex);
  return (g_sdk.dma_enableset & ChannelBit(channel)) != 0U;
}

bool MockUsartSdk::rx_dma_active() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.rx.active;
}

uint32_t MockUsartSdk::rx_dma_start_count() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.rx.start_count;
}

bool MockUsartSdk::tx_dma_active() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.tx.active;
}

bool MockUsartSdk::tx_dma_enabled() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.tx_dma_enabled;
}

bool MockUsartSdk::tx_dma_inta_pending() const {
  std::lock_guard lock(g_sdk.mutex);
  if (g_sdk.dma_handle == nullptr || g_sdk.dma_handle->txDmaHandle == nullptr) {
    return false;
  }
  const uint8_t channel_index =
      DMA_CHANNEL_INDEX(g_sdk.dma_handle->txDmaHandle->base,
                        g_sdk.dma_handle->txDmaHandle->channel);
  return (g_sdk.dma_inta & ChannelBit(channel_index)) != 0U;
}

bool MockUsartSdk::tx_idle_irq_enabled() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.tx_idle_irq_enabled;
}

size_t MockUsartSdk::tx_transfer_count() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.tx.start_count;
}

size_t MockUsartSdk::tx_abort_count() const {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.tx_abort_count;
}

ConstByteSpan MockUsartSdk::transmitted_bytes() const {
  std::lock_guard lock(g_sdk.mutex);
  return ConstByteSpan(g_sdk.tx_bytes.data(), g_sdk.tx_bytes.size());
}

}  // namespace pw::uart::test

extern "C" {

using pw::uart::test::ChannelBit;
using pw::uart::test::g_mock_inputmux_storage;
using pw::uart::test::g_sdk;
using pw::uart::test::kDefaultFlexcommClockHz;
using pw::uart::test::kTxFifoEmptyStat;
using pw::uart::test::kUsartRxBusy;
using pw::uart::test::kUsartRxIdle;
using pw::uart::test::kUsartTxBusy;
using pw::uart::test::kUsartTxIdle;
using pw::uart::test::MockUsartSdk;
using pw::uart::test::PendingUsartCallback;
using pw::uart::test::SdkState;

void* const kMockInputmuxBase = &g_mock_inputmux_storage;

uint32_t FLEXCOMM_GetInstance(void*) { return 0U; }

uint32_t CLOCK_GetFlexcommClkFreq(uint32_t) { return kDefaultFlexcommClockHz; }

void INPUTMUX_Init(void*) {}

void INPUTMUX_EnableSignal(void*, inputmux_signal_t, bool) {}

void INPUTMUX_Deinit(void*) {}

uint32_t MockDmaCommonRegGet_INTENSET(DMA_Type*, uint32_t) {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.dma_intenset;
}

uint32_t MockDmaCommonRegGet_INTA(DMA_Type*, uint32_t) {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.dma_inta;
}

uint32_t MockDmaCommonRegGet_INTB(DMA_Type*, uint32_t) {
  std::lock_guard lock(g_sdk.mutex);
  return g_sdk.dma_intb;
}

void MockDmaCommonRegSet_INTA(DMA_Type*, uint32_t, uint32_t value) {
  std::lock_guard lock(g_sdk.mutex);
  // Hardware INTA is write-1-to-clear.
  g_sdk.dma_inta &= ~value;
}

void MockDmaCommonRegSet_INTB(DMA_Type*, uint32_t, uint32_t value) {
  std::lock_guard lock(g_sdk.mutex);
  // Hardware INTB is write-1-to-clear.
  g_sdk.dma_intb &= ~value;
}

void DMA_Init(DMA_Type*) {}

void DMA_CreateHandle(dma_handle_t* handle, DMA_Type* base, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  *handle = dma_handle_t{};
  handle->base = base;
  handle->channel = static_cast<uint8_t>(channel);
  g_sdk.dma_intenset |= ChannelBit(channel);
}

void DMA_EnableChannel(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.dma_enableset |= ChannelBit(channel);
}

void DMA_DisableChannel(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.dma_enableset &= ~ChannelBit(channel);
}

void DMA_SetChannelPriority(DMA_Type*, uint32_t, dma_priority_t) {}

bool DMA_ChannelIsActive(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  return (g_sdk.dma_active & ChannelBit(channel)) != 0U;
}

bool DMA_ChannelIsBusy(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  return (g_sdk.dma_busy & ChannelBit(channel)) != 0U;
}

void DMA_EnableChannelInterrupts(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.dma_intenset |= ChannelBit(channel);
}

void DMA_DisableChannelInterrupts(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.dma_intenset &= ~ChannelBit(channel);
}

uint32_t DMA_GetRemainingBytes(DMA_Type*, uint32_t channel) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(g_sdk.dma_handle);
  if (g_sdk.dma_handle->rxDmaHandle != nullptr &&
      g_sdk.dma_handle->rxDmaHandle->channel == channel) {
    if (g_sdk.simulate_rx_remaining_rollover) {
      g_sdk.simulate_rx_remaining_rollover = false;
      return DMA_MAX_TRANSFER_COUNT;
    }
    const uint32_t remaining = static_cast<uint32_t>(g_sdk.rx.remaining);
    if (!g_sdk.rx_bytes_after_next_remaining_query.empty() && g_sdk.rx.active &&
        g_sdk.rx.data != nullptr) {
      const size_t chunk = std::min(
          g_sdk.rx_bytes_after_next_remaining_query.size(), g_sdk.rx.remaining);
      if (chunk > 0) {
        std::memcpy(g_sdk.rx.data + g_sdk.rx.transferred,
                    g_sdk.rx_bytes_after_next_remaining_query.data(),
                    chunk);
        g_sdk.rx.transferred += chunk;
        g_sdk.rx.remaining -= chunk;
      }
      g_sdk.rx_bytes_after_next_remaining_query.clear();
      if (g_sdk.rx.remaining == 0) {
        const uint32_t mask = ChannelBit(channel);
        g_sdk.dma_active &= ~mask;
        g_sdk.dma_inta |= mask;
        g_sdk.rx_callback_pending = true;
      }
    }
    return remaining;
  }
  if (g_sdk.dma_handle->txDmaHandle != nullptr &&
      g_sdk.dma_handle->txDmaHandle->channel == channel) {
    return static_cast<uint32_t>(g_sdk.tx.remaining);
  }
  PW_CRASH("Unexpected DMA channel %u", static_cast<unsigned>(channel));
}

void USART_GetDefaultConfig(usart_config_t* config) {
  PW_CHECK_NOTNULL(config);
  *config = usart_config_t{
      .baudRate_Bps = 115200U,
      .parityMode = kUSART_ParityDisabled,
      .stopBitCount = kUSART_OneStopBit,
      .enableRx = false,
      .enableTx = false,
      .enableHardwareFlowControl = false,
  };
}

status_t USART_Init(USART_Type* base,
                    const usart_config_t* config,
                    uint32_t srcClock_Hz) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/false);
  if (base == nullptr || config == nullptr || srcClock_Hz == 0U) {
    return kStatus_InvalidArgument;
  }
  if (g_sdk.init_status != kStatus_Success) {
    return g_sdk.init_status;
  }
  g_sdk.handle_base = base;
  g_sdk.baud_rate = config->baudRate_Bps;
  g_sdk.cts_enabled = config->enableHardwareFlowControl;
  g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
  g_sdk.usart_initialized = true;
  return kStatus_Success;
}

void USART_Deinit(USART_Type* base) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/false);
  g_sdk.usart_initialized = false;
  g_sdk.usart_handle = nullptr;
  g_sdk.dma_handle = nullptr;
}

status_t USART_SetBaudRate(USART_Type* base,
                           uint32_t baudrate_Bps,
                           uint32_t srcClock_Hz) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  if (base == nullptr || baudrate_Bps == 0U || srcClock_Hz == 0U) {
    return kStatus_InvalidArgument;
  }
  if (g_sdk.baud_rate_status != kStatus_Success) {
    return g_sdk.baud_rate_status;
  }
  g_sdk.baud_rate = baudrate_Bps;
  return kStatus_Success;
}

void USART_EnableCTS(USART_Type* base, bool enable) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  g_sdk.cts_enabled = enable;
}

void USART_EnableTxDMA(USART_Type*, bool enable) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.tx_dma_enabled = enable;
}

void USART_DisableInterrupts(USART_Type*, uint32_t mask) {
  std::lock_guard lock(g_sdk.mutex);
  if ((mask & kUSART_TxIdleInterruptEnable) != 0U) {
    g_sdk.tx_idle_irq_enabled = false;
  }
}

status_t USART_TransferCreateHandle(USART_Type* base,
                                    usart_handle_t* handle,
                                    usart_transfer_callback_t callback,
                                    void* userData) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  if (base == nullptr || handle == nullptr) {
    return kStatus_InvalidArgument;
  }
  if (g_sdk.create_handle_status != kStatus_Success) {
    return g_sdk.create_handle_status;
  }
  std::memset(handle, 0, sizeof(*handle));
  handle->rxState = kUsartRxIdle;
  handle->txState = kUsartTxIdle;
  handle->callback = callback;
  handle->userData = userData;
  g_sdk.handle_base = base;
  g_sdk.usart_handle = handle;
  return kStatus_Success;
}

void USART_TransferStartRingBuffer(USART_Type* base,
                                   usart_handle_t* handle,
                                   uint8_t* ringBuffer,
                                   size_t ringBufferSize) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(ringBuffer);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  handle->rxRingBuffer = ringBuffer;
  handle->rxRingBufferSize = ringBufferSize;
  handle->rxRingBufferHead = 0U;
  handle->rxRingBufferTail = 0U;
}

void USART_TransferStopRingBuffer(USART_Type* base, usart_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  PW_CHECK_NOTNULL(handle);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  handle->rxRingBuffer = nullptr;
  handle->rxRingBufferSize = 0U;
  handle->rxRingBufferHead = 0U;
  handle->rxRingBufferTail = 0U;
}

size_t USART_TransferGetRxRingBufferLength(usart_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  return SdkState::RingBufferLengthLocked(handle);
}

status_t USART_TransferSendNonBlocking(USART_Type* base,
                                       usart_handle_t* handle,
                                       usart_transfer_t* xfer) {
  std::lock_guard lock(g_sdk.mutex);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  if (base == nullptr || handle == nullptr || xfer == nullptr ||
      xfer->dataSize == 0U || xfer->txData == nullptr) {
    return kStatus_InvalidArgument;
  }
  if (handle->txState == kUsartTxBusy) {
    return kStatus_USART_TxBusy;
  }
  handle->txState = kUsartTxBusy;
  handle->txData = xfer->txData;
  handle->txDataSize = xfer->dataSize;
  handle->txDataSizeAll = xfer->dataSize;
  g_sdk.usart_regs.FIFOSTAT = 0U;
  return kStatus_Success;
}

void USART_TransferAbortSend(USART_Type* base, usart_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  PW_CHECK_NOTNULL(handle);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  handle->txDataSize = 0U;
  handle->txState = kUsartTxIdle;
  g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
}

status_t USART_TransferReceiveNonBlocking(USART_Type* base,
                                          usart_handle_t* handle,
                                          usart_transfer_t* xfer,
                                          size_t* receivedBytes) {
  MockUsartSdk::ReceiveStartHook hook = nullptr;
  void* hook_context = nullptr;
  {
    std::lock_guard lock(g_sdk.mutex);
    hook = g_sdk.on_receive_start;
    hook_context = g_sdk.on_receive_start_context;
  }
  if (hook != nullptr) {
    hook(hook_context);
  }

  PendingUsartCallback sync_pending{};
  {
    std::lock_guard lock(g_sdk.mutex);
    g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
    if (base == nullptr || handle == nullptr || xfer == nullptr ||
        xfer->dataSize == 0U || xfer->rxData == nullptr) {
      return kStatus_InvalidArgument;
    }
    if (handle->rxState == kUsartRxBusy) {
      return kStatus_USART_RxBusy;
    }

    handle->rxState = kUsartRxBusy;

    size_t bytes_to_receive = xfer->dataSize;
    size_t bytes_received = 0U;

    if (handle->rxRingBuffer != nullptr) {
      size_t bytes_to_copy = SdkState::RingBufferLengthLocked(handle);
      if (bytes_to_copy != 0U) {
        bytes_to_copy = std::min(bytes_to_receive, bytes_to_copy);
        bytes_to_receive -= bytes_to_copy;
        for (size_t i = 0; i < bytes_to_copy; ++i) {
          xfer->rxData[bytes_received++] =
              handle->rxRingBuffer[handle->rxRingBufferTail];
          if (static_cast<size_t>(handle->rxRingBufferTail) + 1U ==
              handle->rxRingBufferSize) {
            handle->rxRingBufferTail = 0U;
          } else {
            handle->rxRingBufferTail =
                static_cast<uint16_t>(handle->rxRingBufferTail + 1U);
          }
        }
      }

      if (bytes_to_receive != 0U) {
        handle->rxData = xfer->rxData + bytes_received;
        handle->rxDataSize = bytes_to_receive;
        handle->rxDataSizeAll = xfer->dataSize;
      } else {
        handle->rxState = kUsartRxIdle;
        sync_pending = PendingUsartCallback{
            .callback = handle->callback,
            .base = base,
            .handle = handle,
            .status = kStatus_USART_RxIdle,
            .user_data = handle->userData,
        };
      }
    } else {
      handle->rxData = xfer->rxData;
      handle->rxDataSize = bytes_to_receive;
      handle->rxDataSizeAll = bytes_to_receive;
    }

    if (receivedBytes != nullptr) {
      *receivedBytes = bytes_received;
    }
  }

  sync_pending.Invoke();
  return kStatus_Success;
}

void USART_TransferAbortReceive(USART_Type* base, usart_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(base);
  PW_CHECK_NOTNULL(handle);
  g_sdk.TouchPeripheralLocked(/*require_initialized=*/true);
  handle->rxDataSize = 0U;
  handle->rxState = kUsartRxIdle;
}

status_t USART_TransferCreateHandleDMA(USART_Type* base,
                                       usart_dma_handle_t* handle,
                                       usart_dma_transfer_callback_t callback,
                                       void* userData,
                                       dma_handle_t* txDmaHandle,
                                       dma_handle_t* rxDmaHandle) {
  std::lock_guard lock(g_sdk.mutex);
  if (base == nullptr || handle == nullptr) {
    return kStatus_InvalidArgument;
  }
  if (g_sdk.create_handle_status != kStatus_Success) {
    return g_sdk.create_handle_status;
  }
  *handle = usart_dma_handle_t{};
  handle->base = base;
  handle->callback = callback;
  handle->userData = userData;
  handle->txDmaHandle = txDmaHandle;
  handle->rxDmaHandle = rxDmaHandle;
  handle->txState = kUsartTxIdle;
  handle->rxState = kUsartRxIdle;

  g_sdk.handle_base = base;
  g_sdk.dma_handle = handle;
  return kStatus_Success;
}

status_t USART_TransferSendDMA(USART_Type*,
                               usart_dma_handle_t* handle,
                               usart_transfer_t* xfer) {
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->txDmaHandle);
  PW_CHECK_NOTNULL(xfer);
  PW_CHECK_NOTNULL(xfer->txData);
  PW_CHECK_UINT_GT(xfer->dataSize, 0u);
  PW_CHECK_UINT_LE(xfer->dataSize, DMA_MAX_TRANSFER_COUNT);

  pw::sync::ThreadNotification* notify = nullptr;
  {
    std::lock_guard lock(g_sdk.mutex);
    if (handle->txState == kUsartTxBusy) {
      return kStatus_USART_TxBusy;
    }

    handle->txState = kUsartTxBusy;
    handle->txDataSizeAll = xfer->dataSize;
    g_sdk.tx.active = true;
    g_sdk.tx_dma_enabled = true;
    g_sdk.tx.tx_data = xfer->txData;
    g_sdk.tx.transferred = 0;
    g_sdk.tx.remaining = xfer->dataSize;
    ++g_sdk.tx.start_count;
    const uint32_t tx_mask = ChannelBit(handle->txDmaHandle->channel);
    g_sdk.dma_active |= tx_mask;
    g_sdk.usart_regs.FIFOSTAT = 0U;

    const MockUsartSdk::TxStartBehavior behavior = g_sdk.next_tx_start_behavior;
    g_sdk.next_tx_start_behavior = MockUsartSdk::TxStartBehavior::kKeepActive;
    if (behavior != MockUsartSdk::TxStartBehavior::kKeepActive) {
      g_sdk.RecordTxBytesLocked(xfer->txData, xfer->dataSize);
      g_sdk.tx.transferred = xfer->dataSize;
      g_sdk.tx.remaining = 0;
      g_sdk.tx.active = false;
      g_sdk.dma_active &= ~tx_mask;
      g_sdk.tx_callback_pending = true;
      if (behavior ==
          MockUsartSdk::TxStartBehavior::kCompleteWithDmaIntAPending) {
        const uint8_t channel_index = DMA_CHANNEL_INDEX(
            handle->txDmaHandle->base, handle->txDmaHandle->channel);
        g_sdk.dma_inta |= ChannelBit(channel_index);
      } else if (behavior ==
                 MockUsartSdk::TxStartBehavior::kCompleteWithTxIdleIrqEnabled) {
        g_sdk.tx_dma_enabled = false;
        g_sdk.tx_idle_irq_enabled = true;
      } else if (behavior ==
                 MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle) {
        g_sdk.tx_dma_enabled = false;
        g_sdk.tx_idle_irq_enabled = false;
        handle->txState = kUsartTxIdle;
        g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
      }
    }

    if (g_sdk.tx_start_notification != nullptr &&
        (g_sdk.tx_start_expected_size == 0 ||
         g_sdk.tx_start_expected_size == xfer->dataSize)) {
      notify = g_sdk.tx_start_notification;
      g_sdk.tx_start_notification = nullptr;
      g_sdk.tx_start_expected_size = 0;
    }
  }
  if (notify != nullptr) {
    notify->release();
  }
  return kStatus_Success;
}

status_t USART_TransferReceiveDMA(USART_Type*,
                                  usart_dma_handle_t* handle,
                                  usart_transfer_t* xfer) {
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->rxDmaHandle);
  PW_CHECK_NOTNULL(xfer);
  PW_CHECK_NOTNULL(xfer->data);
  PW_CHECK_UINT_GT(xfer->dataSize, 0u);
  PW_CHECK_UINT_LE(xfer->dataSize, DMA_MAX_TRANSFER_COUNT);

  pw::sync::ThreadNotification* notify = nullptr;
  {
    std::lock_guard lock(g_sdk.mutex);
    if (handle->rxState == kUsartRxBusy) {
      return kStatus_USART_RxBusy;
    }

    handle->rxState = kUsartRxBusy;
    handle->rxDataSizeAll = xfer->dataSize;
    g_sdk.rx.active = true;
    g_sdk.rx.data = xfer->data;
    g_sdk.rx.transferred = 0;
    g_sdk.rx.remaining = xfer->dataSize;
    ++g_sdk.rx.start_count;
    g_sdk.dma_active |= ChannelBit(handle->rxDmaHandle->channel);

    if (g_sdk.rx_start_notification != nullptr &&
        (g_sdk.rx_start_expected_size == 0 ||
         g_sdk.rx_start_expected_size == xfer->dataSize)) {
      notify = g_sdk.rx_start_notification;
      g_sdk.rx_start_notification = nullptr;
      g_sdk.rx_start_expected_size = 0;
    }
  }
  if (notify != nullptr) {
    notify->release();
  }
  return kStatus_Success;
}

void USART_TransferAbortSendDMA(USART_Type*, usart_dma_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->txDmaHandle);
  g_sdk.tx.active = false;
  g_sdk.dma_active &= ~ChannelBit(handle->txDmaHandle->channel);
  handle->txState = kUsartTxIdle;
  g_sdk.usart_regs.FIFOSTAT = kTxFifoEmptyStat;
  ++g_sdk.tx_abort_count;
}

void USART_TransferAbortReceiveDMA(USART_Type*, usart_dma_handle_t* handle) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->rxDmaHandle);
  g_sdk.rx.active = false;
  g_sdk.dma_active &= ~ChannelBit(handle->rxDmaHandle->channel);
  handle->rxState = kUsartRxIdle;
}

status_t USART_TransferGetReceiveCountDMA(USART_Type*,
                                          usart_dma_handle_t* handle,
                                          uint32_t* count) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->rxDmaHandle);
  PW_CHECK_NOTNULL(count);
  if (handle->rxState == kUsartRxIdle) {
    return kStatus_NoTransferInProgress;
  }
  size_t remaining = g_sdk.rx.remaining;
  if (g_sdk.simulate_rx_remaining_rollover) {
    g_sdk.simulate_rx_remaining_rollover = false;
    remaining = DMA_MAX_TRANSFER_COUNT;
  }
  *count = static_cast<uint32_t>(handle->rxDataSizeAll - remaining);
  return kStatus_Success;
}

status_t USART_TransferGetSendCountDMA(USART_Type*,
                                       usart_dma_handle_t* handle,
                                       uint32_t* count) {
  std::lock_guard lock(g_sdk.mutex);
  PW_CHECK_NOTNULL(handle);
  PW_CHECK_NOTNULL(handle->txDmaHandle);
  PW_CHECK_NOTNULL(count);
  if (handle->txState == kUsartTxIdle) {
    return kStatus_NoTransferInProgress;
  }
  *count = static_cast<uint32_t>(handle->txDataSizeAll - g_sdk.tx.remaining);
  return kStatus_Success;
}

}  // extern "C"

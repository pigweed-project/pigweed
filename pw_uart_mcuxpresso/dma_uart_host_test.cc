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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "fsl_common.h"
#include "fsl_dma.h"
#include "fsl_inputmux.h"
#include "fsl_usart.h"
#include "mocks.h"
#include "pw_bytes/array.h"
#include "pw_bytes/span.h"
#include "pw_chrono/system_clock.h"
#include "pw_clock_tree/clock_tree.h"
#include "pw_dma_mcuxpresso/dma.h"
#include "pw_memory/no_destructor.h"
#include "pw_status/status.h"
#include "pw_status/status_with_size.h"
#include "pw_sync/thread_notification.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_uart_mcuxpresso/dma_uart.h"
#include "pw_unit_test/framework.h"

namespace pw::uart {

using test::MockUsartSdk;
using test::SdkMock;

namespace {

constexpr uint32_t kDefaultBaudRate = 115200;
constexpr uint32_t kAlternateBaudRate = 921600;
constexpr uint32_t kRxDmaChannel = 0;
constexpr uint32_t kTxDmaChannel = 1;
constexpr size_t kMaxDmaTransferCount = DMA_MAX_TRANSFER_COUNT - 1;
constexpr size_t kRingBufferSize = 4 * DMA_MAX_TRANSFER_COUNT;
constexpr size_t kSmallReadSize = 8;
constexpr size_t kSmallWriteSize = 8;
constexpr size_t kMultiChunkWriteSize = kMaxDmaTransferCount + 17;

constexpr chrono::SystemClock::duration kShortTimeout =
    chrono::SystemClock::for_at_least(std::chrono::milliseconds(1));
constexpr chrono::SystemClock::duration kChunkHandoffTimeout =
    chrono::SystemClock::for_at_least(std::chrono::milliseconds(50));

struct ReadThreadArgs {
  DmaUartMcuxpresso* uart = nullptr;
  ByteSpan rx;
  StatusWithSize result{Status::Unknown(), 0};
};

struct WriteThreadArgs {
  DmaUartMcuxpresso* uart = nullptr;
  ConstByteSpan tx;
  Status status = Status::Unknown();
};

void FillPattern(ByteSpan buffer, uint8_t seed) {
  for (size_t i = 0; i < buffer.size(); ++i) {
    buffer[i] = static_cast<std::byte>((seed + i) & 0xFFu);
  }
}

// McuxpressoDmaChannel enforces static lifetime after Init(), so keep a single
// controller and channel pair alive for the process.
struct StaticDmaChannels {
  dma::McuxpressoDmaController controller;
  dma::McuxpressoDmaChannel rx_channel;
  dma::McuxpressoDmaChannel tx_channel;

  StaticDmaChannels()
      : controller(SdkMock().dma_base_address()),
        rx_channel(controller.GetChannel(kRxDmaChannel)),
        tx_channel(controller.GetChannel(kTxDmaChannel)) {
    controller.Init().IgnoreError();
    rx_channel.Init();
    tx_channel.Init();
  }
};

StaticDmaChannels& DmaChannels() {
  static NoDestructor<StaticDmaChannels> channels;
  return *channels;
}

class MockClock final : public clock_tree::ClockSourceNonBlocking {
 private:
  Status DoEnable() override {
    SdkMock().SetClockEnabled(/*enabled=*/true);
    return OkStatus();
  }
  Status DoDisable() override {
    SdkMock().SetClockEnabled(/*enabled=*/false);
    return OkStatus();
  }
};

class DmaUartHostTest : public ::testing::Test {
 protected:
  void SetUp() override {
    DmaChannels();
    sdk_.Reset();
    ring_buffer_.fill(std::byte{0});
    InitUart(MakeConfig());
  }

  void TearDown() override {
    uart_.reset();
    EXPECT_FALSE(sdk_.clock_violation());
    EXPECT_FALSE(sdk_.deinit_violation());
    EXPECT_FALSE(sdk_.usart_initialized());
    EXPECT_EQ(clock_.ref_count(), 0u);
  }

  DmaUartMcuxpresso::Config MakeConfig() {
    auto& dma = DmaChannels();
    return DmaUartMcuxpresso::Config{
        .usart_base = sdk_.usart_base(),
        .baud_rate = kDefaultBaudRate,
        .flow_control = false,
        .parity = kUSART_ParityDisabled,
        .stop_bits = kUSART_OneStopBit,
        .rx_dma_ch = dma.rx_channel,
        .tx_dma_ch = dma.tx_channel,
        .rx_input_mux_dmac_ch_request_en =
            kINPUTMUX_Flexcomm0RxToDmac0Ch0RequestEna,
        .tx_input_mux_dmac_ch_request_en =
            kINPUTMUX_Flexcomm0TxToDmac0Ch1RequestEna,
        .buffer = ByteSpan(ring_buffer_),
        .clock_tree_element = &clock_,
    };
  }

  void InitUart(const DmaUartMcuxpresso::Config& config) {
    uart_.reset();
    uart_.emplace(config);
  }

  MockUsartSdk& sdk_ = SdkMock();
  MockClock clock_;
  std::array<std::byte, kRingBufferSize> ring_buffer_{};
  std::optional<DmaUartMcuxpresso> uart_;
};

TEST_F(DmaUartHostTest, EnableDisableLifecycle) {
  PW_TEST_ASSERT_OK(uart_->Enable());
  EXPECT_TRUE(sdk_.usart_initialized());
  EXPECT_TRUE(sdk_.rx_dma_active());
  EXPECT_TRUE(sdk_.dma_channel_enabled(kRxDmaChannel));
  EXPECT_TRUE(sdk_.dma_channel_enabled(kTxDmaChannel));
  EXPECT_EQ(clock_.ref_count(), 1u);

  PW_TEST_ASSERT_OK(uart_->Disable());
  EXPECT_FALSE(sdk_.usart_initialized());
  EXPECT_FALSE(sdk_.rx_dma_active());
  EXPECT_FALSE(sdk_.dma_channel_enabled(kRxDmaChannel));
  EXPECT_FALSE(sdk_.dma_channel_enabled(kTxDmaChannel));
  EXPECT_EQ(clock_.ref_count(), 0u);
}

TEST_F(DmaUartHostTest, EnableRejectsNullUsartBase) {
  DmaUartMcuxpresso::Config config = MakeConfig();
  config.usart_base = nullptr;
  InitUart(config);

  EXPECT_EQ(uart_->Enable(), Status::InvalidArgument());
}

TEST_F(DmaUartHostTest, EnableRejectsZeroBaudRate) {
  DmaUartMcuxpresso::Config config = MakeConfig();
  config.baud_rate = 0;
  InitUart(config);

  EXPECT_EQ(uart_->Enable(), Status::InvalidArgument());
}

TEST_F(DmaUartHostTest, EnablePropagatesUsartInitFailure) {
  sdk_.SetInitStatus(kStatus_Fail);

  EXPECT_EQ(uart_->Enable(), Status::Internal());
  EXPECT_EQ(clock_.ref_count(), 0u);
}

TEST_F(DmaUartHostTest, ReadWhileDisabledReturnsFailedPrecondition) {
  std::array<std::byte, kSmallReadSize> rx{};
  StatusWithSize result = uart_->ReadExactly(rx);
  EXPECT_EQ(result.status(), Status::FailedPrecondition());
  EXPECT_EQ(result.size(), 0u);
}

TEST_F(DmaUartHostTest, SetBaudRateUpdatesUsartAndValidatesInput) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  EXPECT_EQ(uart_->SetBaudRate(0), Status::InvalidArgument());
  PW_TEST_EXPECT_OK(uart_->SetBaudRate(kAlternateBaudRate));
  EXPECT_EQ(sdk_.baud_rate(), kAlternateBaudRate);

  sdk_.SetBaudRateStatus(kStatus_USART_BaudrateNotSupport);
  EXPECT_EQ(uart_->SetBaudRate(kDefaultBaudRate), Status::InvalidArgument());
}

TEST_F(DmaUartHostTest, SetFlowControlTogglesCts) {
  PW_TEST_ASSERT_OK(uart_->Enable());
  EXPECT_FALSE(sdk_.cts_enabled());

  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/true));
  EXPECT_TRUE(sdk_.cts_enabled());

  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/false));
  EXPECT_FALSE(sdk_.cts_enabled());
}

TEST_F(DmaUartHostTest, ReadExactlyCopiesInFlightBytes) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  constexpr auto kPayload = bytes::Array<0x11, 0x22, 0x33, 0x44, 0x55>();
  sdk_.DeliverRxBytes(kPayload);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), kPayload.size());

  std::array<std::byte, kPayload.size()> rx{};
  StatusWithSize result = uart_->ReadExactly(rx);
  PW_TEST_ASSERT_OK(result.status());
  EXPECT_EQ(result.size(), kPayload.size());
  EXPECT_EQ(rx, kPayload);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);
}

TEST_F(DmaUartHostTest, ReadWrapsAroundRingBuffer) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  // Advance read and write indices close to the end of the ring buffer.
  constexpr size_t kAdvanceBytes = kRingBufferSize - (kSmallReadSize / 2);
  std::array<std::byte, kAdvanceBytes> prefix{};
  FillPattern(prefix, /*seed=*/0x10);
  sdk_.DeliverRxBytes(prefix);

  std::array<std::byte, kAdvanceBytes> drained{};
  StatusWithSize drain_result = uart_->ReadExactly(drained);
  PW_TEST_ASSERT_OK(drain_result.status());
  EXPECT_EQ(drain_result.size(), kAdvanceBytes);
  EXPECT_EQ(drained, prefix);

  // Write a payload that crosses the end of the ring buffer back to index 0.
  std::array<std::byte, kSmallReadSize> wrapped_payload{};
  FillPattern(wrapped_payload, /*seed=*/0xA0);
  sdk_.DeliverRxBytes(wrapped_payload);

  std::array<std::byte, kSmallReadSize> rx{};
  StatusWithSize result = uart_->ReadExactly(rx);
  PW_TEST_ASSERT_OK(result.status());
  EXPECT_EQ(result.size(), wrapped_payload.size());
  EXPECT_EQ(rx, wrapped_payload);
}

TEST_F(DmaUartHostTest, ReadBlocksUntilBytesArrive) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  constexpr auto kPayload =
      bytes::Array<0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08>();
  std::array<std::byte, kPayload.size()> rx{};
  ReadThreadArgs args{.uart = &*uart_, .rx = rx};

  sync::ThreadNotification dma_rearmed;
  sdk_.NotifyOnNextRxStart(dma_rearmed, kPayload.size());

  thread::test::TestThreadContext context;
  Thread reader(context.options(),
                [&args]() { args.result = args.uart->ReadExactly(args.rx); });

  dma_rearmed.acquire();
  sdk_.DeliverRxBytes(kPayload);
  reader.join();

  PW_TEST_ASSERT_OK(args.result.status());
  EXPECT_EQ(args.result.size(), kPayload.size());
  EXPECT_EQ(rx, kPayload);
}

TEST_F(DmaUartHostTest, TryReadReturnsDeadlineExceededWhenNoDataArrives) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallReadSize> rx{};
  StatusWithSize result = uart_->TryReadExactlyFor(rx, kShortTimeout);
  EXPECT_EQ(result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(result.size(), 0u);
}

TEST_F(DmaUartHostTest, ReadReturnsDataLossOnRingBufferOverflow) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kRingBufferSize + 1> overflow_data{};
  FillPattern(overflow_data, /*seed=*/0x20);
  sdk_.DeliverRxBytes(overflow_data);

  EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);

  std::array<std::byte, kSmallReadSize> rx{};
  StatusWithSize result = uart_->ReadExactly(rx);
  EXPECT_EQ(result.status(), Status::DataLoss());
  EXPECT_EQ(result.size(), 0u);
}

TEST_F(DmaUartHostTest, WriteTransmitsMultipleDmaChunks) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kMultiChunkWriteSize> tx{};
  FillPattern(tx, /*seed=*/0x40);
  WriteThreadArgs args{.uart = &*uart_, .tx = tx};

  sync::ThreadNotification chunk1_started;
  sync::ThreadNotification chunk2_started;
  sdk_.NotifyOnNextTxStart(chunk1_started, kMaxDmaTransferCount);

  thread::test::TestThreadContext context;
  Thread writer(context.options(),
                [&args]() { args.status = args.uart->Write(args.tx); });

  chunk1_started.acquire();
  sdk_.NotifyOnNextTxStart(chunk2_started, tx.size() - kMaxDmaTransferCount);
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());

  chunk2_started.acquire();
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  writer.join();

  PW_TEST_ASSERT_OK(args.status);
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  ConstByteSpan transmitted = sdk_.transmitted_bytes();
  ASSERT_EQ(transmitted.size(), tx.size());
  for (size_t i = 0; i < tx.size(); ++i) {
    EXPECT_EQ(transmitted[i], tx[i]);
  }
}

TEST_F(DmaUartHostTest, ClearPendingReceiveBytesDiscardsCompletedData) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kMaxDmaTransferCount> stale{};
  FillPattern(stale, /*seed=*/0x30);
  sdk_.DeliverRxBytes(stale);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), stale.size());

  PW_TEST_ASSERT_OK(uart_->ClearPendingReceiveBytes());
  EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);

  constexpr auto kFresh = bytes::Array<0xDE, 0xAD, 0xBE, 0xEF>();
  sdk_.DeliverRxBytes(kFresh);

  std::array<std::byte, kFresh.size()> rx{};
  StatusWithSize result = uart_->ReadExactly(rx);
  PW_TEST_ASSERT_OK(result.status());
  EXPECT_EQ(result.size(), kFresh.size());
  EXPECT_EQ(rx, kFresh);
}

TEST_F(DmaUartHostTest,
       ClearPendingReceiveBytesWhileReadActiveReturnsFailedPrecondition) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  constexpr auto kPayload =
      bytes::Array<0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80>();
  std::array<std::byte, kPayload.size()> rx{};
  ReadThreadArgs args{.uart = &*uart_, .rx = rx};

  sync::ThreadNotification dma_rearmed;
  sdk_.NotifyOnNextRxStart(dma_rearmed, kPayload.size());

  thread::test::TestThreadContext context;
  Thread reader(context.options(),
                [&args]() { args.result = args.uart->ReadExactly(args.rx); });

  dma_rearmed.acquire();
  EXPECT_EQ(uart_->ClearPendingReceiveBytes(), Status::FailedPrecondition());

  sdk_.DeliverRxBytes(kPayload);
  reader.join();

  PW_TEST_ASSERT_OK(args.result.status());
  EXPECT_EQ(rx, kPayload);
}

TEST_F(DmaUartHostTest,
       TryWriteForTimeoutIgnoresLateIntermediateChunkCallback) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  StatusWithSize write_result(Status::Unknown(), 0);
  {
    std::array<std::byte, kMultiChunkWriteSize> tx{};
    FillPattern(tx, /*seed=*/0x80);
    // Model an SMP TX completion ISR that completed chunk 1 and marked the SDK
    // handle idle before waiting on interrupt_lock_.
    sdk_.SetNextTxStartBehavior(
        MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle);
    write_result =
        uart_->TryWriteFor(tx, chrono::SystemClock::duration::zero());
  }

  EXPECT_EQ(write_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(write_result.size(), 0u);
  EXPECT_FALSE(sdk_.tx_dma_active());
  EXPECT_EQ(sdk_.tx_transfer_count(), 1u);

  // The late chunk-1 callback arrives after TryWriteFor aborted and returned.
  // It must not start chunk 2 from the caller's expired buffer.
  sdk_.InvokePendingTxCallback();
  ASSERT_FALSE(sdk_.tx_dma_active());
  ASSERT_EQ(sdk_.tx_transfer_count(), 1u);

  // A subsequent write must still work cleanly.
  sdk_.ClearTransmittedBytes();
  constexpr auto kNext = bytes::Array<0xA1, 0xA2, 0xA3, 0xA4>();
  WriteThreadArgs next_args{.uart = &*uart_, .tx = kNext};
  sync::ThreadNotification next_started;
  sdk_.NotifyOnNextTxStart(next_started, kNext.size());

  thread::test::TestThreadContext next_context;
  Thread next_writer(next_context.options(), [&next_args]() {
    next_args.status = next_args.uart->Write(next_args.tx);
  });
  next_started.acquire();
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  next_writer.join();

  PW_TEST_ASSERT_OK(next_args.status);
  ConstByteSpan transmitted = sdk_.transmitted_bytes();
  ASSERT_EQ(transmitted.size(), kNext.size());
  for (size_t i = 0; i < kNext.size(); ++i) {
    EXPECT_EQ(transmitted[i], kNext[i]);
  }
}

TEST_F(DmaUartHostTest, TryWriteForTimeoutIgnoresLateFinalChunkCallback) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallWriteSize> tx1{};
  FillPattern(tx1, /*seed=*/0x90);
  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle);
  StatusWithSize write1_result =
      uart_->TryWriteFor(tx1, chrono::SystemClock::duration::zero());

  EXPECT_EQ(write1_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(write1_result.size(), 0u);

  // Late callback for the final chunk must not release tx_data_.notification.
  sdk_.InvokePendingTxCallback();
  EXPECT_FALSE(sdk_.tx_dma_active());

  // Start a second write without completing it; if the notification was
  // poisoned, TryWriteFor would return OkStatus while DMA is still active.
  std::array<std::byte, kSmallWriteSize> tx2{};
  FillPattern(tx2, /*seed=*/0x98);
  StatusWithSize write2_result =
      uart_->TryWriteFor(tx2, chrono::SystemClock::duration::zero());
  EXPECT_EQ(write2_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(write2_result.size(), 0u);
  EXPECT_FALSE(sdk_.tx_dma_active());
}

TEST_F(DmaUartHostTest, TryWriteForTimeoutDisablesTxDmaAndTxIdleInterrupt) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallWriteSize> tx{};
  FillPattern(tx, /*seed=*/0xA0);
  // Model DMA finishing into the TX FIFO and enabling TXIDLEEN while the FIFO
  // is still draining (e.g. stalled by CTS flow control).
  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithTxIdleIrqEnabled);
  StatusWithSize write_result =
      uart_->TryWriteFor(tx, chrono::SystemClock::duration::zero());

  EXPECT_EQ(write_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.tx_abort_count(), 1u);
  EXPECT_FALSE(sdk_.tx_dma_enabled());
  EXPECT_FALSE(sdk_.tx_idle_irq_enabled());
  EXPECT_FALSE(sdk_.FireTxIdleIrqIfEnabled());
}

TEST_F(DmaUartHostTest, TryWriteForTimeoutClearsPendingTxDmaInterrupt) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallWriteSize> tx{};
  FillPattern(tx, /*seed=*/0xA8);
  // Model TX DMA latching INTA just before abort runs (before DMA_IRQHandle()
  // invokes USART_TransferSendDMACallback()).
  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithDmaIntAPending);
  StatusWithSize write_result =
      uart_->TryWriteFor(tx, chrono::SystemClock::duration::zero());

  EXPECT_EQ(write_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.tx_abort_count(), 1u);
  EXPECT_FALSE(sdk_.tx_dma_enabled());
  EXPECT_FALSE(sdk_.tx_dma_inta_pending());
  EXPECT_FALSE(sdk_.FirePendingTxDmaIntAIrq());
  EXPECT_FALSE(sdk_.tx_idle_irq_enabled());
  EXPECT_FALSE(sdk_.FireTxIdleIrqIfEnabled());
}

TEST_F(DmaUartHostTest, TryWriteForIgnoresStaleCallbackAfterNextWriteStarts) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallWriteSize> tx1{};
  FillPattern(tx1, /*seed=*/0xB0);
  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle);
  StatusWithSize write1_result =
      uart_->TryWriteFor(tx1, chrono::SystemClock::duration::zero());
  EXPECT_EQ(write1_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.tx_transfer_count(), 1u);

  // Start a multi-chunk second write whose first chunk finishes its DMA copy
  // (DMA_GetRemainingBytes() == 0) while the TX idle IRQ is still pending
  // (handle->txState == kUsartTxBusy), so only the
  // USART_TransferGetSendCountDMA guard blocks tx1's stale SMP callback.
  sdk_.ClearTransmittedBytes();
  std::array<std::byte, kMultiChunkWriteSize> tx2{};
  FillPattern(tx2, /*seed=*/0xB8);
  WriteThreadArgs write2_args{.uart = &*uart_, .tx = tx2};

  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithTxIdleIrqEnabled);
  sync::ThreadNotification tx2_started;
  sdk_.NotifyOnNextTxStart(tx2_started, kMaxDmaTransferCount);

  thread::test::TestThreadContext context2;
  Thread writer2(context2.options(), [&write2_args]() {
    write2_args.status = write2_args.uart->Write(write2_args.tx);
  });

  tx2_started.acquire();
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  EXPECT_TRUE(sdk_.tx_idle_irq_enabled());

  // Stale callback from tx1 must not advance tx2 to chunk 2 while tx2's
  // transfer handle is still busy.
  sdk_.InvokePendingTxCallback(/*clobber_tx_state=*/false);
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  EXPECT_TRUE(sdk_.tx_idle_irq_enabled());

  // Complete chunk 1 via the TX idle IRQ, which starts chunk 2, then complete
  // chunk 2 via DMA completion.
  EXPECT_TRUE(sdk_.FireTxIdleIrqIfEnabled());
  EXPECT_EQ(sdk_.tx_transfer_count(), 3u);
  EXPECT_TRUE(sdk_.tx_dma_active());

  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  writer2.join();

  PW_TEST_ASSERT_OK(write2_args.status);
  ConstByteSpan transmitted = sdk_.transmitted_bytes();
  ASSERT_EQ(transmitted.size(), tx2.size());
  for (size_t i = 0; i < tx2.size(); ++i) {
    EXPECT_EQ(transmitted[i], tx2[i]);
  }
}

TEST_F(DmaUartHostTest,
       TryWriteForIgnoresStaleCallbackWhenNextDmaHasRemainingBytes) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kSmallWriteSize> tx1{};
  FillPattern(tx1, /*seed=*/0xC0);
  sdk_.SetNextTxStartBehavior(
      MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle);
  StatusWithSize write1_result =
      uart_->TryWriteFor(tx1, chrono::SystemClock::duration::zero());
  EXPECT_EQ(write1_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(sdk_.tx_transfer_count(), 1u);

  sdk_.ClearTransmittedBytes();
  std::array<std::byte, kMultiChunkWriteSize> tx2{};
  FillPattern(tx2, /*seed=*/0xC8);
  WriteThreadArgs write2_args{.uart = &*uart_, .tx = tx2};

  sync::ThreadNotification tx2_started;
  sdk_.NotifyOnNextTxStart(tx2_started, kMaxDmaTransferCount);

  thread::test::TestThreadContext context2;
  Thread writer2(context2.options(), [&write2_args]() {
    write2_args.status = write2_args.uart->Write(write2_args.tx);
  });

  tx2_started.acquire();
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  EXPECT_TRUE(sdk_.tx_dma_active());

  // Model an SMP USART_TransferDMAHandleIRQ() overwriting handle->txState to
  // idle while tx2's first-chunk DMA channel still has remaining bytes. Only
  // the DMA_GetRemainingBytes guard blocks advancing to chunk 2.
  sdk_.InvokePendingTxCallback(/*clobber_tx_state=*/true);
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  EXPECT_TRUE(sdk_.tx_dma_active());

  // Complete chunk 1 (which synchronously starts chunk 2), then chunk 2.
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  EXPECT_EQ(sdk_.tx_transfer_count(), 3u);
  EXPECT_TRUE(sdk_.tx_dma_active());

  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  writer2.join();

  PW_TEST_ASSERT_OK(write2_args.status);
  ConstByteSpan transmitted = sdk_.transmitted_bytes();
  ASSERT_EQ(transmitted.size(), tx2.size());
  for (size_t i = 0; i < tx2.size(); ++i) {
    EXPECT_EQ(transmitted[i], tx2[i]);
  }
}

TEST_F(DmaUartHostTest,
       TryWriteForTimeoutAfterFirstChunkReturnsCompletedBytes) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  std::array<std::byte, kMultiChunkWriteSize> tx{};
  FillPattern(tx, /*seed=*/0x88);
  struct TryWriteArgs {
    DmaUartMcuxpresso* uart = nullptr;
    ConstByteSpan tx;
    StatusWithSize result{Status::Unknown(), 0};
  };
  TryWriteArgs write_args{.uart = &*uart_, .tx = tx};

  sync::ThreadNotification chunk1_started;
  sdk_.NotifyOnNextTxStart(chunk1_started, kMaxDmaTransferCount);

  thread::test::TestThreadContext context;
  Thread writer(context.options(), [&write_args]() {
    write_args.result =
        write_args.uart->TryWriteFor(write_args.tx, kChunkHandoffTimeout);
  });

  chunk1_started.acquire();
  const bool chunk1_completed = sdk_.CompleteTxDmaTransfer();

  // Let chunk 2 time out without completing.
  writer.join();

  ASSERT_TRUE(chunk1_completed);
  EXPECT_EQ(sdk_.tx_transfer_count(), 2u);
  EXPECT_EQ(write_args.result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(write_args.result.size(), kMaxDmaTransferCount);
  EXPECT_FALSE(sdk_.tx_dma_active());
  EXPECT_EQ(sdk_.tx_abort_count(), 1u);
}

TEST_F(DmaUartHostTest, TryWriteForSynchronizesWithConcurrentTxIsr) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  constexpr size_t kConcurrentIterations = 64;
  std::array<std::byte, kMultiChunkWriteSize> multi_chunk_tx{};
  FillPattern(multi_chunk_tx, /*seed=*/0xD0);
  std::array<std::byte, kSmallWriteSize> single_chunk_tx{};
  FillPattern(single_chunk_tx, /*seed=*/0xD8);

  struct IsrArgs {
    MockUsartSdk* sdk = nullptr;
    sync::ThreadNotification tx_started;
    sync::ThreadNotification iteration_done;
    std::atomic<bool> stop{false};
  };
  IsrArgs isr_args;
  isr_args.sdk = &sdk_;

  thread::test::TestThreadContext context;
  Thread isr(context.options(), [&isr_args]() {
    while (true) {
      isr_args.tx_started.acquire();
      if (isr_args.stop.load(std::memory_order_acquire)) {
        break;
      }
      while (isr_args.sdk->CompleteTxDmaTransfer()) {
      }
      isr_args.iteration_done.release();
    }
  });

  for (size_t i = 0; i < kConcurrentIterations; ++i) {
    ConstByteSpan tx = (i % 2 == 0) ? ConstByteSpan(multi_chunk_tx)
                                    : ConstByteSpan(single_chunk_tx);
    sdk_.ClearTransmittedBytes();
    sdk_.NotifyOnNextTxStart(isr_args.tx_started);
    StatusWithSize result =
        uart_->TryWriteFor(tx, chrono::SystemClock::duration::zero());
    isr_args.iteration_done.acquire();

    EXPECT_FALSE(sdk_.tx_dma_active());
    if (result.ok()) {
      EXPECT_EQ(result.size(), tx.size());
    } else {
      EXPECT_EQ(result.status(), Status::DeadlineExceeded());
      EXPECT_LT(result.size(), tx.size());
    }
  }

  isr_args.stop.store(true, std::memory_order_release);
  isr_args.tx_started.release();
  isr.join();

  // Ensure no stale completion notification was left behind.
  std::array<std::byte, kSmallWriteSize> probe{};
  FillPattern(probe, /*seed=*/0xE0);
  StatusWithSize probe_result =
      uart_->TryWriteFor(probe, chrono::SystemClock::duration::zero());
  EXPECT_EQ(probe_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(probe_result.size(), 0u);
  EXPECT_FALSE(sdk_.tx_dma_active());
}

TEST_F(DmaUartHostTest, TryWriteForIgnoresStaleCallbackAfterCompletedWrite) {
  PW_TEST_ASSERT_OK(uart_->Enable());

  // Abort tx1 while leaving a pending stale TX callback.
  {
    std::array<std::byte, kSmallWriteSize> tx1{};
    FillPattern(tx1, /*seed=*/0xE1);
    sdk_.SetNextTxStartBehavior(
        MockUsartSdk::TxStartBehavior::kCompleteWithHandleIdle);
    StatusWithSize tx1_result =
        uart_->TryWriteFor(tx1, chrono::SystemClock::duration::zero());
    EXPECT_EQ(tx1_result.status(), Status::DeadlineExceeded());
  }

  // Complete a normal single-chunk Write(tx2) so tx_data_.active is cleared by
  // TxRxCompletionCallback() rather than by the timeout abort path.
  std::array<std::byte, kSmallWriteSize> tx2{};
  FillPattern(tx2, /*seed=*/0xE2);
  sdk_.ClearTransmittedBytes();

  struct WriteArgs {
    DmaUartMcuxpresso* uart = nullptr;
    ConstByteSpan data;
    Status result = Status::Unknown();
  };
  WriteArgs args{.uart = &*uart_, .data = tx2};

  sync::ThreadNotification tx2_started;
  sdk_.NotifyOnNextTxStart(tx2_started);

  thread::test::TestThreadContext context;
  Thread writer(context.options(),
                [&args]() { args.result = args.uart->Write(args.data); });

  tx2_started.acquire();
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  writer.join();

  PW_TEST_ASSERT_OK(args.result);
  ASSERT_EQ(sdk_.transmitted_bytes().size(), tx2.size());
  EXPECT_TRUE(
      std::equal(tx2.begin(), tx2.end(), sdk_.transmitted_bytes().begin()));

  // Fire the stale tx1 callback now that tx2 finished normally; it must be
  // ignored and must not release a spurious notification.
  sdk_.InvokePendingTxCallback();

  std::array<std::byte, kSmallWriteSize> probe{};
  FillPattern(probe, /*seed=*/0xE3);
  StatusWithSize probe_result =
      uart_->TryWriteFor(probe, chrono::SystemClock::duration::zero());
  EXPECT_EQ(probe_result.status(), Status::DeadlineExceeded());
  EXPECT_EQ(probe_result.size(), 0u);
  EXPECT_FALSE(sdk_.tx_dma_active());
}

TEST_F(DmaUartHostTest, WriteSucceedsAfterDisableAndEnable) {
  PW_TEST_ASSERT_OK(uart_->Enable());
  PW_TEST_ASSERT_OK(uart_->Disable());
  PW_TEST_ASSERT_OK(uart_->Enable());

  // Without draining tx_data_.notification in UsartDmaTxData::Init(), the
  // permit released by Deinit() makes TryWriteFor() return OkStatus() while TX
  // DMA stays active instead of timing out and aborting.
  std::array<std::byte, kSmallWriteSize> tx1{};
  FillPattern(tx1, /*seed=*/0xF1);
  StatusWithSize probe =
      uart_->TryWriteFor(tx1, chrono::SystemClock::duration::zero());
  EXPECT_EQ(probe.status(), Status::DeadlineExceeded());
  EXPECT_EQ(probe.size(), 0u);
  EXPECT_FALSE(sdk_.tx_dma_active());

  // A subsequent normal Write() completes cleanly via TX DMA.
  std::array<std::byte, kSmallWriteSize> tx2{};
  FillPattern(tx2, /*seed=*/0xF2);
  sdk_.ClearTransmittedBytes();

  struct WriteArgs {
    DmaUartMcuxpresso* uart = nullptr;
    ConstByteSpan data;
    Status result = Status::Unknown();
  };
  WriteArgs args{.uart = &*uart_, .data = tx2};
  sync::ThreadNotification tx_started;
  sdk_.NotifyOnNextTxStart(tx_started);

  thread::test::TestThreadContext context;
  Thread writer(context.options(),
                [&args]() { args.result = args.uart->Write(args.data); });

  tx_started.acquire();
  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  writer.join();

  PW_TEST_ASSERT_OK(args.result);
  ASSERT_EQ(sdk_.transmitted_bytes().size(), tx2.size());
  EXPECT_TRUE(
      std::equal(tx2.begin(), tx2.end(), sdk_.transmitted_bytes().begin()));
}

}  // namespace
}  // namespace pw::uart

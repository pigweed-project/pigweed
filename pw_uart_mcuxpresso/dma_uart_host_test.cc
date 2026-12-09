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

#include <array>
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
constexpr size_t kMultiChunkWriteSize = kMaxDmaTransferCount + 17;

constexpr chrono::SystemClock::duration kShortTimeout =
    chrono::SystemClock::for_at_least(std::chrono::milliseconds(1));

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

}  // namespace
}  // namespace pw::uart

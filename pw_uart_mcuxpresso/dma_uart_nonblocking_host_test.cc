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

// Host unit tests for DmaUartMcuxpressoNonBlocking against a scripted
// MCUXpresso USART+DMA SDK mock.

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "fsl_dma.h"
#include "fsl_inputmux.h"
#include "fsl_usart_dma.h"
#include "mocks.h"
#include "pw_bytes/array.h"
#include "pw_bytes/span.h"
#include "pw_dma_mcuxpresso/dma.h"
#include "pw_memory/no_destructor.h"
#include "pw_status/status.h"
#include "pw_status/status_with_size.h"
#include "pw_sync/thread_notification.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_uart_mcuxpresso/dma_uart_nonblocking.h"
#include "pw_unit_test/framework.h"

namespace pw::uart {
namespace {

constexpr uint32_t kDefaultBaudRate = 115200;
constexpr uint32_t kUpdatedBaudRate = 921600;
constexpr uint32_t kRxDmaChannel = 0;
constexpr uint32_t kTxDmaChannel = 1;
constexpr size_t kRingBufferSize = 64;
constexpr size_t kMaxDmaChunkSize = DMA_MAX_TRANSFER_COUNT - 1;

struct ReadCapture {
  bool called = false;
  Status status = Status::Unknown();
  ConstByteSpan span;
};

struct WriteCapture {
  bool called = false;
  StatusWithSize result;
};

struct FlushCapture {
  bool called = false;
  Status status = Status::Unknown();
};

// McuxpressoDmaChannel enforces static lifetime after Init(), so keep a single
// controller and channel pair alive for the process.
struct StaticDmaChannels {
  dma::McuxpressoDmaController controller;
  dma::McuxpressoDmaChannel rx_channel;
  dma::McuxpressoDmaChannel tx_channel;

  StaticDmaChannels()
      : controller(test::SdkMock().dma_base_address()),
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

class DmaUartNonBlockingHostTest : public ::testing::Test {
 protected:
  void SetUp() override {
    DmaChannels();
    sdk_.Reset();
    ring_buffer_.fill(std::byte{0});
    uart_.emplace(MakeConfig());
    PW_TEST_ASSERT_OK(uart_->Enable());
  }

  void TearDown() override {
    uart_.reset();
    EXPECT_FALSE(sdk_.usart_initialized());
    EXPECT_FALSE(sdk_.rx_dma_active());
    EXPECT_FALSE(sdk_.tx_dma_active());
  }

  DmaUartMcuxpressoNonBlocking::Config MakeConfig() {
    auto& dma = DmaChannels();
    return DmaUartMcuxpressoNonBlocking::Config{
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
    };
  }

  test::MockUsartSdk& sdk_ = test::SdkMock();
  std::array<std::byte, kRingBufferSize> ring_buffer_{};
  std::optional<DmaUartMcuxpressoNonBlocking> uart_;
};

TEST_F(DmaUartNonBlockingHostTest, DisabledRejectsReadAndWrite) {
  PW_TEST_ASSERT_OK(uart_->Disable());
  EXPECT_FALSE(sdk_.usart_initialized());

  std::array<std::byte, 4> rx_buffer{};
  constexpr auto kTxData = bytes::Array<0x01, 0x02>();

  EXPECT_EQ(uart_->ReadExactly(rx_buffer, [](Status, ConstByteSpan) {}),
            Status::FailedPrecondition());
  EXPECT_EQ(uart_->Write(kTxData, [](StatusWithSize) {}),
            Status::FailedPrecondition());
}

TEST_F(DmaUartNonBlockingHostTest, ReadRejectsInvalidArguments) {
  std::array<std::byte, 4> rx_buffer{};

  EXPECT_EQ(uart_->ReadAtLeast(
                rx_buffer, /*min_bytes=*/0, [](Status, ConstByteSpan) {}),
            Status::InvalidArgument());
  EXPECT_EQ(uart_->ReadAtLeast(rx_buffer,
                               /*min_bytes=*/rx_buffer.size() + 1,
                               [](Status, ConstByteSpan) {}),
            Status::InvalidArgument());
  EXPECT_EQ(uart_->ReadExactly(ByteSpan(), [](Status, ConstByteSpan) {}),
            Status::InvalidArgument());
}

TEST_F(DmaUartNonBlockingHostTest, WriteRejectsEmptyBuffer) {
  EXPECT_EQ(uart_->Write(ConstByteSpan(), [](StatusWithSize) {}),
            Status::InvalidArgument());
}

TEST_F(DmaUartNonBlockingHostTest, AsyncReadCompletesFromUserBufferDma) {
  constexpr auto kIncoming = bytes::Array<0x11, 0x22, 0x33, 0x44>();
  std::array<std::byte, kIncoming.size()> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(uart_->ReadExactly(
      rx_buffer, [&capture](Status status, ConstByteSpan buffer) {
        capture.called = true;
        capture.status = status;
        capture.span = buffer;
      }));
  EXPECT_FALSE(capture.called);

  sdk_.DeliverRxBytes(kIncoming);

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  EXPECT_EQ(capture.span.data(), rx_buffer.data());
  EXPECT_EQ(capture.span.size(), kIncoming.size());
  EXPECT_TRUE(
      std::equal(kIncoming.begin(), kIncoming.end(), rx_buffer.begin()));
}

TEST_F(DmaUartNonBlockingHostTest,
       AsyncReadCombinesPartialRingBufferAndUserBufferDma) {
  constexpr auto kRingPrefix = bytes::Array<0x01, 0x02, 0x03>();
  constexpr auto kUserSuffix = bytes::Array<0x04, 0x05, 0x06, 0x07>();
  constexpr size_t kTotalBytes = kRingPrefix.size() + kUserSuffix.size();

  // Deliver fewer bytes than min_bytes into the active ring-buffer DMA so
  // DoRead aborts the ring DMA, copies the prefix, and DMAs the remainder into
  // the user buffer.
  sdk_.DeliverRxBytes(kRingPrefix);

  std::array<std::byte, kTotalBytes> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kTotalBytes,
                         [&capture](Status status, ConstByteSpan buffer) {
                           capture.called = true;
                           capture.status = status;
                           capture.span = buffer;
                         }));
  EXPECT_FALSE(capture.called);

  sdk_.DeliverRxBytes(kUserSuffix);

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  EXPECT_EQ(capture.span.data(), rx_buffer.data());
  EXPECT_EQ(capture.span.size(), kTotalBytes);
  EXPECT_TRUE(
      std::equal(kRingPrefix.begin(), kRingPrefix.end(), rx_buffer.begin()));
  EXPECT_TRUE(std::equal(kUserSuffix.begin(),
                         kUserSuffix.end(),
                         rx_buffer.begin() + kRingPrefix.size()));
}

TEST_F(DmaUartNonBlockingHostTest,
       AsyncReadExceedingMaxDmaTransferUsesMultipleChunks) {
  constexpr size_t kExtraBytes = 17;
  constexpr size_t kTotalBytes = kMaxDmaChunkSize + kExtraBytes;

  std::array<std::byte, kTotalBytes> incoming{};
  for (size_t i = 0; i < incoming.size(); ++i) {
    incoming[i] = static_cast<std::byte>(i & 0xFFU);
  }

  std::array<std::byte, kTotalBytes> rx_buffer{};
  ReadCapture capture;

  const uint32_t starts_before = sdk_.rx_dma_start_count();
  PW_TEST_ASSERT_OK(uart_->ReadExactly(
      rx_buffer, [&capture](Status status, ConstByteSpan buffer) {
        capture.called = true;
        capture.status = status;
        capture.span = buffer;
      }));

  // First chunk fills kMaxDmaChunkSize bytes and triggers a second user DMA.
  sdk_.DeliverRxBytes(ConstByteSpan(incoming).first(kMaxDmaChunkSize));
  EXPECT_FALSE(capture.called);

  // Second chunk finishes the request and re-arms the ring-buffer DMA.
  sdk_.DeliverRxBytes(ConstByteSpan(incoming).subspan(kMaxDmaChunkSize));
  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  EXPECT_EQ(capture.span.data(), rx_buffer.data());
  EXPECT_EQ(capture.span.size(), kTotalBytes);
  EXPECT_EQ(rx_buffer, incoming);
  // 2 user-buffer chunks + 1 ring-buffer re-arm.
  EXPECT_EQ(sdk_.rx_dma_start_count() - starts_before, 3u);
}

TEST_F(DmaUartNonBlockingHostTest, ConcurrentReadReturnsUnavailable) {
  std::array<std::byte, 4> rx_buffer_a{};
  std::array<std::byte, 4> rx_buffer_b{};

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buffer_a, [](Status, ConstByteSpan) {}));
  EXPECT_EQ(uart_->ReadExactly(rx_buffer_b, [](Status, ConstByteSpan) {}),
            Status::Unavailable());
}

TEST_F(DmaUartNonBlockingHostTest, WriteAndFlushOutputComplete) {
  constexpr auto kTxData = bytes::Array<0xDE, 0xAD, 0xBE, 0xEF>();
  WriteCapture write;
  FlushCapture flush;

  PW_TEST_ASSERT_OK(uart_->Write(kTxData, [&write](StatusWithSize result) {
    write.called = true;
    write.result = result;
  }));
  EXPECT_EQ(uart_->Write(kTxData, [](StatusWithSize) {}),
            Status::Unavailable());

  PW_TEST_ASSERT_OK(uart_->FlushOutput([&flush](Status status) {
    flush.called = true;
    flush.status = status;
  }));
  EXPECT_FALSE(write.called);
  EXPECT_FALSE(flush.called);

  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());

  ASSERT_TRUE(write.called);
  PW_TEST_EXPECT_OK(write.result.status());
  EXPECT_EQ(write.result.size(), kTxData.size());
  ASSERT_TRUE(flush.called);
  PW_TEST_EXPECT_OK(flush.status);
  ASSERT_EQ(sdk_.transmitted_bytes().size(), kTxData.size());
  EXPECT_TRUE(std::equal(
      kTxData.begin(), kTxData.end(), sdk_.transmitted_bytes().begin()));
}

TEST_F(DmaUartNonBlockingHostTest, CancelWriteAbortsTransferAndAbortsFlush) {
  constexpr auto kTxData = bytes::Array<0x10, 0x20, 0x30, 0x40, 0x50>();
  constexpr size_t kSentBeforeCancel = 2;
  WriteCapture write;
  FlushCapture flush;

  PW_TEST_ASSERT_OK(uart_->Write(kTxData, [&write](StatusWithSize result) {
    write.called = true;
    write.result = result;
  }));
  PW_TEST_ASSERT_OK(uart_->FlushOutput([&flush](Status status) {
    flush.called = true;
    flush.status = status;
  }));

  sdk_.AdvanceTxDmaTransfer(kSentBeforeCancel);
  EXPECT_TRUE(uart_->CancelWrite());

  ASSERT_TRUE(write.called);
  EXPECT_EQ(write.result.status(), Status::Cancelled());
  EXPECT_EQ(write.result.size(), kSentBeforeCancel);
  ASSERT_TRUE(flush.called);
  EXPECT_EQ(flush.status, Status::Aborted());
  EXPECT_FALSE(uart_->CancelWrite());
}

TEST_F(DmaUartNonBlockingHostTest, CancelFlushOutputCancelsPendingFlush) {
  EXPECT_FALSE(uart_->CancelFlushOutput());

  constexpr auto kTxData = bytes::Array<0x11, 0x22, 0x33, 0x44>();
  WriteCapture write;
  FlushCapture flush;

  PW_TEST_ASSERT_OK(uart_->Write(kTxData, [&write](StatusWithSize result) {
    write.called = true;
    write.result = result;
  }));
  PW_TEST_ASSERT_OK(uart_->FlushOutput([&flush](Status status) {
    flush.called = true;
    flush.status = status;
  }));

  EXPECT_TRUE(uart_->CancelFlushOutput());
  ASSERT_TRUE(flush.called);
  EXPECT_EQ(flush.status, Status::Cancelled());
  EXPECT_FALSE(uart_->CancelFlushOutput());
  EXPECT_FALSE(write.called);

  EXPECT_TRUE(sdk_.CompleteTxDmaTransfer());
  ASSERT_TRUE(write.called);
  PW_TEST_EXPECT_OK(write.result.status());
  EXPECT_EQ(write.result.size(), kTxData.size());
}

TEST_F(DmaUartNonBlockingHostTest, ClearPendingReceiveBytesResetsRingBuffer) {
  std::array<std::byte, kRingBufferSize> stale{};
  stale.fill(std::byte{0xAA});
  sdk_.DeliverRxBytes(stale);

  PW_TEST_ASSERT_OK(uart_->ClearPendingReceiveBytes());

  constexpr auto kFresh = bytes::Array<0x55, 0x66>();
  std::array<std::byte, kFresh.size()> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buffer, [&capture](Status status, ConstByteSpan) {
        capture.called = true;
        capture.status = status;
      }));
  EXPECT_FALSE(capture.called);

  sdk_.DeliverRxBytes(kFresh);
  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  EXPECT_TRUE(std::equal(kFresh.begin(), kFresh.end(), rx_buffer.begin()));
}

TEST_F(DmaUartNonBlockingHostTest,
       RingBufferOverflowBeforeReadReturnsDataLossAndRecovers) {
  // Two full ring-buffer DMA transfers overflow the ring buffer and latch
  // data_loss before DoRead runs.
  std::array<std::byte, kRingBufferSize * 2> flood{};
  flood.fill(std::byte{0xCC});
  sdk_.DeliverRxBytes(flood);

  std::array<std::byte, 4> rx_buffer{};
  ReadCapture capture;
  EXPECT_EQ(uart_->ReadExactly(
                rx_buffer,
                [&capture](Status, ConstByteSpan) { capture.called = true; }),
            Status::DataLoss());
  EXPECT_FALSE(capture.called);

  // A subsequent read after the automatic ring-buffer reset succeeds.
  constexpr auto kRecovery = bytes::Array<0x77, 0x88, 0x99, 0xAA>();
  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buffer, [&capture](Status status, ConstByteSpan) {
        capture.called = true;
        capture.status = status;
      }));
  sdk_.DeliverRxBytes(kRecovery);
  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  EXPECT_TRUE(
      std::equal(kRecovery.begin(), kRecovery.end(), rx_buffer.begin()));
}

TEST_F(DmaUartNonBlockingHostTest, SetBaudRateAndFlowControlUpdateHardware) {
  EXPECT_EQ(uart_->SetBaudRate(0), Status::InvalidArgument());

  PW_TEST_EXPECT_OK(uart_->SetBaudRate(kUpdatedBaudRate));
  EXPECT_EQ(sdk_.baud_rate(), kUpdatedBaudRate);

  sdk_.SetBaudRateStatus(kStatus_USART_BaudrateNotSupport);
  EXPECT_EQ(uart_->SetBaudRate(kDefaultBaudRate), Status::InvalidArgument());

  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/true));
  EXPECT_TRUE(sdk_.cts_enabled());
  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/false));
  EXPECT_FALSE(sdk_.cts_enabled());
}

TEST_F(DmaUartNonBlockingHostTest,
       ConservativeReadAvailableReflectsBufferedAndInFlightBytes) {
  // Before Enable() on a freshly constructed UART, available bytes are 0.
  uart_.reset();
  sdk_.Reset();
  DmaUartMcuxpressoNonBlocking fresh_uart(MakeConfig());
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);
  PW_TEST_ASSERT_OK(fresh_uart.Enable());
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);

  // Partial bytes in the active ring-buffer DMA are counted.
  constexpr auto kPartial = bytes::Array<0x01, 0x02, 0x03, 0x04, 0x05>();
  sdk_.DeliverRxBytes(kPartial);
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), kPartial.size());

  // Completing the ring-buffer DMA reaches ring buffer capacity; overflowing
  // into the next transfer (both partial and latched data_loss) reports 0.
  std::array<std::byte, kRingBufferSize - kPartial.size()> rest{};
  rest.fill(std::byte{0xAA});
  sdk_.DeliverRxBytes(rest);
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), kRingBufferSize);
  sdk_.DeliverRxBytes(kPartial);
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);
  sdk_.DeliverRxBytes(rest);
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);

  // Clearing resets available bytes to 0; a DMA remaining-count rollover also
  // reports 0 rather than an underflowed count.
  PW_TEST_ASSERT_OK(fresh_uart.ClearPendingReceiveBytes());
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);
  sdk_.SimulateNextRxRemainingRollover();
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);

  // During an active user-buffer read, bytes DMA'd into the user buffer are
  // not reported as available to read.

  std::array<std::byte, 8> user_buffer{};
  PW_TEST_ASSERT_OK(
      fresh_uart.ReadExactly(user_buffer, [](Status, ConstByteSpan) {}));
  sdk_.DeliverRxBytes(kPartial);
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);

  // After Disable(), stale ring-buffer counts are not reported.
  PW_TEST_ASSERT_OK(fresh_uart.Disable());
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);

  PW_TEST_ASSERT_OK(fresh_uart.Enable());
  sdk_.DeliverRxBytes(rest);
  sdk_.DeliverRxBytes(kPartial);
  ASSERT_EQ(fresh_uart.ConservativeReadAvailable(), kRingBufferSize);
  PW_TEST_ASSERT_OK(fresh_uart.Disable());
  EXPECT_EQ(fresh_uart.ConservativeReadAvailable(), 0u);
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadFromRingBufferReturnsCallerBuffer) {
  std::array<std::byte, kRingBufferSize> incoming{};
  for (size_t i = 0; i < incoming.size(); ++i) {
    incoming[i] = static_cast<std::byte>(0x20U + i);
  }
  sdk_.DeliverRxBytes(incoming);

  constexpr size_t kReadSize = kRingBufferSize / 4;
  std::array<std::byte, kReadSize> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kReadSize / 2,
                         [&capture](Status status, ConstByteSpan buffer) {
                           capture.called = true;
                           capture.status = status;
                           capture.span = buffer;
                         }));

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  ASSERT_EQ(capture.span.data(), rx_buffer.data());
  ASSERT_EQ(capture.span.size(), kReadSize);
  EXPECT_TRUE(
      std::equal(capture.span.begin(), capture.span.end(), incoming.begin()));
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadAfterOutOfScopeAsyncReadReturnsCallerBuffer) {
  // Complete an asynchronous read into a smaller scoped buffer so the driver's
  // internal request state previously held a now-dangling span.
  {
    constexpr auto kFirstData = bytes::Array<0xA1, 0xA2, 0xA3, 0xA4>();
    std::array<std::byte, kFirstData.size()> first_buffer{};
    ReadCapture first;
    PW_TEST_ASSERT_OK(uart_->ReadExactly(
        first_buffer, [&first](Status status, ConstByteSpan buffer) {
          first.called = true;
          first.status = status;
          first.span = buffer;
        }));
    sdk_.DeliverRxBytes(kFirstData);
    ASSERT_TRUE(first.called);
    PW_TEST_EXPECT_OK(first.status);
    EXPECT_EQ(first.span.data(), first_buffer.data());
    EXPECT_EQ(first.span.size(), first_buffer.size());
  }

  // Fill the ring buffer so the next read completes immediately inside DoRead.
  constexpr std::byte kFillByte{0xBB};
  std::array<std::byte, kRingBufferSize> flood{};
  flood.fill(kFillByte);
  sdk_.DeliverRxBytes(flood);

  constexpr size_t kSecondReadSize = kRingBufferSize / 2;
  std::array<std::byte, kSecondReadSize> second_buffer{};
  struct SecondReadCapture {
    bool called = false;
    Status status = Status::Unknown();
    const std::byte* ptr = nullptr;
    size_t size = 0;
    size_t matching_bytes = 0;
    std::byte expected = std::byte{0};
  };
  SecondReadCapture second{.expected = kFillByte};

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(second_buffer,
                         /*min_bytes=*/kSecondReadSize,
                         [&second](Status status, ConstByteSpan buffer) {
                           second.called = true;
                           second.status = status;
                           second.ptr = buffer.data();
                           second.size = buffer.size();
                           for (std::byte value : buffer) {
                             if (value == second.expected) {
                               ++second.matching_bytes;
                             }
                           }
                         }));

  ASSERT_TRUE(second.called);
  PW_TEST_EXPECT_OK(second.status);
  EXPECT_EQ(second.ptr, second_buffer.data());
  EXPECT_EQ(second.size, kSecondReadSize);
  EXPECT_EQ(second.matching_bytes, kSecondReadSize);
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadAfterPartialDmaAbortReturnsCallerBuffer) {
  // Seed a prior async read into a smaller scoped buffer.
  {
    constexpr auto kSeed = bytes::Array<0x01, 0x02>();
    std::array<std::byte, kSeed.size()> seed_buffer{};
    bool seed_called = false;
    PW_TEST_ASSERT_OK(uart_->ReadExactly(
        seed_buffer,
        [&seed_called](Status, ConstByteSpan) { seed_called = true; }));
    sdk_.DeliverRxBytes(kSeed);
    ASSERT_TRUE(seed_called);
  }

  // Deliver fewer bytes than kRingBufferSize so they remain in the in-flight
  // ring-buffer DMA and DoRead must abort the DMA to complete immediately.
  constexpr auto kPartial = bytes::Array<0x10,
                                         0x11,
                                         0x12,
                                         0x13,
                                         0x14,
                                         0x15,
                                         0x16,
                                         0x17,
                                         0x18,
                                         0x19,
                                         0x1A,
                                         0x1B>();
  static_assert(kPartial.size() < kRingBufferSize);
  sdk_.DeliverRxBytes(kPartial);

  std::array<std::byte, kPartial.size() + 4> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kPartial.size() / 2,
                         [&capture](Status status, ConstByteSpan buffer) {
                           capture.called = true;
                           capture.status = status;
                           capture.span = buffer;
                         }));

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  ASSERT_EQ(capture.span.data(), rx_buffer.data());
  ASSERT_EQ(capture.span.size(), kPartial.size());
  EXPECT_TRUE(
      std::equal(capture.span.begin(), capture.span.end(), kPartial.begin()));
  EXPECT_TRUE(sdk_.rx_dma_active());
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadAfterRacedDmaCompletionReturnsCallerBuffer) {
  // Seed a prior async read into a smaller scoped buffer.
  {
    constexpr auto kSeed = bytes::Array<0x01, 0x02>();
    std::array<std::byte, kSeed.size()> seed_buffer{};
    bool seed_called = false;
    PW_TEST_ASSERT_OK(uart_->ReadExactly(
        seed_buffer,
        [&seed_called](Status, ConstByteSpan) { seed_called = true; }));
    sdk_.DeliverRxBytes(kSeed);
    ASSERT_TRUE(seed_called);
  }

  // Stage a full ring-buffer DMA transfer without firing its ISR to exercise
  // the bytes_remaining == 0 race path inside DoRead.
  std::array<std::byte, kRingBufferSize> incoming{};
  for (size_t i = 0; i < incoming.size(); ++i) {
    incoming[i] = static_cast<std::byte>(0x40U + i);
  }
  sdk_.StageRxBytesWithoutIrq(incoming);

  constexpr size_t kReadSize = kRingBufferSize / 4;
  std::array<std::byte, kReadSize> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kReadSize,
                         [&capture](Status status, ConstByteSpan buffer) {
                           capture.called = true;
                           capture.status = status;
                           capture.span = buffer;
                         }));

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  ASSERT_EQ(capture.span.data(), rx_buffer.data());
  ASSERT_EQ(capture.span.size(), kReadSize);
  EXPECT_TRUE(
      std::equal(capture.span.begin(), capture.span.end(), incoming.begin()));
  EXPECT_FALSE(sdk_.FirePendingRxDmaIrq());
  EXPECT_TRUE(sdk_.rx_dma_active());
  EXPECT_EQ(uart_->ConservativeReadAvailable(), kRingBufferSize - kReadSize);
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadWraparoundSplitCopyReturnsCallerBuffer) {
  std::array<std::byte, kRingBufferSize> first_chunk{};
  for (size_t i = 0; i < first_chunk.size(); ++i) {
    first_chunk[i] = static_cast<std::byte>(i);
  }
  sdk_.DeliverRxBytes(first_chunk);

  // Consume most of the ring buffer so ring_buffer_read_idx lands near the end.
  constexpr size_t kInitialConsume = kRingBufferSize - 8;
  std::array<std::byte, kInitialConsume> initial_buffer{};
  ReadCapture initial;
  PW_TEST_ASSERT_OK(uart_->ReadExactly(
      initial_buffer, [&initial](Status status, ConstByteSpan buffer) {
        initial.called = true;
        initial.status = status;
        initial.span = buffer;
      }));
  ASSERT_TRUE(initial.called);
  PW_TEST_EXPECT_OK(initial.status);
  EXPECT_EQ(initial.span.data(), initial_buffer.data());
  EXPECT_EQ(initial.span.size(), kInitialConsume);

  // Deliver bytes starting at index 0 so the next read wraps past the end.
  constexpr size_t kWrapBytes = 16;
  std::array<std::byte, kWrapBytes> wrap_chunk{};
  for (size_t i = 0; i < wrap_chunk.size(); ++i) {
    wrap_chunk[i] = static_cast<std::byte>(0x80U + i);
  }
  sdk_.DeliverRxBytes(wrap_chunk);

  constexpr size_t kTailBytes = kRingBufferSize - kInitialConsume;
  constexpr size_t kWrapReadSize = kTailBytes + kWrapBytes;
  std::array<std::byte, kWrapReadSize> wrap_buffer{};
  ReadCapture wrap;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(wrap_buffer,
                         /*min_bytes=*/kWrapReadSize,
                         [&wrap](Status status, ConstByteSpan buffer) {
                           wrap.called = true;
                           wrap.status = status;
                           wrap.span = buffer;
                         }));

  ASSERT_TRUE(wrap.called);
  PW_TEST_EXPECT_OK(wrap.status);
  ASSERT_EQ(wrap.span.data(), wrap_buffer.data());
  ASSERT_EQ(wrap.span.size(), kWrapReadSize);
  EXPECT_TRUE(std::equal(first_chunk.begin() + kInitialConsume,
                         first_chunk.end(),
                         wrap.span.begin()));
  EXPECT_TRUE(std::equal(
      wrap_chunk.begin(), wrap_chunk.end(), wrap.span.begin() + kTailBytes));
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadLargerThanRingBufferClampsToRingBufferSize) {
  std::array<std::byte, kRingBufferSize> incoming{};
  for (size_t i = 0; i < incoming.size(); ++i) {
    incoming[i] = static_cast<std::byte>(0xA0U + (i & 0x3FU));
  }
  sdk_.DeliverRxBytes(incoming);

  std::array<std::byte, kRingBufferSize + 16> rx_buffer{};
  ReadCapture capture;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kRingBufferSize / 2,
                         [&capture](Status status, ConstByteSpan buffer) {
                           capture.called = true;
                           capture.status = status;
                           capture.span = buffer;
                         }));

  ASSERT_TRUE(capture.called);
  PW_TEST_EXPECT_OK(capture.status);
  ASSERT_EQ(capture.span.data(), rx_buffer.data());
  ASSERT_EQ(capture.span.size(), kRingBufferSize);
  EXPECT_TRUE(
      std::equal(capture.span.begin(), capture.span.end(), incoming.begin()));
}

TEST_F(DmaUartNonBlockingHostTest,
       CancelReadClearsRequestStateAndAllowsImmediateRead) {
  struct CancelState {
    bool called = false;
    Status status = Status::Unknown();
    ConstByteSpan span;
    bool callback_destroyed = false;
  };
  struct DestroyWatcher {
    explicit DestroyWatcher(CancelState* state_ptr) : state(state_ptr) {}
    DestroyWatcher(const DestroyWatcher&) = delete;
    DestroyWatcher& operator=(const DestroyWatcher&) = delete;
    DestroyWatcher(DestroyWatcher&& other) noexcept : state(other.state) {
      other.state = nullptr;
    }
    DestroyWatcher& operator=(DestroyWatcher&& other) noexcept {
      if (this != &other) {
        state = other.state;
        other.state = nullptr;
      }
      return *this;
    }
    ~DestroyWatcher() {
      if (state != nullptr) {
        state->callback_destroyed = true;
      }
    }

    CancelState* state;
  };

  CancelState cancel_state;
  {
    constexpr auto kPartial = bytes::Array<0x31, 0x32>();
    std::array<std::byte, 6> async_buffer{};
    PW_TEST_ASSERT_OK(
        uart_->ReadExactly(async_buffer,
                           [watcher = DestroyWatcher(&cancel_state)](
                               Status status, ConstByteSpan buffer) {
                             watcher.state->called = true;
                             watcher.state->status = status;
                             watcher.state->span = buffer;
                           }));

    sdk_.DeliverRxBytes(kPartial);
    EXPECT_FALSE(cancel_state.called);
    EXPECT_FALSE(cancel_state.callback_destroyed);

    EXPECT_TRUE(uart_->CancelRead());
    ASSERT_TRUE(cancel_state.called);
    EXPECT_EQ(cancel_state.status, Status::Cancelled());
    ASSERT_EQ(cancel_state.span.data(), async_buffer.data());
    ASSERT_EQ(cancel_state.span.size(), kPartial.size());
    EXPECT_TRUE(std::equal(
        kPartial.begin(), kPartial.end(), cancel_state.span.begin()));
    EXPECT_TRUE(cancel_state.callback_destroyed);
    EXPECT_FALSE(uart_->CancelRead());
    EXPECT_TRUE(sdk_.rx_dma_active());
  }

  constexpr auto kFresh = bytes::Array<0x71, 0x72, 0x73, 0x74>();
  sdk_.DeliverRxBytes(kFresh);
  std::array<std::byte, kFresh.size()> immediate_buffer{};
  ReadCapture immediate;

  PW_TEST_ASSERT_OK(
      uart_->ReadAtLeast(immediate_buffer,
                         /*min_bytes=*/kFresh.size(),
                         [&immediate](Status status, ConstByteSpan buffer) {
                           immediate.called = true;
                           immediate.status = status;
                           immediate.span = buffer;
                         }));

  ASSERT_TRUE(immediate.called);
  PW_TEST_EXPECT_OK(immediate.status);
  ASSERT_EQ(immediate.span.data(), immediate_buffer.data());
  ASSERT_EQ(immediate.span.size(), kFresh.size());
  EXPECT_TRUE(std::equal(kFresh.begin(), kFresh.end(), immediate.span.begin()));
  EXPECT_TRUE(sdk_.rx_dma_active());
}

TEST_F(DmaUartNonBlockingHostTest,
       ImmediateReadInvokesCallbackWithoutHoldingInterruptLock) {
  std::array<std::byte, kRingBufferSize> incoming{};
  incoming.fill(std::byte{0x5A});
  sdk_.DeliverRxBytes(incoming);

  struct CallbackLockState {
    DmaUartMcuxpressoNonBlocking* uart = nullptr;
    sync::ThreadNotification entered_callback;
    sync::ThreadNotification worker_finished;
    bool worker_cancel_result = true;
    ReadCapture read;
  };
  CallbackLockState state;
  state.uart = &*uart_;

  thread::test::TestThreadContext worker_context;
  Thread worker(worker_context.options(), [&state]() {
    state.entered_callback.acquire();
    if (!state.read.called) {
      state.worker_finished.release();
      return;
    }
    // Acquires interrupt_lock_; deadlocks if DoRead holds it across callback.
    state.worker_cancel_result = state.uart->CancelRead();
    state.worker_finished.release();
  });

  constexpr size_t kReadSize = kRingBufferSize / 4;
  std::array<std::byte, kReadSize> rx_buffer{};

  const Status read_status =
      uart_->ReadAtLeast(rx_buffer,
                         /*min_bytes=*/kReadSize,
                         [&state](Status status, ConstByteSpan buffer) {
                           state.read.called = true;
                           state.read.status = status;
                           state.read.span = buffer;
                           state.entered_callback.release();
                           state.worker_finished.acquire();
                         });
  const bool completed_inline = state.read.called;
  if (!completed_inline) {
    state.entered_callback.release();
  }
  worker.join();
  if (!completed_inline) {
    uart_->CancelRead();
  }

  PW_TEST_ASSERT_OK(read_status);
  ASSERT_TRUE(completed_inline);
  PW_TEST_EXPECT_OK(state.read.status);
  EXPECT_FALSE(state.worker_cancel_result);
  EXPECT_EQ(state.read.span.data(), rx_buffer.data());
  EXPECT_EQ(state.read.span.size(), kReadSize);
}

}  // namespace
}  // namespace pw::uart

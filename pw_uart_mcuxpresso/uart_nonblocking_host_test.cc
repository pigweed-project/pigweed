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
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

#include "fsl_common.h"
#include "fsl_usart.h"
#include "mocks.h"
#include "pw_bytes/array.h"
#include "pw_bytes/span.h"
#include "pw_clock_tree/clock_tree.h"
#include "pw_status/status.h"
#include "pw_status/status_with_size.h"
#include "pw_sync/thread_notification.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_uart_mcuxpresso/uart_nonblocking.h"
#include "pw_unit_test/framework.h"

namespace pw::uart {
namespace {

constexpr uint32_t kDefaultBaudRate = 115200U;
constexpr uint32_t kUpdatedBaudRate = 921600U;
constexpr size_t kRingBufferSize = 32;
constexpr int kRaceIterations = 50;
constexpr std::byte kSentinelByte{0x5A};
constexpr auto kRxPayload = bytes::Array<0x11, 0x22, 0x33, 0x44>();
constexpr auto kSecondRxPayload = bytes::Array<0x55, 0x66, 0x77, 0x88>();
constexpr size_t kReadSize = kRxPayload.size();
static_assert(kSecondRxPayload.size() == kReadSize);
constexpr auto kTxPayload = bytes::Array<0xAA, 0xBB, 0xCC>();

struct ReadCapture {
  Status status = Status::Unknown();
  size_t size = 0;
  int count = 0;
};

struct ReadThreadArgs {
  UartMcuxpressoNonBlocking* uart = nullptr;
  ByteSpan rx_buf;
  Status read_status = Status::Unknown();
  ReadCapture capture;
};

class ReceiveStartGate {
 public:
  explicit ReceiveStartGate(test::MockUsartSdk& sdk) : sdk_(sdk) {
    sdk_.SetOnReceiveStart(&Hook, this);
  }

  ~ReceiveStartGate() {
    sdk_.SetOnReceiveStart(/*hook=*/nullptr, /*context=*/nullptr);
  }

  ReceiveStartGate(const ReceiveStartGate&) = delete;
  ReceiveStartGate& operator=(const ReceiveStartGate&) = delete;

  void Arm() { armed_.store(true, std::memory_order_release); }
  void WaitForEntry() { entered_.acquire(); }
  void Release() { release_.release(); }

 private:
  static void Hook(void* context) {
    auto* gate = static_cast<ReceiveStartGate*>(context);
    if (gate->armed_.exchange(false, std::memory_order_acq_rel)) {
      gate->entered_.release();
      gate->release_.acquire();
    }
  }

  test::MockUsartSdk& sdk_;
  std::atomic<bool> armed_{false};
  sync::ThreadNotification entered_;
  sync::ThreadNotification release_;
};

struct WriteCapture {
  StatusWithSize result{Status::Unknown(), /*size=*/0};
  int count = 0;
};

struct FlushCapture {
  Status status = Status::Unknown();
  int count = 0;
};

class MockClock final : public clock_tree::ClockSourceNonBlocking {
 private:
  Status DoEnable() override {
    test::SdkMock().SetClockEnabled(/*enabled=*/true);
    return OkStatus();
  }

  Status DoDisable() override {
    test::SdkMock().SetClockEnabled(/*enabled=*/false);
    return OkStatus();
  }
};

class UartNonBlockingHostTest : public ::testing::Test {
 protected:
  void SetUp() override {
    sdk_.Reset();
    ring_buffer_.fill(std::byte{0});
    uart_.emplace(MakeConfig());
    PW_TEST_ASSERT_OK(uart_->Enable());
  }

  void TearDown() override {
    sdk_.SetOnReceiveStart(/*hook=*/nullptr, /*context=*/nullptr);
    uart_.reset();
    EXPECT_FALSE(sdk_.clock_violation());
    EXPECT_FALSE(sdk_.deinit_violation());
    EXPECT_FALSE(sdk_.usart_initialized());
    EXPECT_EQ(clock_.ref_count(), 0u);
  }

  UartMcuxpressoNonBlocking::Config MakeConfig() {
    return UartMcuxpressoNonBlocking::Config{
        .usart_base = sdk_.usart_base(),
        .baud_rate = kDefaultBaudRate,
        .flow_control = false,
        .parity = kUSART_ParityDisabled,
        .stop_bits = kUSART_OneStopBit,
        .buffer = ring_buffer_,
        .clock_tree_element = &clock_,
    };
  }

  test::MockUsartSdk& sdk_ = test::SdkMock();
  MockClock clock_;
  std::array<std::byte, kRingBufferSize> ring_buffer_{};
  std::optional<UartMcuxpressoNonBlocking> uart_;
};

TEST_F(UartNonBlockingHostTest, EnableAndDisableLifecycle) {
  EXPECT_TRUE(sdk_.usart_initialized());
  EXPECT_TRUE(sdk_.ring_buffer_active());
  EXPECT_EQ(clock_.ref_count(), 1u);

  // Repeated Enable is a no-op.
  PW_TEST_EXPECT_OK(uart_->Enable());
  EXPECT_EQ(clock_.ref_count(), 1u);

  PW_TEST_EXPECT_OK(uart_->Disable());
  EXPECT_FALSE(sdk_.usart_initialized());
  EXPECT_EQ(clock_.ref_count(), 0u);

  // Repeated Disable is a no-op.
  PW_TEST_EXPECT_OK(uart_->Disable());
  EXPECT_EQ(clock_.ref_count(), 0u);
}

TEST_F(UartNonBlockingHostTest, RejectsInvalidConfigOnEnable) {
  uart_.reset();
  sdk_.Reset();

  UartMcuxpressoNonBlocking::Config null_base_config = MakeConfig();
  null_base_config.usart_base = nullptr;
  UartMcuxpressoNonBlocking null_base_uart(null_base_config);
  EXPECT_EQ(null_base_uart.Enable(), Status::InvalidArgument());

  UartMcuxpressoNonBlocking::Config zero_baud_config = MakeConfig();
  zero_baud_config.baud_rate = 0U;
  UartMcuxpressoNonBlocking zero_baud_uart(zero_baud_config);
  EXPECT_EQ(zero_baud_uart.Enable(), Status::InvalidArgument());
}

TEST_F(UartNonBlockingHostTest, InitFailureReleasesClockTree) {
  uart_.reset();
  sdk_.Reset();
  sdk_.SetInitStatus(kStatus_Fail);

  UartMcuxpressoNonBlocking uart(MakeConfig());
  EXPECT_EQ(uart.Enable(), Status::Internal());
  EXPECT_EQ(clock_.ref_count(), 0u);
}

TEST_F(UartNonBlockingHostTest, CreateHandleFailureDeinitializes) {
  uart_.reset();
  sdk_.Reset();
  sdk_.SetCreateHandleStatus(kStatus_Fail);

  UartMcuxpressoNonBlocking uart(MakeConfig());
  EXPECT_EQ(uart.Enable(), Status::Internal());
  EXPECT_FALSE(sdk_.usart_initialized());
  EXPECT_EQ(clock_.ref_count(), 0u);
}

TEST_F(UartNonBlockingHostTest, RejectsReadAndWriteWhenDisabled) {
  PW_TEST_ASSERT_OK(uart_->Disable());

  std::array<std::byte, kReadSize> rx_buf{};
  EXPECT_EQ(uart_->ReadExactly(rx_buf, [](Status, ConstByteSpan) {}),
            Status::FailedPrecondition());
  EXPECT_EQ(uart_->Write(kTxPayload, [](StatusWithSize) {}),
            Status::FailedPrecondition());
}

TEST_F(UartNonBlockingHostTest, RejectsInvalidReadAndWriteArguments) {
  std::array<std::byte, kReadSize> rx_buf{};

  EXPECT_EQ(
      uart_->ReadAtLeast(rx_buf, /*min_bytes=*/0, [](Status, ConstByteSpan) {}),
      Status::InvalidArgument());
  EXPECT_EQ(
      uart_->ReadAtLeast(
          rx_buf, /*min_bytes=*/kReadSize + 1, [](Status, ConstByteSpan) {}),
      Status::InvalidArgument());
  EXPECT_EQ(uart_->ReadExactly(ByteSpan{}, [](Status, ConstByteSpan) {}),
            Status::InvalidArgument());
  EXPECT_EQ(uart_->Write(ConstByteSpan{}, [](StatusWithSize) {}),
            Status::InvalidArgument());
}

TEST_F(UartNonBlockingHostTest, AsyncReadCompletesViaInterrupt) {
  std::array<std::byte, kReadSize> rx_buf{};
  ReadCapture read;

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buf, [&read](Status status, ConstByteSpan data) {
        read.status = status;
        read.size = data.size();
        ++read.count;
      }));
  EXPECT_TRUE(sdk_.rx_transfer_active());
  EXPECT_EQ(read.count, 0);

  sdk_.InjectRxBytes(kRxPayload);
  EXPECT_EQ(read.count, 1);
  PW_TEST_EXPECT_OK(read.status);
  EXPECT_EQ(read.size, kReadSize);
  EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kReadSize), 0);
  EXPECT_FALSE(sdk_.rx_transfer_active());
}

TEST_F(UartNonBlockingHostTest, ReadSatisfiedSynchronouslyFromRingBuffer) {
  sdk_.InjectRxBytes(kRxPayload);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), kReadSize);

  std::array<std::byte, kReadSize> rx_buf{};
  ReadCapture read;

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buf, [&read](Status status, ConstByteSpan data) {
        read.status = status;
        read.size = data.size();
        ++read.count;
      }));

  EXPECT_EQ(read.count, 1);
  PW_TEST_EXPECT_OK(read.status);
  EXPECT_EQ(read.size, kReadSize);
  EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kReadSize), 0);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);
  EXPECT_FALSE(sdk_.rx_transfer_active());
}

TEST_F(UartNonBlockingHostTest, ReadDrainsPartialRingBufferThenCompletesAsync) {
  constexpr size_t kPartialBytes = kReadSize / 2;
  sdk_.InjectRxBytes(ConstByteSpan(kRxPayload).first(kPartialBytes));
  EXPECT_EQ(uart_->ConservativeReadAvailable(), kPartialBytes);

  std::array<std::byte, kReadSize> rx_buf{};
  ReadCapture read;

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buf, [&read](Status status, ConstByteSpan) {
        read.status = status;
        ++read.count;
      }));
  EXPECT_EQ(read.count, 0);
  EXPECT_TRUE(sdk_.rx_transfer_active());

  sdk_.InjectRxBytes(ConstByteSpan(kRxPayload).subspan(kPartialBytes));
  EXPECT_EQ(read.count, 1);
  PW_TEST_EXPECT_OK(read.status);
  EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kReadSize), 0);
}

TEST_F(UartNonBlockingHostTest, RejectsOverlappingRead) {
  std::array<std::byte, kReadSize> rx_buf_a{};
  std::array<std::byte, kReadSize> rx_buf_b{};

  PW_TEST_ASSERT_OK(uart_->ReadExactly(rx_buf_a, [](Status, ConstByteSpan) {}));
  EXPECT_EQ(uart_->ReadExactly(rx_buf_b, [](Status, ConstByteSpan) {}),
            Status::Unavailable());
  EXPECT_TRUE(uart_->CancelRead());
}

TEST_F(UartNonBlockingHostTest, CancelReadAbortsInFlightTransfer) {
  EXPECT_FALSE(uart_->CancelRead());

  std::array<std::byte, kReadSize> rx_buf{};
  ReadCapture read{.size = kReadSize};

  PW_TEST_ASSERT_OK(
      uart_->ReadExactly(rx_buf, [&read](Status status, ConstByteSpan data) {
        read.status = status;
        read.size = data.size();
        ++read.count;
      }));
  EXPECT_TRUE(sdk_.rx_transfer_active());

  EXPECT_TRUE(uart_->CancelRead());
  EXPECT_EQ(read.count, 1);
  EXPECT_EQ(read.status, Status::Cancelled());
  EXPECT_EQ(read.size, 0u);
  EXPECT_FALSE(sdk_.rx_transfer_active());
  EXPECT_FALSE(uart_->CancelRead());
}

TEST_F(UartNonBlockingHostTest, AsyncWriteAndFlushOutputComplete) {
  WriteCapture write;
  FlushCapture flush;

  PW_TEST_ASSERT_OK(uart_->Write(kTxPayload, [&write](StatusWithSize result) {
    write.result = result;
    ++write.count;
  }));
  EXPECT_TRUE(sdk_.tx_transfer_active());
  EXPECT_EQ(uart_->Write(kTxPayload, [](StatusWithSize) {}),
            Status::Unavailable());

  PW_TEST_ASSERT_OK(uart_->FlushOutput([&flush](Status status) {
    flush.status = status;
    ++flush.count;
  }));
  EXPECT_EQ(uart_->FlushOutput([](Status) {}), Status::FailedPrecondition());
  EXPECT_EQ(flush.count, 0);

  sdk_.CompleteNonBlockingTx();
  EXPECT_EQ(write.count, 1);
  PW_TEST_EXPECT_OK(write.result.status());
  EXPECT_EQ(write.result.size(), kTxPayload.size());
  EXPECT_EQ(flush.count, 1);
  PW_TEST_EXPECT_OK(flush.status);

  std::array<std::byte, kTxPayload.size()> sent{};
  EXPECT_EQ(sdk_.CopyLastTxBytes(sent), kTxPayload.size());
  EXPECT_EQ(std::memcmp(sent.data(), kTxPayload.data(), kTxPayload.size()), 0);
}

TEST_F(UartNonBlockingHostTest, CancelWriteAbortsTxAndFlush) {
  EXPECT_FALSE(uart_->CancelWrite());

  StatusWithSize write_result(Status::Unknown(), /*size=*/0);
  Status flush_status = Status::Unknown();

  PW_TEST_ASSERT_OK(uart_->Write(
      kTxPayload,
      [&write_result](StatusWithSize result) { write_result = result; }));
  PW_TEST_ASSERT_OK(uart_->FlushOutput(
      [&flush_status](Status status) { flush_status = status; }));

  EXPECT_TRUE(uart_->CancelWrite());
  EXPECT_EQ(write_result.status(), Status::Cancelled());
  EXPECT_EQ(write_result.size(), 0u);
  EXPECT_EQ(flush_status, Status::Aborted());
  EXPECT_FALSE(sdk_.tx_transfer_active());
}

TEST_F(UartNonBlockingHostTest, FlushOutputCompletesImmediatelyWhenIdle) {
  FlushCapture flush;
  PW_TEST_ASSERT_OK(uart_->FlushOutput([&flush](Status status) {
    flush.status = status;
    ++flush.count;
  }));
  EXPECT_EQ(flush.count, 1);
  PW_TEST_EXPECT_OK(flush.status);
}

TEST_F(UartNonBlockingHostTest, CancelFlushOutputCancelsPendingFlush) {
  EXPECT_FALSE(uart_->CancelFlushOutput());

  Status flush_status = Status::Unknown();
  PW_TEST_ASSERT_OK(uart_->Write(kTxPayload, [](StatusWithSize) {}));
  PW_TEST_ASSERT_OK(uart_->FlushOutput(
      [&flush_status](Status status) { flush_status = status; }));

  EXPECT_TRUE(uart_->CancelFlushOutput());
  EXPECT_EQ(flush_status, Status::Cancelled());
  EXPECT_FALSE(uart_->CancelFlushOutput());

  sdk_.CompleteNonBlockingTx();
}

TEST_F(UartNonBlockingHostTest, ClearPendingReceiveBytesResetsRingBuffer) {
  sdk_.InjectRxBytes(kRxPayload);
  EXPECT_EQ(uart_->ConservativeReadAvailable(), kReadSize);

  PW_TEST_EXPECT_OK(uart_->ClearPendingReceiveBytes());
  EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);

  std::array<std::byte, kReadSize> rx_buf{};
  PW_TEST_ASSERT_OK(uart_->ReadExactly(rx_buf, [](Status, ConstByteSpan) {}));
  EXPECT_EQ(uart_->ClearPendingReceiveBytes(), Status::FailedPrecondition());
  EXPECT_TRUE(uart_->CancelRead());
}

TEST_F(UartNonBlockingHostTest, SetBaudRateAndFlowControl) {
  EXPECT_EQ(uart_->SetBaudRate(/*baud_rate=*/0U), Status::InvalidArgument());

  PW_TEST_EXPECT_OK(uart_->SetBaudRate(kUpdatedBaudRate));
  EXPECT_EQ(sdk_.baud_rate(), kUpdatedBaudRate);

  sdk_.SetBaudRateStatus(kStatus_USART_BaudrateNotSupport);
  EXPECT_EQ(uart_->SetBaudRate(kDefaultBaudRate), Status::InvalidArgument());
  sdk_.SetBaudRateStatus(kStatus_Success);

  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/true));
  EXPECT_TRUE(sdk_.cts_enabled());
  PW_TEST_EXPECT_OK(uart_->SetFlowControl(/*enable=*/false));
  EXPECT_FALSE(sdk_.cts_enabled());
}

TEST_F(UartNonBlockingHostTest,
       CancelReadDoesNotLeaveGhostTransferWhenRacingWithReadStart) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    std::array<std::byte, kReadSize> rx_buf;
    rx_buf.fill(kSentinelByte);

    ReadThreadArgs args;
    args.uart = &*uart_;
    args.rx_buf = rx_buf;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args]() {
      args.read_status = args.uart->ReadExactly(
          args.rx_buf, [&args](Status status, ConstByteSpan) {
            args.capture.status = status;
            ++args.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const bool cancelled = uart_->CancelRead();
    reader_thread.join();

    PW_TEST_ASSERT_OK(args.read_status);
    ASSERT_TRUE(cancelled);
    EXPECT_EQ(args.capture.count, 1);
    EXPECT_EQ(args.capture.status, Status::Cancelled());
    ASSERT_FALSE(sdk_.rx_transfer_active());

    // Subsequent incoming bytes must land in the ring buffer and never write
    // into the cancelled caller buffer.
    sdk_.InjectRxBytes(kRxPayload);
    for (std::byte byte : rx_buf) {
      EXPECT_EQ(byte, kSentinelByte);
    }
    EXPECT_EQ(args.capture.count, 1);
    PW_TEST_ASSERT_OK(uart_->ClearPendingReceiveBytes());
  }
}

TEST_F(UartNonBlockingHostTest, ReadCancelAndSecondReadDoNotCorruptRequests) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    std::array<std::byte, kReadSize> rx_buf_a;
    std::array<std::byte, kReadSize> rx_buf_b;
    rx_buf_a.fill(kSentinelByte);
    rx_buf_b.fill(kSentinelByte);

    ReadThreadArgs args_a;
    args_a.uart = &*uart_;
    args_a.rx_buf = rx_buf_a;
    ReadCapture read_b;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args_a]() {
      args_a.read_status = args_a.uart->ReadExactly(
          args_a.rx_buf, [&args_a](Status status, ConstByteSpan) {
            args_a.capture.status = status;
            ++args_a.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const bool cancelled = uart_->CancelRead();
    const Status read_status_b = uart_->ReadExactly(
        rx_buf_b, [&read_b](Status status, ConstByteSpan data) {
          read_b.status = status;
          read_b.size = data.size();
          ++read_b.count;
        });
    reader_thread.join();

    PW_TEST_ASSERT_OK(args_a.read_status);
    ASSERT_TRUE(cancelled);
    PW_TEST_ASSERT_OK(read_status_b);
    EXPECT_EQ(args_a.capture.count, 1);
    EXPECT_EQ(args_a.capture.status, Status::Cancelled());
    EXPECT_EQ(read_b.count, 0);

    sdk_.InjectRxBytes(kRxPayload);
    EXPECT_EQ(args_a.capture.count, 1);
    EXPECT_EQ(read_b.count, 1);
    PW_TEST_EXPECT_OK(read_b.status);
    EXPECT_EQ(read_b.size, kReadSize);
    EXPECT_EQ(std::memcmp(rx_buf_b.data(), kRxPayload.data(), kReadSize), 0);
    for (std::byte byte : rx_buf_a) {
      EXPECT_EQ(byte, kSentinelByte);
    }
    EXPECT_FALSE(sdk_.rx_transfer_active());
  }
}

TEST_F(UartNonBlockingHostTest,
       ConcurrentReadsAreSerializedWhenRingBufferHasData) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    sdk_.InjectRxBytes(kRxPayload);
    sdk_.InjectRxBytes(kSecondRxPayload);

    std::array<std::byte, kReadSize> rx_buf_a;
    std::array<std::byte, kReadSize> rx_buf_b;
    rx_buf_a.fill(kSentinelByte);
    rx_buf_b.fill(kSentinelByte);

    ReadThreadArgs args_a;
    args_a.uart = &*uart_;
    args_a.rx_buf = rx_buf_a;
    ReadCapture read_b;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args_a]() {
      args_a.read_status = args_a.uart->ReadExactly(
          args_a.rx_buf, [&args_a](Status status, ConstByteSpan data) {
            args_a.capture.status = status;
            args_a.capture.size = data.size();
            ++args_a.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const Status read_status_b = uart_->ReadExactly(
        rx_buf_b, [&read_b](Status status, ConstByteSpan data) {
          read_b.status = status;
          read_b.size = data.size();
          ++read_b.count;
        });
    reader_thread.join();

    PW_TEST_ASSERT_OK(args_a.read_status);
    PW_TEST_ASSERT_OK(read_status_b);
    EXPECT_EQ(args_a.capture.count, 1);
    PW_TEST_EXPECT_OK(args_a.capture.status);
    EXPECT_EQ(args_a.capture.size, kReadSize);
    EXPECT_EQ(std::memcmp(rx_buf_a.data(), kRxPayload.data(), kReadSize), 0);

    EXPECT_EQ(read_b.count, 1);
    PW_TEST_EXPECT_OK(read_b.status);
    EXPECT_EQ(read_b.size, kReadSize);
    EXPECT_EQ(std::memcmp(rx_buf_b.data(), kSecondRxPayload.data(), kReadSize),
              0);
    EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);
    EXPECT_FALSE(sdk_.rx_transfer_active());
  }
}

TEST_F(UartNonBlockingHostTest, DisableDoesNotRaceWithReadStart) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    std::array<std::byte, kReadSize> rx_buf;
    rx_buf.fill(kSentinelByte);

    ReadThreadArgs args;
    args.uart = &*uart_;
    args.rx_buf = rx_buf;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args]() {
      args.read_status = args.uart->ReadExactly(
          args.rx_buf, [&args](Status status, ConstByteSpan) {
            args.capture.status = status;
            ++args.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const Status disable_status = uart_->Disable();
    reader_thread.join();

    PW_TEST_ASSERT_OK(disable_status);
    PW_TEST_ASSERT_OK(args.read_status);
    EXPECT_EQ(args.capture.count, 1);
    EXPECT_EQ(args.capture.status, Status::Cancelled());
    ASSERT_FALSE(sdk_.clock_violation());
    ASSERT_FALSE(sdk_.deinit_violation());
    EXPECT_FALSE(sdk_.usart_initialized());

    PW_TEST_ASSERT_OK(uart_->Enable());
  }
}

TEST_F(UartNonBlockingHostTest,
       ClearPendingReceiveBytesDoesNotRaceWithReadStart) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    sdk_.InjectRxBytes(kRxPayload);
    sdk_.InjectRxBytes(kSecondRxPayload);

    std::array<std::byte, kReadSize> rx_buf;
    rx_buf.fill(kSentinelByte);

    ReadThreadArgs args;
    args.uart = &*uart_;
    args.rx_buf = rx_buf;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args]() {
      args.read_status = args.uart->ReadExactly(
          args.rx_buf, [&args](Status status, ConstByteSpan data) {
            args.capture.status = status;
            args.capture.size = data.size();
            ++args.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const Status clear_status = uart_->ClearPendingReceiveBytes();
    reader_thread.join();

    PW_TEST_ASSERT_OK(args.read_status);
    PW_TEST_ASSERT_OK(clear_status);
    EXPECT_EQ(args.capture.count, 1);
    PW_TEST_EXPECT_OK(args.capture.status);
    EXPECT_EQ(args.capture.size, kReadSize);
    EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kReadSize), 0);
    EXPECT_EQ(uart_->ConservativeReadAvailable(), 0u);
    EXPECT_FALSE(sdk_.rx_transfer_active());
    EXPECT_TRUE(sdk_.ring_buffer_active());
  }
}

TEST_F(UartNonBlockingHostTest, SyncRingBufferReadAndConcurrentCancelRead) {
  ReceiveStartGate gate(sdk_);

  for (int i = 0; i < kRaceIterations; ++i) {
    sdk_.InjectRxBytes(kRxPayload);
    std::array<std::byte, kReadSize> rx_buf;
    rx_buf.fill(kSentinelByte);

    ReadThreadArgs args;
    args.uart = &*uart_;
    args.rx_buf = rx_buf;

    gate.Arm();
    thread::test::TestThreadContext thread_context;
    Thread reader_thread(thread_context.options(), [&args]() {
      args.read_status = args.uart->ReadExactly(
          args.rx_buf, [&args](Status status, ConstByteSpan data) {
            args.capture.status = status;
            args.capture.size = data.size();
            ++args.capture.count;
          });
    });

    gate.WaitForEntry();
    gate.Release();
    const bool cancelled = uart_->CancelRead();
    reader_thread.join();

    PW_TEST_ASSERT_OK(args.read_status);
    ASSERT_FALSE(cancelled);
    EXPECT_EQ(args.capture.count, 1);
    PW_TEST_EXPECT_OK(args.capture.status);
    EXPECT_EQ(args.capture.size, kReadSize);
    EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kReadSize), 0);
    EXPECT_FALSE(sdk_.rx_transfer_active());
  }
}

TEST_F(UartNonBlockingHostTest, ReadAtLeastCompletesAtMinBytes) {
  constexpr size_t kMinBytes = kReadSize / 2;
  static_assert(kMinBytes > 0 && kMinBytes < kReadSize);

  std::array<std::byte, kReadSize> rx_buf;
  rx_buf.fill(kSentinelByte);
  ReadCapture read;

  PW_TEST_ASSERT_OK(uart_->ReadAtLeast(
      rx_buf, kMinBytes, [&read](Status status, ConstByteSpan data) {
        read.status = status;
        read.size = data.size();
        ++read.count;
      }));
  EXPECT_TRUE(sdk_.rx_transfer_active());
  EXPECT_EQ(read.count, 0);

  // Inject exactly min_bytes (< rx_buf.size()). If transfer.dataSize were set
  // to rx_buf.size(), the read would stay pending instead of completing here.
  sdk_.InjectRxBytes(ConstByteSpan(kRxPayload).first(kMinBytes));
  EXPECT_EQ(read.count, 1);
  PW_TEST_EXPECT_OK(read.status);
  EXPECT_EQ(read.size, kMinBytes);
  EXPECT_EQ(std::memcmp(rx_buf.data(), kRxPayload.data(), kMinBytes), 0);
  EXPECT_EQ(rx_buf[kMinBytes], kSentinelByte);
  EXPECT_FALSE(sdk_.rx_transfer_active());
}

}  // namespace
}  // namespace pw::uart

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

#include "pw_rpc2/benchmark_service.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <optional>

#include "pw_buf/buf.h"
#include "pw_bytes/span.h"
#include "pw_rpc2/reader.h"
#include "pw_rpc2/status.h"
#include "pw_rpc2/test_harness.h"
#include "pw_rpc2/writer.h"
#include "pw_transport/forwarding_socket.h"
#include "pw_unit_test/framework.h"

namespace pw::rpc2 {
namespace {

using ::pw::rpc2::test::TestHarness;
using ServiceHarness = TestHarness<BenchmarkService, 4096>;

// Keep TestHarness storage out of small MCU test thread stacks.
alignas(ServiceHarness) std::byte g_harness_storage[sizeof(ServiceHarness)];

class ScopedHarness {
 public:
  ScopedHarness() : harness_(new (g_harness_storage) ServiceHarness()) {}
  explicit ScopedHarness(const transport::ForwardingSocketOptions& options)
      : harness_(new (g_harness_storage) ServiceHarness(
            ServiceHarness::WithTransportOptions(options))) {}
  ~ScopedHarness() { harness_->~ServiceHarness(); }

  ServiceHarness* operator->() { return harness_; }

 private:
  ServiceHarness* harness_;
};

TEST(BenchmarkServiceTest, StreamControlHeaderLittleEndianWireFormat) {
  static_assert(StreamControlHeader::kEncodedSizeBytes == 12);

  const StreamControlHeader ctrl{
      .num_packets = 0x01020304u,
      .delay_cycles = 0x05060708u,
      .payload_size = 0x090A0B0Cu,
  };
  std::array<std::byte, StreamControlHeader::kEncodedSizeBytes> wire{};
  ASSERT_TRUE(ctrl.Encode(wire));

  constexpr std::array<std::byte, StreamControlHeader::kEncodedSizeBytes>
      kExpected = {
          std::byte{0x04},
          std::byte{0x03},
          std::byte{0x02},
          std::byte{0x01},
          std::byte{0x08},
          std::byte{0x07},
          std::byte{0x06},
          std::byte{0x05},
          std::byte{0x0C},
          std::byte{0x0B},
          std::byte{0x0A},
          std::byte{0x09},
  };
  EXPECT_EQ(wire, kExpected);

  std::optional<StreamControlHeader> decoded =
      StreamControlHeader::Decode(wire);
  ASSERT_TRUE(decoded.has_value());
  EXPECT_EQ(decoded->num_packets, ctrl.num_packets);
  EXPECT_EQ(decoded->delay_cycles, ctrl.delay_cycles);
  EXPECT_EQ(decoded->payload_size, ctrl.payload_size);

  // Buffers shorter than kEncodedSizeBytes are rejected safely.
  std::array<std::byte, StreamControlHeader::kEncodedSizeBytes - 1> short_buf{};
  EXPECT_FALSE(ctrl.Encode(short_buf));
  EXPECT_FALSE(StreamControlHeader::Decode(short_buf).has_value());
}

TEST(BenchmarkServiceTest, EchoRoundTripAndEmptyPayload) {
  ScopedHarness tester;

  constexpr std::array<std::byte, 6> kPayload = {
      std::byte{0x10},
      std::byte{0x20},
      std::byte{0x30},
      std::byte{0x40},
      std::byte{0x50},
      std::byte{0x60},
  };
  RpcResult<ConstBuf> resp = tester->RunToCompletion(
      tester->raw_client().Echo::Copy(ConstBuf::Unowned(kPayload)));
  ASSERT_TRUE(resp.ok());
  ASSERT_EQ(resp->size(), kPayload.size());
  EXPECT_EQ(std::memcmp(resp->data(), kPayload.data(), kPayload.size()), 0);

  // Empty 0-byte payload echoes back as 0 bytes.
  RpcResult<ConstBuf> empty_resp =
      tester->RunToCompletion(tester->raw_client().Echo::Copy(ConstBuf()));
  ASSERT_TRUE(empty_resp.ok());
  EXPECT_EQ(empty_resp->size(), 0u);
}

TEST(BenchmarkServiceTest, UploadCountsMessagesWithDelay) {
  ScopedHarness tester;

  auto call = tester->RunToCompletion(tester->raw_client().Upload());
  ASSERT_TRUE(call.ok());

  constexpr uint32_t kNumPackets = 4;
  std::array<std::byte, sizeof(BenchmarkRequest)> first_buf{};
  const StreamControlHeader ctrl{
      .num_packets = kNumPackets,
      .delay_cycles = 2,
      .payload_size = 0,
  };
  ASSERT_TRUE(ctrl.Encode(first_buf));
  EXPECT_TRUE(tester
                  ->RunToCompletion(
                      call->writer().WriteCopy(ConstBuf::Unowned(first_buf)))
                  .ok());

  std::array<std::byte, 16> data_buf{};
  for (uint32_t i = 1; i < kNumPackets; ++i) {
    EXPECT_TRUE(tester
                    ->RunToCompletion(
                        call->writer().WriteCopy(ConstBuf::Unowned(data_buf)))
                    .ok());
  }
  EXPECT_TRUE(tester->RunToCompletion(call->writer().Finish()).ok());

  RpcResult<ConstBuf> resp = tester->RunToCompletion(call->ReadResponse());
  ASSERT_TRUE(resp.ok());
  ASSERT_EQ(resp->size(), sizeof(BenchmarkResponse));

  std::optional<StreamControlHeader> summary =
      StreamControlHeader::Decode(ConstByteSpan(resp->data(), resp->size()));
  ASSERT_TRUE(summary.has_value());
  EXPECT_EQ(summary->num_packets, kNumPackets);
  // Verify little-endian encoding of num_packets = 4 on the wire.
  EXPECT_EQ((*resp)[0], std::byte{0x04});
  EXPECT_EQ((*resp)[1], std::byte{0x00});
  EXPECT_EQ((*resp)[2], std::byte{0x00});
  EXPECT_EQ((*resp)[3], std::byte{0x00});
}

TEST(BenchmarkServiceTest, UploadShortPayloadAndClientCancel) {
  ScopedHarness tester;

  // Short payloads (< StreamControlHeader::kEncodedSizeBytes) are still
  // counted.
  {
    auto call = tester->RunToCompletion(tester->raw_client().Upload());
    ASSERT_TRUE(call.ok());
    constexpr std::array<std::byte, 3> kShortPayload = {
        std::byte{0x01}, std::byte{0x02}, std::byte{0x03}};
    EXPECT_TRUE(tester
                    ->RunToCompletion(call->writer().WriteCopy(
                        ConstBuf::Unowned(kShortPayload)))
                    .ok());
    EXPECT_TRUE(
        tester->RunToCompletion(call->writer().WriteCopy(ConstBuf())).ok());
    EXPECT_TRUE(tester->RunToCompletion(call->writer().Finish()).ok());

    RpcResult<ConstBuf> resp = tester->RunToCompletion(call->ReadResponse());
    ASSERT_TRUE(resp.ok());
    ASSERT_EQ(resp->size(), sizeof(BenchmarkResponse));
    std::optional<StreamControlHeader> summary =
        StreamControlHeader::Decode(ConstByteSpan(resp->data(), resp->size()));
    ASSERT_TRUE(summary.has_value());
    EXPECT_EQ(summary->num_packets, 2u);
  }

  // Dropping/cancelling the call before Finish() triggers a non-kEndOfStream
  // read error on the server, which must complete cleanly without leaking.
  {
    auto call = tester->RunToCompletion(tester->raw_client().Upload());
    ASSERT_TRUE(call.ok());
    constexpr std::array<std::byte, 4> kChunk{};
    EXPECT_TRUE(tester
                    ->RunToCompletion(
                        call->writer().WriteCopy(ConstBuf::Unowned(kChunk)))
                    .ok());
    tester->RunUntilStalled();
  }
  tester->RunUntilStalled();
}

TEST(BenchmarkServiceTest, DownloadDefaultAndCustomPayloadSizes) {
  ScopedHarness tester;

  // Default payload_size == 0 sends sizeof(BenchmarkResponse) (64 B) chunks.
  {
    const StreamControlHeader ctrl{
        .num_packets = 3,
        .delay_cycles = 0,
        .payload_size = 0,
    };
    std::array<std::byte, StreamControlHeader::kEncodedSizeBytes> req{};
    ASSERT_TRUE(ctrl.Encode(req));

    RpcResult<RawReader> reader = tester->RunToCompletion(
        tester->raw_client().Download::Copy(ConstBuf::Unowned(req)));
    ASSERT_TRUE(reader.ok());

    for (uint32_t i = 0; i < ctrl.num_packets; ++i) {
      RpcResult<ConstBuf> msg = tester->RunToCompletion(reader->Read());
      ASSERT_TRUE(msg.ok());
      ASSERT_EQ(msg->size(), sizeof(BenchmarkResponse));
      EXPECT_EQ((*msg)[0], static_cast<std::byte>(i & 0xFF));
      EXPECT_EQ((*msg)[msg->size() - 1], static_cast<std::byte>(i & 0xFF));
    }
    RpcResult<ConstBuf> eof = tester->RunToCompletion(reader->Read());
    EXPECT_TRUE(eof.status().IsEndOfStream());
  }

  // Custom payload_size and delay_cycles supplied as explicit little-endian
  // wire bytes (num_packets = 4, delay_cycles = 1, payload_size = 24).
  {
    constexpr std::array<std::byte, StreamControlHeader::kEncodedSizeBytes>
        kRawLeReq = {
            std::byte{0x04},
            std::byte{0x00},
            std::byte{0x00},
            std::byte{0x00},
            std::byte{0x01},
            std::byte{0x00},
            std::byte{0x00},
            std::byte{0x00},
            std::byte{0x18},
            std::byte{0x00},
            std::byte{0x00},
            std::byte{0x00},
    };

    RpcResult<RawReader> reader = tester->RunToCompletion(
        tester->raw_client().Download::Copy(ConstBuf::Unowned(kRawLeReq)));
    ASSERT_TRUE(reader.ok());

    for (uint32_t i = 0; i < 4u; ++i) {
      RpcResult<ConstBuf> msg = tester->RunToCompletion(reader->Read());
      ASSERT_TRUE(msg.ok());
      ASSERT_EQ(msg->size(), 24u);
      EXPECT_EQ((*msg)[0], static_cast<std::byte>(i & 0xFF));
      EXPECT_EQ((*msg)[23], static_cast<std::byte>(i & 0xFF));
    }
    RpcResult<ConstBuf> eof = tester->RunToCompletion(reader->Read());
    EXPECT_TRUE(eof.status().IsEndOfStream());
  }
}

TEST(BenchmarkServiceTest, DownloadShortRequestSendsZeroPackets) {
  ScopedHarness tester;

  constexpr std::array<std::byte, 4> kShortReq = {
      std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}, std::byte{0xFF}};
  RpcResult<RawReader> reader = tester->RunToCompletion(
      tester->raw_client().Download::Copy(ConstBuf::Unowned(kShortReq)));
  ASSERT_TRUE(reader.ok());

  RpcResult<ConstBuf> eof = tester->RunToCompletion(reader->Read());
  EXPECT_TRUE(eof.status().IsEndOfStream());
}

TEST(BenchmarkServiceTest, DownloadClientCancelStopsServerMidStream) {
  ScopedHarness tester({.queue_depth = 2, .max_message_size_bytes = 256});

  const StreamControlHeader ctrl{
      .num_packets = 20,
      .delay_cycles = 0,
      .payload_size = 32,
  };
  std::array<std::byte, StreamControlHeader::kEncodedSizeBytes> req{};
  ASSERT_TRUE(ctrl.Encode(req));

  {
    RpcResult<RawReader> reader = tester->RunToCompletion(
        tester->raw_client().Download::Copy(ConstBuf::Unowned(req)));
    ASSERT_TRUE(reader.ok());
    RpcResult<ConstBuf> first = tester->RunToCompletion(reader->Read());
    ASSERT_TRUE(first.ok());
    EXPECT_EQ(first->size(), 32u);
    // Drop `reader` mid-stream while server is blocked on ReserveWrite/Commit.
  }
  tester->RunUntilStalled();
}

TEST(BenchmarkServiceTest, BidirectionalEchoStreamsAndHandlesEdgePayloads) {
  ScopedHarness tester;

  auto call = tester->RunToCompletion(tester->raw_client().BidirectionalEcho());
  ASSERT_TRUE(call.ok());

  // Empty payload, short payload, and full 64-byte payload.
  EXPECT_TRUE(
      tester->RunToCompletion(call->writer().WriteCopy(ConstBuf())).ok());
  RpcResult<ConstBuf> echo_empty =
      tester->RunToCompletion(call->reader().Read());
  ASSERT_TRUE(echo_empty.ok());
  EXPECT_EQ(echo_empty->size(), 0u);

  constexpr std::array<std::byte, 5> kShort = {
      std::byte{0xAA},
      std::byte{0xBB},
      std::byte{0xCC},
      std::byte{0xDD},
      std::byte{0xEE},
  };
  EXPECT_TRUE(
      tester
          ->RunToCompletion(call->writer().WriteCopy(ConstBuf::Unowned(kShort)))
          .ok());
  RpcResult<ConstBuf> echo_short =
      tester->RunToCompletion(call->reader().Read());
  ASSERT_TRUE(echo_short.ok());
  ASSERT_EQ(echo_short->size(), kShort.size());
  EXPECT_EQ(std::memcmp(echo_short->data(), kShort.data(), kShort.size()), 0);

  std::array<std::byte, sizeof(BenchmarkRequest)> full{};
  for (size_t i = 0; i < full.size(); ++i) {
    full[i] = static_cast<std::byte>(i);
  }
  EXPECT_TRUE(
      tester->RunToCompletion(call->writer().WriteCopy(ConstBuf::Unowned(full)))
          .ok());
  RpcResult<ConstBuf> echo_full =
      tester->RunToCompletion(call->reader().Read());
  ASSERT_TRUE(echo_full.ok());
  ASSERT_EQ(echo_full->size(), full.size());
  EXPECT_EQ(std::memcmp(echo_full->data(), full.data(), full.size()), 0);

  EXPECT_TRUE(tester->RunToCompletion(call->writer().Finish()).ok());
  RpcResult<ConstBuf> eof = tester->RunToCompletion(call->reader().Read());
  EXPECT_TRUE(eof.status().IsEndOfStream());
}

TEST(BenchmarkServiceTest, BidirectionalEchoClientCancelCompletesCleanly) {
  ScopedHarness tester;

  {
    auto call =
        tester->RunToCompletion(tester->raw_client().BidirectionalEcho());
    ASSERT_TRUE(call.ok());
    constexpr std::array<std::byte, 8> kMsg{};
    EXPECT_TRUE(
        tester
            ->RunToCompletion(call->writer().WriteCopy(ConstBuf::Unowned(kMsg)))
            .ok());
    tester->RunUntilStalled();
    // Cancel by dropping `call` without reading the echo or calling Finish().
  }
  tester->RunUntilStalled();
}

}  // namespace
}  // namespace pw::rpc2

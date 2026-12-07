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

#include "pw_bluetooth_sapphire/internal/host/hci/bredr_connection_request.h"

#include <chrono>
#include <optional>

#include "pw_bluetooth/hci_common.emb.h"
#include "pw_bluetooth_sapphire/internal/host/common/device_address.h"
#include "pw_bluetooth_sapphire/internal/host/testing/controller_test.h"
#include "pw_bluetooth_sapphire/internal/host/testing/mock_controller.h"
#include "pw_bluetooth_sapphire/internal/host/testing/test_packets.h"

namespace bt::hci {
namespace {

using TestingBase =
    bt::testing::FakeDispatcherControllerTest<bt::testing::MockController>;

const PeerId kPeerId(1);
const DeviceAddress kPeerAddr(DeviceAddress::Type::kBREDR,
                              {0x01, 0x02, 0x03, 0x04, 0x05, 0x06});
constexpr pw::chrono::SystemClock::duration kTimeout = std::chrono::seconds(5);

const auto kCreateConnectionRsp = testing::CommandStatusPacket(
    pw::bluetooth::emboss::OpCode::CREATE_CONNECTION,
    pw::bluetooth::emboss::StatusCode::SUCCESS);

class BrEdrConnectionRequestTest : public TestingBase {
 public:
  BrEdrConnectionRequestTest() = default;
  ~BrEdrConnectionRequestTest() override = default;

  void SetUp() override { TestingBase::SetUp(); }
  void TearDown() override { TestingBase::TearDown(); }
};

TEST_F(BrEdrConnectionRequestTest, CompletePendingRequestSuccess) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  EXPECT_EQ(fit::ok(), request.CompleteRequest(fit::ok()));
  EXPECT_FALSE(request.Cancel());
}

TEST_F(BrEdrConnectionRequestTest, CompletePendingRequestControllerError) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  const Result<> kPageTimeout =
      ToResult(pw::bluetooth::emboss::StatusCode::PAGE_TIMEOUT);
  EXPECT_EQ(kPageTimeout, request.CompleteRequest(kPageTimeout));
  EXPECT_FALSE(request.Cancel());
}

TEST_F(BrEdrConnectionRequestTest,
       CompletePendingRequestUnknownConnectionIdMapsToCanceled) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  EXPECT_EQ(ToResult(HostError::kCanceled),
            request.CompleteRequest(ToResult(
                pw::bluetooth::emboss::StatusCode::UNKNOWN_CONNECTION_ID)));
  EXPECT_FALSE(request.Cancel());
}

TEST_F(BrEdrConnectionRequestTest, CancelIsIdempotent) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  EXPECT_TRUE(request.Cancel());
  EXPECT_FALSE(request.Cancel());
}

TEST_F(BrEdrConnectionRequestTest, CompleteCanceledRequestWithUnknownConnId) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  ASSERT_TRUE(request.Cancel());
  EXPECT_EQ(ToResult(HostError::kCanceled),
            request.CompleteRequest(ToResult(
                pw::bluetooth::emboss::StatusCode::UNKNOWN_CONNECTION_ID)));
}

TEST_F(BrEdrConnectionRequestTest, CompleteCanceledRequestWithOtherHciError) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  ASSERT_TRUE(request.Cancel());
  EXPECT_EQ(ToResult(HostError::kCanceled),
            request.CompleteRequest(
                ToResult(pw::bluetooth::emboss::StatusCode::PAGE_TIMEOUT)));
}

TEST_F(BrEdrConnectionRequestTest, CompleteCanceledRequestWithRacedSuccess) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  ASSERT_TRUE(request.Cancel());
  EXPECT_EQ(ToResult(HostError::kCanceled), request.CompleteRequest(fit::ok()));
}

TEST_F(BrEdrConnectionRequestTest, CompleteTimedOutRequestWithHciError) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  request.Timeout();
  EXPECT_FALSE(request.Cancel());
  EXPECT_EQ(ToResult(HostError::kTimedOut),
            request.CompleteRequest(ToResult(
                pw::bluetooth::emboss::StatusCode::UNKNOWN_CONNECTION_ID)));
}

TEST_F(BrEdrConnectionRequestTest, CompleteTimedOutRequestWithRacedSuccess) {
  BrEdrConnectionRequest request(kPeerId, kPeerAddr, [] {}, dispatcher());
  request.Timeout();
  EXPECT_EQ(ToResult(HostError::kTimedOut), request.CompleteRequest(fit::ok()));
}

TEST_F(BrEdrConnectionRequestTest,
       CancelBeforeCommandStatusPreventsTimeoutTask) {
  EXPECT_CMD_PACKET_OUT(test_device(),
                        testing::CreateConnectionPacket(kPeerAddr),
                        &kCreateConnectionRsp);

  bool timed_out = false;
  BrEdrConnectionRequest request(
      kPeerId, kPeerAddr, [&timed_out] { timed_out = true; }, dispatcher());
  request.CreateConnection(cmd_channel(),
                           /*clock_offset=*/std::nullopt,
                           /*page_scan_repetition_mode=*/std::nullopt,
                           kTimeout,
                           [](Result<>, PeerId) { FAIL(); });

  // Cancel before the Command Status event is processed.
  EXPECT_TRUE(request.Cancel());

  // Process the Command Status event and advance past the timeout duration.
  RunFor(kTimeout + std::chrono::seconds(1));
  EXPECT_FALSE(timed_out);
}

TEST_F(BrEdrConnectionRequestTest, CancelAfterCommandStatusCancelsTimeoutTask) {
  EXPECT_CMD_PACKET_OUT(test_device(),
                        testing::CreateConnectionPacket(kPeerAddr),
                        &kCreateConnectionRsp);

  bool timed_out = false;
  BrEdrConnectionRequest request(
      kPeerId, kPeerAddr, [&timed_out] { timed_out = true; }, dispatcher());
  request.CreateConnection(cmd_channel(),
                           /*clock_offset=*/std::nullopt,
                           /*page_scan_repetition_mode=*/std::nullopt,
                           kTimeout,
                           [](Result<>, PeerId) { FAIL(); });

  RunUntilIdle();
  EXPECT_TRUE(request.Cancel());

  RunFor(kTimeout + std::chrono::seconds(1));
  EXPECT_FALSE(timed_out);
}

TEST_F(BrEdrConnectionRequestTest, CreateConnectionFiresTimeoutCallback) {
  EXPECT_CMD_PACKET_OUT(test_device(),
                        testing::CreateConnectionPacket(kPeerAddr),
                        &kCreateConnectionRsp);

  bool timed_out = false;
  BrEdrConnectionRequest request(
      kPeerId, kPeerAddr, [&timed_out] { timed_out = true; }, dispatcher());
  request.CreateConnection(cmd_channel(),
                           /*clock_offset=*/std::nullopt,
                           /*page_scan_repetition_mode=*/std::nullopt,
                           kTimeout,
                           [](Result<>, PeerId) { FAIL(); });

  RunUntilIdle();
  EXPECT_FALSE(timed_out);

  RunFor(kTimeout - std::chrono::seconds(1));
  EXPECT_FALSE(timed_out);

  RunFor(std::chrono::seconds(1));
  EXPECT_TRUE(timed_out);
}

}  // namespace
}  // namespace bt::hci

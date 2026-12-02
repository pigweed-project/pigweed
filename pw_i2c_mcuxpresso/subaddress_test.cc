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

#include "pw_i2c_mcuxpresso_private/subaddress.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "pw_bytes/array.h"
#include "pw_i2c/address.h"
#include "pw_i2c/message.h"
#include "pw_span/span.h"
#include "pw_unit_test/framework.h"

namespace pw::i2c {
namespace {

constexpr Address kTargetAddress = Address::SevenBit<0x42>();
constexpr Address kOtherAddress = Address::SevenBit<0x55>();

TEST(SubaddressCoalesceTest, CoalescesOneToFourByteSubaddressesMsbFirst) {
  constexpr auto kSubaddr1 = bytes::Array<0xA5>();
  constexpr auto kSubaddr2 = bytes::Array<0x12, 0x34>();
  constexpr auto kSubaddr3 = bytes::Array<0x12, 0x34, 0x56>();
  constexpr auto kSubaddr4 = bytes::Array<0x12, 0x34, 0x56, 0x9A>();
  std::array<std::byte, 6> rx_buf{};

  const std::array<Message, 2> msg1 = {
      Message::WriteMessage(kTargetAddress, kSubaddr1),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  const std::optional<internal::CoalescedSubaddressRead> res1 =
      internal::TryCoalesceSubaddressRead(msg1, 0);
  ASSERT_TRUE(res1.has_value());
  EXPECT_EQ(res1->subaddress, 0x000000A5u);
  EXPECT_EQ(res1->subaddress_size, 1u);

  const std::array<Message, 2> msg2 = {
      Message::WriteMessage(kTargetAddress, kSubaddr2),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  const std::optional<internal::CoalescedSubaddressRead> res2 =
      internal::TryCoalesceSubaddressRead(msg2, 0);
  ASSERT_TRUE(res2.has_value());
  EXPECT_EQ(res2->subaddress, 0x00001234u);
  EXPECT_EQ(res2->subaddress_size, 2u);

  const std::array<Message, 2> msg3 = {
      Message::WriteMessage(kTargetAddress, kSubaddr3),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  const std::optional<internal::CoalescedSubaddressRead> res3 =
      internal::TryCoalesceSubaddressRead(msg3, 0);
  ASSERT_TRUE(res3.has_value());
  EXPECT_EQ(res3->subaddress, 0x00123456u);
  EXPECT_EQ(res3->subaddress_size, 3u);

  const std::array<Message, 2> msg4 = {
      Message::WriteMessage(kTargetAddress, kSubaddr4),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  const std::optional<internal::CoalescedSubaddressRead> res4 =
      internal::TryCoalesceSubaddressRead(msg4, 0);
  ASSERT_TRUE(res4.has_value());
  EXPECT_EQ(res4->subaddress, 0x1234569Au);
  EXPECT_EQ(res4->subaddress_size, 4u);
}

TEST(SubaddressCoalesceTest, RejectsUnsupportedOrMismatchedMessagePairs) {
  constexpr auto kSubaddr1 = bytes::Array<0x10>();
  constexpr auto kSubaddr5 = bytes::Array<0x10, 0x20, 0x30, 0x40, 0x50>();
  std::array<std::byte, 4> rx_buf{};
  std::array<std::byte, 0> empty_buf{};

  // Empty span, single message, or out-of-range index cannot coalesce.
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(span<const Message>(), 0)
                   .has_value());
  const std::array<Message, 1> single = {
      Message::WriteMessage(kTargetAddress, kSubaddr1),
  };
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(single, 0).has_value());
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(single, 1).has_value());
  EXPECT_FALSE(
      internal::TryCoalesceSubaddressRead(single, SIZE_MAX).has_value());

  // 5-byte write exceeds 32-bit HAL `subaddress` capacity.
  const std::array<Message, 2> five_byte_write = {
      Message::WriteMessage(kTargetAddress, kSubaddr5),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  EXPECT_FALSE(
      internal::TryCoalesceSubaddressRead(five_byte_write, 0).has_value());

  // Empty write or empty read must not coalesce.
  const std::array<Message, 2> empty_write = {
      Message::WriteMessage(kTargetAddress, empty_buf),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(empty_write, 0).has_value());

  const std::array<Message, 2> empty_read = {
      Message::WriteMessage(kTargetAddress, kSubaddr1),
      Message::ReadMessage(kTargetAddress, empty_buf),
  };
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(empty_read, 0).has_value());

  // WriteContinuation must not be treated as a fresh subaddress write. Pair
  // with `Address::SevenBit<1>()` to match `WriteMessageContinuation`'s
  // placeholder address so only `IsWriteContinuation()` rejects this pair.
  const std::array<Message, 2> write_continuation = {
      Message::WriteMessageContinuation(kSubaddr1),
      Message::ReadMessage(Address::SevenBit<1>(), rx_buf),
  };
  EXPECT_FALSE(
      internal::TryCoalesceSubaddressRead(write_continuation, 0).has_value());

  // Mismatched target addresses must remain separate transfers.
  const std::array<Message, 2> mismatched_addr = {
      Message::WriteMessage(kTargetAddress, kSubaddr1),
      Message::ReadMessage(kOtherAddress, rx_buf),
  };
  EXPECT_FALSE(
      internal::TryCoalesceSubaddressRead(mismatched_addr, 0).has_value());

  // Write+Write and Read+Read must not coalesce.
  const std::array<Message, 2> write_write = {
      Message::WriteMessage(kTargetAddress, kSubaddr1),
      Message::WriteMessage(kTargetAddress, kSubaddr1),
  };
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(write_write, 0).has_value());

  const std::array<Message, 2> read_read = {
      Message::ReadMessage(kTargetAddress, rx_buf),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(read_read, 0).has_value());
}

TEST(SubaddressCoalesceTest, CoalescesWithinMultiMessageSequenceAtExactIndex) {
  constexpr auto kPrefixWrite = bytes::Array<0xAA, 0xBB>();
  constexpr auto kSubaddr = bytes::Array<0x00, 0x2C>();
  std::array<std::byte, 2> rx_buf{};

  const std::array<Message, 3> sequence = {
      Message::WriteMessage(kTargetAddress, kPrefixWrite),
      Message::WriteMessage(kTargetAddress, kSubaddr),
      Message::ReadMessage(kTargetAddress, rx_buf),
  };

  // Index 0 is Write followed by Write -> not coalesced.
  EXPECT_FALSE(internal::TryCoalesceSubaddressRead(sequence, 0).has_value());

  // Index 1 is 2-byte Write followed by Read -> coalesced.
  const std::optional<internal::CoalescedSubaddressRead> res =
      internal::TryCoalesceSubaddressRead(sequence, 1);
  ASSERT_TRUE(res.has_value());
  EXPECT_EQ(res->subaddress, 0x0000002Cu);
  EXPECT_EQ(res->subaddress_size, 2u);
}

}  // namespace
}  // namespace pw::i2c

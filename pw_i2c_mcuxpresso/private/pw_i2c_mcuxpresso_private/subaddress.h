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
#include <optional>

#include "pw_i2c/address.h"
#include "pw_i2c/message.h"
#include "pw_span/span.h"

namespace pw::i2c::internal {

struct CoalescedSubaddressRead {
  uint32_t subaddress = 0;
  size_t subaddress_size = 0;
};

// If `messages[index]` is a 1-to-4 byte register-address write immediately
// followed by a non-empty read to the same I2C target address, packs the
// register address MSB-first for the MCUXpresso SDK transfer `subaddress`
// field (`fsl_i2c` transmits the most significant byte of `subaddress` first
// across `subaddressSize` bytes).
//
// Intended for interrupt-driven `McuxpressoInitiator` (`fsl_i2c.c`); do not
// use in `DmaMcuxpressoInitiator` unless `handle->subaddrBuf` is in uncached
// memory, as `fsl_i2c_dma.c` DMAs `subaddrBuf` without D-cache maintenance.
inline std::optional<CoalescedSubaddressRead> TryCoalesceSubaddressRead(
    span<const Message> messages, size_t index) {
  if (messages.size() < 2 || index >= messages.size() - 1) {
    return std::nullopt;
  }

  const Message& write_msg = messages[index];
  const Message& read_msg = messages[index + 1];
  if (write_msg.IsRead() || write_msg.IsWriteContinuation() ||
      write_msg.GetData().empty() ||
      write_msg.GetData().size() > sizeof(uint32_t) || !read_msg.IsRead() ||
      read_msg.GetData().empty() ||
      !(write_msg.GetAddress() == read_msg.GetAddress())) {
    return std::nullopt;
  }

  uint32_t subaddress = 0;
  for (const std::byte subaddr_byte : write_msg.GetData()) {
    subaddress = (subaddress << 8) | std::to_integer<uint32_t>(subaddr_byte);
  }
  return CoalescedSubaddressRead{subaddress, write_msg.GetData().size()};
}

}  // namespace pw::i2c::internal

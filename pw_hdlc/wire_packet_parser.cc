// Copyright 2021 The Pigweed Authors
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

#include "pw_hdlc/wire_packet_parser.h"

#include "pw_bytes/endian.h"
#include "pw_checksum/crc32.h"
#include "pw_hdlc/decoder.h"
#include "pw_hdlc/internal/protocol.h"

namespace pw::hdlc {

bool WirePacketParser::Parse(ConstByteSpan packet) {
  if (packet.size_bytes() < Frame::kMinContentSizeBytes) {
    return false;
  }

  if (packet.front() != kFlag || packet.back() != kFlag) {
    return false;
  }

  // Partially decode into a buffer with space only for the address and control
  // fields of the frame. The decoder will verify the frame's FCS field.
  std::array<std::byte, 16> buffer = {};
  Decoder decoder(buffer);

  // The packet must hold exactly one frame, optionally surrounded by
  // repeated flags.
  bool frame_found = false;
  for (std::byte b : packet) {
    // Only flags may follow the frame.
    if (frame_found) {
      if (b != kFlag) {
        return false;
      }
      continue;
    }

    const Status status = decoder.Process(b).status();
    if (status.IsUnavailable()) {
      continue;
    }

    // RESOURCE_EXHAUSTED is expected if the frame is too large for the buffer.
    if (!status.ok() && !status.IsResourceExhausted()) {
      return false;
    }

    frame_found = true;
  }

  if (!frame_found) {
    return false;
  }

  Result<Frame> result = Frame::Parse(buffer);
  if (!result.ok()) {
    return false;
  }

  address_ = result.value().address();
  return true;
}

}  // namespace pw::hdlc

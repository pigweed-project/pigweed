// Copyright 2025 The Pigweed Authors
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

#include <optional>
#include <string>
#include <vector>

#include "pw_result/result.h"
#include "pw_stream/stream.h"
#include "pw_tokenizer/detokenize.h"
#include "pw_trace_tokenized/trace_tokenized.h"

namespace pw::trace {

/// @module{pw_trace_tokenized}

/// A decoded trace event.
///
/// See also `pw_trace_tokenized_TraceEvent`.
struct DecodedEvent {
  /// Trace event category.
  EventType type = EventType::PW_TRACE_EVENT_TYPE_INVALID;
  // TODO: https://pwbug.dev/448489618 - The 'flag' field in the token is
  // ostensibly a decimal integer string, but could actually be any arbitrary C
  // expression that evaluates to an integer. Rather than try to parse it and
  // risk failing, simply return it as a string for now.
  /// Unparsed compile-time flags expression from the event token.
  std::string flags_str;
  /// Module name (`PW_TRACE_MODULE_NAME`).
  std::string module;
  /// Group label, or empty if ungrouped.
  std::string group;
  /// Event label string.
  std::string label;
  /// Data format string for `data`, or empty if no payload is attached.
  std::string data_fmt;
  /// Accumulated timestamp of the event in microseconds.
  uint64_t timestamp_usec{};
  /// Optional runtime trace ID for asynchronous events.
  std::optional<uint64_t> trace_id;
  /// Optional raw payload bytes attached to the event.
  std::vector<std::byte> data;
};

/// Decodes `pw_trace_tokenized`-encoded binary trace events.
class TokenizedDecoder {
 public:
  /// Creates a new event decoder.
  ///
  /// @param[in] detokenizer The `Detokenizer` responsible for converting
  ///            embedded tokens back to strings. This must reference a token
  ///            database with valid tokens for the originating firmware.
  /// @param[in] ticks_per_sec The rate at which the `pw_trace` clock ticks for
  ///            the target device/firmware. This is typically retrieved using
  ///            the `TraceService::GetClockParameters()` RPC method.
  TokenizedDecoder(tokenizer::Detokenizer& detokenizer, uint64_t ticks_per_sec)
      : detokenizer_(detokenizer), ticks_per_sec_(ticks_per_sec) {}

  /// Sets the current time offset used as the base for future decoded event
  /// timestamps.
  ///
  /// @param[in] time_offset Base timestamp offset in microseconds.
  void SetTimeOffset(uint64_t time_offset) { last_timestamp_us_ = time_offset; }

  /// Reads and decodes a size-prefixed `DecodedEvent` from `reader`, as
  /// produced by `TraceBufferReader` / `TraceTransferHandler`.
  ///
  /// @param[in] reader The stream from which size-prefixed events are read and
  ///            decoded.
  /// @returns @Result{a decoded event}
  /// * @OUT_OF_RANGE: The stream hit EOF before reading an event.
  /// * @DATA_LOSS: The event could not be decoded.
  Result<DecodedEvent> ReadSizePrefixed(stream::Reader& reader);

  /// Decodes a single `DecodedEvent` from a byte span.
  ///
  /// @param[in] data Byte span containing a single encoded trace event.
  /// @note All of `data` is assumed to belong to a single event. Do not pass a
  ///       buffer containing multiple concatenated events.
  /// @returns @Result{a decoded event}
  /// * @OUT_OF_RANGE: The data was truncated.
  /// * @DATA_LOSS: The event could not be decoded.
  Result<DecodedEvent> Decode(ConstByteSpan data);

 private:
  tokenizer::Detokenizer& detokenizer_;
  const uint64_t ticks_per_sec_;
  uint64_t last_timestamp_us_ = 0;

  uint64_t usec_per_tick() const { return 1'000'000 / ticks_per_sec_; }
};

/// @endmodule

}  // namespace pw::trace

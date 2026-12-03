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

#include "pw_trace_tokenized/config.h"
#include "pw_transfer/handler.h"

namespace pw::trace {

/// @module{pw_trace_tokenized}

/// A `transfer::ReadOnlyHandler` that transfers trace buffer data via
/// `pw_transfer`.
///
/// To use, create a handler object and register it with
/// `pw::transfer::TransferService::RegisterHandler`.
///
/// Stop tracing before starting a transfer if the `reader` passed to the
/// constructor does not synchronize concurrent reads and writes on the trace
/// buffer.
class TraceTransferHandler : public transfer::ReadOnlyHandler {
 public:
  /// Constructs a read-only transfer handler for trace data.
  ///
  /// @param[in] id `pw_transfer` resource ID for this handler.
  /// @param[in] reader Stream reader providing encoded trace buffer data.
  TraceTransferHandler(uint32_t id, stream::Reader& reader)
      : ReadOnlyHandler(id, reader) {}
};

/// A `stream::NonSeekableReader` that drains encoded entries from the global
/// trace buffer.
///
/// @note This reader does not synchronize concurrent reads and writes on the
/// trace buffer; disable tracing while reading.
class TraceBufferReader : public stream::NonSeekableReader {
 public:
  /// Constructs a `TraceBufferReader`.
  constexpr TraceBufferReader() = default;

 private:
  size_t MoveFromBlockCache(ByteSpan dest);
  size_t MoveFromTraceBuffer(ByteSpan dest);
  StatusWithSize DoRead(ByteSpan dest) final;

  std::byte block_buffer_[PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES] = {};
  ByteSpan block_cache_ = {};
};

/// Returns the global `TraceBufferReader` instance.
///
/// @returns Reference to the global `TraceBufferReader`.
TraceBufferReader& GetTraceBufferReader();

/// @endmodule

}  // namespace pw::trace

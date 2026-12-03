// Copyright 2020 The Pigweed Authors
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

#include "pw_bytes/span.h"
#include "pw_containers/algorithm.h"
#include "pw_containers/inline_var_len_entry_queue.h"
#include "pw_status/status.h"
#include "pw_trace_tokenized/config.h"

namespace pw {
namespace trace {
namespace internal {

// Forward declaration.
class TraceBufferImpl;

}  // namespace internal

/// @module{pw_trace_tokenized}

/// Adapter type that allows using an `InlineVarLenEntryQueue` with code that
/// expects a `PrefixedEntryRingBufferMulti`. This type only partially
/// implements the latter's interface. In particular, it implements those
/// methods used by callers of `pw::trace::GetBuffer`.
class TraceBuffer {
 public:
  /// Returns the underlying variable-length entry queue storing encoded trace
  /// events.
  ///
  /// @returns Reference to the underlying `InlineVarLenEntryQueue`.
  InlineVarLenEntryQueue<>& queue() { return queue_; }

  /// Reads the oldest stored trace event chunk from the ring buffer into `data`
  /// without removing it.
  ///
  /// @param[out] data Destination span into which the oldest entry's bytes are
  /// copied.
  /// @param[out] bytes_read_out Receives the number of bytes written to `data`.
  ///
  /// @returns
  /// * @OK: Data successfully read from the ring buffer.
  /// * @OUT_OF_RANGE: No entries in ring buffer to read.
  /// * @RESOURCE_EXHAUSTED: Destination `data` span was smaller than the entry
  ///   being read; available destination bytes were filled and remaining bytes
  ///   of the entry were ignored.
  constexpr Status PeekFront(ByteSpan data, size_t* bytes_read_out) const;

  /// Pops and discards the oldest stored data chunk from the ring buffer.
  ///
  /// @returns
  /// * @OK: Entry successfully removed from the ring buffer.
  /// * @OUT_OF_RANGE: No entries in ring buffer to pop.
  constexpr Status PopFront();

  /// Returns the number of variable-length entries currently in the ring
  /// buffer.
  ///
  /// @returns Number of stored trace entries.
  constexpr size_t EntryCount() const { return queue_.size(); }

  /// Determines if the ring buffer has corrupted entries.
  ///
  /// This method is kept strictly for compatibility reasons. As long as access
  /// to this object is properly synchronized, it should not be possible to
  /// corrupt the queue through its public API.
  ///
  /// @returns
  /// * @OK: The buffer is valid.
  constexpr Status CheckForCorruption() { return OkStatus(); }

  /// Removes all data from the ring buffer.
  constexpr void Clear() { queue_.clear(); }

  /// Returns the encoded size in bytes of all entries currently in the ring
  /// buffer.
  ///
  /// @returns Total encoded size in bytes.
  constexpr size_t TotalUsedBytes() const {
    return queue_.encoded_size_bytes();
  }

 private:
  friend class ::pw::trace::internal::TraceBufferImpl;

  constexpr explicit TraceBuffer(InlineVarLenEntryQueue<>& queue)
      : queue_(queue) {}

  InlineVarLenEntryQueue<>& queue_;
};

/// Resets the trace buffer. All data currently stored in the buffer is lost.
void ClearBuffer();

/// Gets the ring buffer that stores encoded trace events.
///
/// @returns Pointer to the global `TraceBuffer` instance.
TraceBuffer* GetBuffer();

/// Makes all entries contiguous ("derings" the underlying ring buffer) and
/// returns a raw view of the encoded entries for bulk zero-copy access.
///
/// @pre Tracing must be disabled before calling this function and while reading
/// from the returned span.
///
/// @returns Contiguous byte span viewing the raw encoded trace buffer entries.
ConstByteSpan DeringAndViewRawBuffer();

////////////////////////////////////////////////////////////////////////////////
// Constexpr method implementations

constexpr Status TraceBuffer::PeekFront(ByteSpan data,
                                        size_t* bytes_read_out) const {
  if (queue_.empty()) {
    return Status::OutOfRange();
  }
  auto entry = queue_.front();
  size_t len = std::min(data.size(), entry.size());
  pw::copy(
      entry.begin(),
      entry.begin() +
          static_cast<
              InlineVarLenEntryQueue<>::value_type::iterator::difference_type>(
              len),
      data.begin());
  *bytes_read_out = len;
  return data.size() < entry.size() ? Status::ResourceExhausted() : OkStatus();
}

constexpr Status TraceBuffer::PopFront() {
  if (queue_.empty()) {
    return Status::OutOfRange();
  }
  queue_.pop();
  return OkStatus();
}

/// @endmodule

}  // namespace trace
}  // namespace pw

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
//==============================================================================
//
// This file provides the interface for working with the tokenized trace
// backend.

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#ifndef PW_TRACE_GET_TIME_DELTA
#ifdef __cplusplus
#include <type_traits>
#endif  // __cplusplus
#endif  // PW_TRACE_GET_TIME_DELTA

#include "pw_status/status.h"
#include "pw_tokenizer/tokenize.h"
#include "pw_trace_tokenized/config.h"
#include "pw_trace_tokenized/internal/trace_tokenized_internal.h"  // IWYU pragma: export

#ifdef __cplusplus
namespace pw {
namespace trace {

/// @module{pw_trace_tokenized}

/// C++ alias for `pw_trace_EventType`.
using EventType = pw_trace_EventType;

/// @endmodule

namespace internal {

// Simple ring buffer which is suitable for use in a critical section.
template <size_t kSize>
class TraceQueue {
 public:
  struct QueueEventBlock {
    uint32_t trace_token;
    EventType event_type;
    const char* module;
    uint32_t trace_id;
    uint8_t flags;
    size_t data_size;
    std::byte data_buffer[PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES];
  };

  pw::Status TryPushBack(uint32_t trace_token,
                         EventType event_type,
                         const char* module,
                         uint32_t trace_id,
                         uint8_t flags,
                         const void* data_buffer,
                         size_t data_size) {
    if (IsFull()) {
      return pw::Status::ResourceExhausted();
    }
    if (data_size > PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES) {
      return pw::Status::InvalidArgument();
    }
    event_queue_[head_].trace_token = trace_token;
    event_queue_[head_].event_type = event_type;
    event_queue_[head_].module = module;
    event_queue_[head_].trace_id = trace_id;
    event_queue_[head_].flags = flags;
    event_queue_[head_].data_size = data_size;
    for (size_t i = 0; i < data_size; i++) {
      event_queue_[head_].data_buffer[i] =
          reinterpret_cast<const std::byte*>(data_buffer)[i];
    }
    head_ = (head_ + 1) % kSize;
    is_empty_ = false;
    return pw::OkStatus();
  }

  const volatile QueueEventBlock* PeekFront() const {
    if (IsEmpty()) {
      return nullptr;
    }
    return &event_queue_[tail_];
  }

  void PopFront() {
    if (!IsEmpty()) {
      tail_ = (tail_ + 1) % kSize;
      is_empty_ = (tail_ == head_);
    }
  }

  void Clear() {
    head_ = 0;
    tail_ = 0;
    is_empty_ = true;
  }

  bool IsEmpty() const { return is_empty_; }
  bool IsFull() const { return !is_empty_ && (head_ == tail_); }

 private:
  std::array<volatile QueueEventBlock, kSize> event_queue_;
  volatile size_t head_ = 0;  // Next write
  volatile size_t tail_ = 0;  // Next read
  volatile bool is_empty_ =
      true;  // Used to distinquish if head==tail is empty or full
};

}  // namespace internal

/// @module{pw_trace_tokenized}

class Callbacks;

/// C++ interface to the tokenized trace backend.
///
/// Example:
/// @code{.cpp}
/// pw::trace::GetTokenizedTracer().Enable(true);
/// @endcode
class TokenizedTracer {
 public:
  /// Constructs a `TokenizedTracer` backed by `callbacks`.
  ///
  /// @param[in] callbacks Callback and sink registry used by this tracer.
  TokenizedTracer(Callbacks& callbacks) : callbacks_(callbacks) {}

  /// Enables or disables trace capture. Enabling resets the internal event
  /// queue and timestamp delta base.
  ///
  /// @param[in] enable `true` to enable tracing, `false` to disable tracing.
  void Enable(bool enable) {
    if (enable != enabled_ && enable) {
      event_queue_.Clear();
      last_trace_time_ = 0;
    }
    enabled_ = enable;
  }

  /// Checks whether tracing is currently enabled.
  ///
  /// @returns `true` if tracing is enabled, `false` otherwise.
  bool IsEnabled() const { return enabled_; }

  /// Processes a tokenized trace event, invoking registered event callbacks and
  /// forwarding the encoded event to registered sinks when enabled.
  ///
  /// @param[in] trace_token Tokenized metadata identifier for the event.
  /// @param[in] event_type Category of the trace event.
  /// @param[in] module Module name (`PW_TRACE_MODULE_NAME`).
  /// @param[in] trace_id Runtime trace ID, or `PW_TRACE_TRACE_ID_DEFAULT`.
  /// @param[in] flags Compile-time flags value.
  /// @param[in] data_buffer Optional attached payload buffer, or `nullptr`.
  /// @param[in] data_size Size of `data_buffer` in bytes.
  void HandleTraceEvent(uint32_t trace_token,
                        EventType event_type,
                        const char* module,
                        uint32_t trace_id,
                        uint8_t flags,
                        const void* data_buffer,
                        size_t data_size);

 private:
  using TraceQueue = internal::TraceQueue<PW_TRACE_QUEUE_SIZE_EVENTS>;
  PW_TRACE_TIME_TYPE last_trace_time_ = 0;
  bool enabled_ = false;
  TraceQueue event_queue_;
  Callbacks& callbacks_;

  void HandleNextItemInQueue(
      const volatile TraceQueue::QueueEventBlock* event_block);
};

/// Returns the global `TokenizedTracer` instance.
///
/// @returns Reference to the global tokenized tracer.
TokenizedTracer& GetTokenizedTracer();

/// @endmodule
}  // namespace trace

}  // namespace pw
#endif  // __cplusplus

/// @module{pw_trace_tokenized}

/// Enables or disables tokenized tracing at runtime.
///
/// @param[in] enabled `true` to enable tracing, `false` to disable tracing.
#define PW_TRACE_SET_ENABLED(enabled) pw_trace_Enable(enabled)

/// Generates the compile-time `uint32_t` token value for a non-data trace
/// event so callbacks can match specific events (for example, as triggers or
/// filters).
///
/// All arguments must match the trace call site exactly. If the trace event
/// does not specify a group, pass `PW_TRACE_GROUP_LABEL_DEFAULT`.
///
/// For example, to skip a specific trace event in an event callback:
///
/// @code{.cpp}
/// pw_trace_TraceEventReturnFlags TraceEventCallback(
///     void* /* user_data */, pw_trace_tokenized_TraceEvent* event) {
///   constexpr uint32_t kSkipTraceRef =
///       PW_TRACE_REF(PW_TRACE_TYPE_INSTANT,
///                    "test_module",  // Module
///                    "test_label",   // Label
///                    PW_TRACE_FLAGS_DEFAULT,
///                    PW_TRACE_GROUP_LABEL_DEFAULT);
///   if (event->trace_token == kSkipTraceRef) {
///     return PW_TRACE_EVENT_RETURN_FLAGS_SKIP_EVENT;
///   }
///   return 0;
/// }
/// @endcode
///
/// @param[in] event_type The `PW_TRACE_TYPE_*` macro for the event.
/// @param[in] module Module name string literal (`PW_TRACE_MODULE_NAME`).
/// @param[in] label Event label string literal.
/// @param[in] flags Flags value (`PW_TRACE_FLAGS_DEFAULT` if default).
/// @param[in] group Group label string literal (`PW_TRACE_GROUP_LABEL_DEFAULT`
/// if ungrouped).
///
/// @returns The `uint32_t` token in the `"trace"` tokenizer domain.
#define PW_TRACE_REF(event_type, module, label, flags, group)          \
  PW_TOKENIZE_STRING_DOMAIN("trace",                                   \
                            PW_STRINGIFY(event_type) "|" PW_STRINGIFY( \
                                flags) "|" module "|" group "|" label)

/// Generates the compile-time `uint32_t` token value for a trace event with
/// attached data (`PW_TRACE_*_DATA*`) so callbacks can match specific events.
///
/// All arguments must match the trace call site exactly. Runtime values
/// (`trace_id` and `data`) are not part of the token. If the trace event does
/// not specify a group, pass `PW_TRACE_GROUP_LABEL_DEFAULT`.
///
/// @param[in] event_type The `PW_TRACE_TYPE_*` macro for the event.
/// @param[in] module Module name string literal (`PW_TRACE_MODULE_NAME`).
/// @param[in] label Event label string literal.
/// @param[in] flags Flags value (`PW_TRACE_FLAGS_DEFAULT` if default).
/// @param[in] group Group label string literal (`PW_TRACE_GROUP_LABEL_DEFAULT`
/// if ungrouped).
/// @param[in] type Data format string literal passed to the `*_DATA` trace
/// macro (for example, `"@pw_py_struct_fmt:B"`).
///
/// @returns The `uint32_t` token in the `"trace"` tokenizer domain.
#define PW_TRACE_REF_DATA(event_type, module, label, flags, group, type)    \
  PW_TOKENIZE_STRING_DOMAIN(                                                \
      "trace",                                                              \
      PW_STRINGIFY(event_type) "|" PW_STRINGIFY(flags) "|" module "|" group \
                                                       "|" label "|" type)

/// Built-in data format string indicating that the 4-byte trace payload is a
/// little-endian token to detokenize as the event label.
#define PW_TRACE_TOKENIZED_TOKEN_LABEL "@pw_trace_tokenized_token_label"

/// @endmodule

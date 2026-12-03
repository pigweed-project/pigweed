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

// Configurable options for the tokenized trace module.
#pragma once

#ifdef __cplusplus
#include <cstddef>
#include <cstdint>
#else
#include <stddef.h>
#include <stdint.h>
#endif  // __cplusplus

/// @module{pw_trace_tokenized}

/// Since not all strings are tokenizeable, labels can be passed as arguments.
/// `PW_TRACE_CONFIG_ARG_LABEL_SIZE_BYTES` configures the maximum number of
/// characters to include, if more are provided the string will be clipped.
#ifndef PW_TRACE_CONFIG_ARG_LABEL_SIZE_BYTES
#define PW_TRACE_CONFIG_ARG_LABEL_SIZE_BYTES 20
#endif  // PW_TRACE_CONFIG_ARG_LABEL_SIZE_BYTES

/// The number of events which can be queued up internally. This is needed to
/// support concurrent trace events.
#ifndef PW_TRACE_QUEUE_SIZE_EVENTS
#define PW_TRACE_QUEUE_SIZE_EVENTS 5
#endif  // PW_TRACE_QUEUE_SIZE_EVENTS

// --- Config options for time source ----

/// The type for trace time.
#ifndef PW_TRACE_TIME_TYPE
#define PW_TRACE_TIME_TYPE uint32_t
#endif  // PW_TRACE_TIME_TYPE

/// Returns the current timestamp for a trace event. Must be provided by the
/// platform.
///
/// @returns The current trace timestamp in ticks.
extern PW_TRACE_TIME_TYPE pw_trace_GetTraceTime(void);

/// Returns the tick rate of `pw_trace_GetTraceTime` in ticks per second. Must
/// be provided by the platform.
///
/// @returns The number of trace clock ticks per second.
extern size_t pw_trace_GetTraceTimeTicksPerSecond(void);

/// Computes the elapsed time delta between two `PW_TRACE_TIME_TYPE` values.
///
/// The default implementation subtracts `last_time` from `current_time`. This
/// is suitable in either of these cases:
///
/// * Timestamp values never wrap.
/// * `PW_TRACE_TIME_TYPE` is unsigned and timestamp values wrap at most once
///   between consecutive trace events.
///
/// In C++, the default implementation requires `PW_TRACE_TIME_TYPE` to be
/// unsigned regardless of wrapping; signed types must override this macro even
/// if timestamps never wrap. Override this macro if your platform's trace clock
/// does not meet these requirements.
///
/// @param[in] last_time Timestamp of the previous trace event.
/// @param[in] current_time Timestamp of the current trace event.
///
/// @returns The elapsed ticks between `last_time` and `current_time`, as a
/// `PW_TRACE_TIME_TYPE`.
#ifndef PW_TRACE_GET_TIME_DELTA
#define PW_TRACE_GET_TIME_DELTA(last_time, current_time) \
  ((current_time) - (last_time))
#ifdef __cplusplus

#include <type_traits>

#include "pw_varint/varint.h"

static_assert(
    std::is_unsigned<PW_TRACE_TIME_TYPE>::value,
    "Default time delta implementation only works for unsigned time types.");
#endif  // __cplusplus
#endif  // PW_TRACE_GET_TIME_DELTA

// --- Config options for callbacks ----

/// The maximum number of event callbacks which can be registered at a time.
#ifndef PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS
#define PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS 2
#endif  // PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS

/// The maximum number of encoded event sinks which can be registered at a time.
#ifndef PW_TRACE_CONFIG_MAX_SINKS
#define PW_TRACE_CONFIG_MAX_SINKS 2
#endif  // PW_TRACE_CONFIG_MAX_SINKS

// --- Config options for optional trace buffer ---

/// The size in bytes of the optional trace buffer. The buffer is automatically
/// registered at boot if the buffer size is not 0.
#ifndef PW_TRACE_BUFFER_SIZE_BYTES
#define PW_TRACE_BUFFER_SIZE_BYTES 256
#endif  // PW_TRACE_BUFFER_SIZE_BYTES

#ifndef PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES
#ifndef PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES
/// Maximum attached payload data size in bytes per trace event.
///
/// Used both to calculate `PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES` and to size
/// the per-event payload buffer in `TokenizedTracer`'s internal queue. Trace
/// events with a payload larger than this limit are dropped when enqueued.
#define PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES (32)
#endif  // PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES

#ifndef PW_TRACE_BUFFER_MAX_HEADER_SIZE_BYTES
/// Worst-case encoded header size in bytes (token, delta timestamp varint, and
/// trace ID varint) used to calculate `PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES`.
#define PW_TRACE_BUFFER_MAX_HEADER_SIZE_BYTES                                  \
  (pw::varint::kMaxVarint64SizeBytes) +     /* worst case delta time varint */ \
      (sizeof(uint32_t)) +                  /* trace token size */             \
      (pw::varint::kMaxVarint64SizeBytes) + /* worst case trace id varint */
#endif  // PW_TRACE_BUFFER_MAX_HEADER_SIZE_BYTES

/// The maximum size in bytes of any single encoded trace event (including the
/// token, timestamp delta, trace ID, and attached data). Any trace event larger
/// than this size is dropped by the trace buffer.
#define PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES \
  PW_TRACE_BUFFER_MAX_HEADER_SIZE_BYTES + PW_TRACE_BUFFER_MAX_DATA_SIZE_BYTES
#endif  // PW_TRACE_BUFFER_MAX_BLOCK_SIZE_BYTES

/// @endmodule

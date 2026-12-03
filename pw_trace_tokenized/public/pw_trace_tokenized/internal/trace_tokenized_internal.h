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

#pragma once

// IWYU pragma: private, include "pw_trace_tokenized/trace_tokenized.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pw_preprocessor/arguments.h"
#include "pw_preprocessor/util.h"

// Because __FUNCTION__ is not a string literal to the preprocessor it can't be
// tokenized. So this backend redefines the implementation to instead use the
// file name and line number.
// TODO(rgoliver): A build step could be added which checks the token dictionary
// for these and uses add2line to replace the database with the function names.
#define PW_TRACE_FUNCTION_LABEL_FILE_LINE(file, line) \
  "[" PW_STRINGIFY(file) ":" PW_STRINGIFY(line) "]"
#define PW_TRACE_FUNCTION_LABEL \
  PW_TRACE_FUNCTION_LABEL_FILE_LINE(__FILE__, __LINE__)

// Enable these trace types
#define PW_TRACE_TYPE_INSTANT PW_TRACE_EVENT_TYPE_INSTANT
#define PW_TRACE_TYPE_INSTANT_GROUP PW_TRACE_EVENT_TYPE_INSTANT_GROUP

#define PW_TRACE_TYPE_DURATION_START PW_TRACE_EVENT_TYPE_DURATION_START
#define PW_TRACE_TYPE_DURATION_END PW_TRACE_EVENT_TYPE_DURATION_END

#define PW_TRACE_TYPE_DURATION_GROUP_START \
  PW_TRACE_EVENT_TYPE_DURATION_GROUP_START
#define PW_TRACE_TYPE_DURATION_GROUP_END PW_TRACE_EVENT_TYPE_DURATION_GROUP_END

#define PW_TRACE_TYPE_ASYNC_START PW_TRACE_EVENT_TYPE_ASYNC_START
#define PW_TRACE_TYPE_ASYNC_INSTANT PW_TRACE_EVENT_TYPE_ASYNC_STEP
#define PW_TRACE_TYPE_ASYNC_END PW_TRACE_EVENT_TYPE_ASYNC_END

PW_EXTERN_C_START

/// @module{pw_trace_tokenized}

/// Type of a tokenized trace event.
typedef enum {
  /// Invalid or unrecognized trace event type.
  PW_TRACE_EVENT_TYPE_INVALID = 0,
  /// Instant event with only a label.
  PW_TRACE_EVENT_TYPE_INSTANT = 1,
  /// Instant event with a label and a group.
  PW_TRACE_EVENT_TYPE_INSTANT_GROUP = 2,
  /// Asynchronous start event with a label, group, and trace ID.
  PW_TRACE_EVENT_TYPE_ASYNC_START = 3,
  /// Asynchronous step (instant) event with a label, group, and trace ID.
  PW_TRACE_EVENT_TYPE_ASYNC_STEP = 4,
  /// Asynchronous end event with a label, group, and trace ID.
  PW_TRACE_EVENT_TYPE_ASYNC_END = 5,
  /// Duration start event with only a label.
  PW_TRACE_EVENT_TYPE_DURATION_START = 6,
  /// Duration end event with only a label.
  PW_TRACE_EVENT_TYPE_DURATION_END = 7,
  /// Duration start event with a label and a group.
  PW_TRACE_EVENT_TYPE_DURATION_GROUP_START = 8,
  /// Duration end event with a label and a group.
  PW_TRACE_EVENT_TYPE_DURATION_GROUP_END = 9,
} pw_trace_EventType;

/// Runtime representation of a trace event passed to `pw_trace_EventCallback`
/// before encoding.
///
/// Event callbacks may modify the runtime fields (`trace_id`, `data_size`, and
/// `data_buffer`) before the event is encoded and dispatched to sinks.
typedef struct {
  /// Tokenized identifier for the event's compile-time metadata.
  uint32_t trace_token;
  /// Event category.
  pw_trace_EventType event_type;
  /// Module name (`PW_TRACE_MODULE_NAME`) where the event originated.
  const char* module;
  /// Compile-time flags associated with the event.
  uint8_t flags;
  /// Runtime trace ID used to correlate asynchronous events; modifiable by
  /// event callbacks.
  uint32_t trace_id;
  /// Size in bytes of `data_buffer`; modifiable by event callbacks.
  size_t data_size;
  /// Optional payload buffer attached to the event; modifiable by event
  /// callbacks.
  const void* data_buffer;
} pw_trace_tokenized_TraceEvent;

/// Checks whether tokenized tracing is currently enabled.
///
/// @returns `true` if tracing is enabled, `false` otherwise.
bool pw_trace_IsEnabled(void);

/// @endmodule

// This should not be called directly, instead use the PW_TRACE_* macros.
void pw_trace_TraceEvent(uint32_t trace_token,
                         pw_trace_EventType event_type,
                         const char* module,
                         uint32_t trace_id,
                         uint8_t flags,
                         const void* data_buffer,
                         size_t data_size);

// This should not be called directly, insted: PW_TRACE_SET_ENABLED
void pw_trace_Enable(bool enabled);

PW_EXTERN_C_END

// These are what the facade actually calls.
#define PW_TRACE(event_type, flags, label, group, trace_id)                  \
  do {                                                                       \
    static const uint32_t kLabelToken =                                      \
        PW_TRACE_REF(event_type, PW_TRACE_MODULE_NAME, label, flags, group); \
    pw_trace_TraceEvent(kLabelToken,                                         \
                        event_type,                                          \
                        PW_TRACE_MODULE_NAME,                                \
                        trace_id,                                            \
                        flags,                                               \
                        NULL,                                                \
                        0);                                                  \
  } while (0)

#define PW_TRACE_DATA(                                                \
    event_type, flags, label, group, trace_id, type, data, size)      \
  do {                                                                \
    static const uint32_t kLabelToken = PW_TRACE_REF_DATA(            \
        event_type, PW_TRACE_MODULE_NAME, label, flags, group, type); \
    pw_trace_TraceEvent(kLabelToken,                                  \
                        event_type,                                   \
                        PW_TRACE_MODULE_NAME,                         \
                        trace_id,                                     \
                        flags,                                        \
                        data,                                         \
                        size);                                        \
  } while (0)

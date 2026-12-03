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
// The file provides the API for working with callbacks and sinks for the
// tokenized trace module.

#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "pw_span/span.h"
#include "pw_status/status.h"
#include "pw_trace_tokenized/config.h"
#include "pw_trace_tokenized/trace_tokenized.h"

PW_EXTERN_C_START

/// @module{pw_trace_tokenized}

/// Controls whether a `pw_trace_EventCallback` is invoked when tracing is
/// disabled.
typedef enum {
  /// Invoke the callback only while tracing is enabled.
  PW_TRACE_CALL_ONLY_WHEN_ENABLED = 0,
  /// Invoke the callback on every trace event even while tracing is disabled,
  /// allowing callbacks to trigger tracing on when specific events occur.
  PW_TRACE_CALL_ON_EVERY_EVENT = 1,
} pw_trace_ShouldCallOnEveryEvent;

/// Flag values returned by `pw_trace_EventCallback` in a
/// `pw_trace_TraceEventReturnFlags` bitmask.
enum {
  /// Process the event normally.
  PW_TRACE_EVENT_RETURN_FLAGS_NONE = 0,
  /// Skip encoding and emitting this trace event.
  PW_TRACE_EVENT_RETURN_FLAGS_SKIP_EVENT = 1 << 0,
  /// Disable tracing after finishing processing this trace event.
  PW_TRACE_EVENT_RETURN_FLAGS_DISABLE_AFTER_PROCESSING = 1 << 1
};

/// Bitmask of `PW_TRACE_EVENT_RETURN_FLAGS_*` values returned by
/// `pw_trace_EventCallback` to adjust runtime trace behavior.
typedef uint32_t pw_trace_TraceEventReturnFlags;

/// Handle used to unregister a registered `pw_trace_EventCallback`.
typedef size_t pw_trace_EventCallbackHandle;

/// Callback invoked when a trace event occurs, before the event is encoded or
/// sent to sinks.
///
/// The callback executes in the context of the traced task, so it must be
/// lightweight and ISR-safe if tracing is used within ISRs. It may modify the
/// runtime fields of `event` (`trace_id`, `data_buffer`, and `data_size`) and
/// return `PW_TRACE_EVENT_RETURN_FLAGS_*` bits to skip the sample or disable
/// tracing after processing it.
///
/// @note Because callbacks run while holding the trace event lock, they must
/// not register or unregister callbacks or sinks, or trigger other trace
/// events.
///
/// @param[in] user_data Application-provided context pointer passed to
/// `pw_trace_RegisterEventCallback`.
/// @param[in,out] event The trace event being processed.
///
/// @returns A bitmask of `PW_TRACE_EVENT_RETURN_FLAGS_*` flags (`0` /
/// `PW_TRACE_EVENT_RETURN_FLAGS_NONE` for normal processing).
typedef pw_trace_TraceEventReturnFlags (*pw_trace_EventCallback)(
    void* user_data, pw_trace_tokenized_TraceEvent* event);

/// Registers an event callback to be invoked when trace events occur.
///
/// @param[in] callback Function invoked on trace events.
/// @param[in] called_on_every_event Whether `callback` should be invoked even
/// while tracing is disabled (`PW_TRACE_CALL_ON_EVERY_EVENT`) or only when
/// tracing is enabled (`PW_TRACE_CALL_ONLY_WHEN_ENABLED`).
/// @param[in] user_data Optional application context pointer passed to
/// `callback`.
/// @param[out] handle Optional output handle that can later be passed to
/// `pw_trace_UnregisterEventCallback`; may be `NULL`.
///
/// @returns
/// * @OK: The callback was registered.
/// * @RESOURCE_EXHAUSTED: All `PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS` callback
///   slots are in use.
pw_Status pw_trace_RegisterEventCallback(
    pw_trace_EventCallback callback,
    pw_trace_ShouldCallOnEveryEvent called_on_every_event,
    void* user_data,
    pw_trace_EventCallbackHandle* handle);

/// Unregisters a previously registered event callback so it receives no further
/// events.
///
/// @param[in] handle Handle obtained from `pw_trace_RegisterEventCallback`.
///
/// @returns
/// * @OK: The callback was unregistered.
/// * @INVALID_ARGUMENT: @p handle is out of range.
pw_Status pw_trace_UnregisterEventCallback(pw_trace_EventCallbackHandle handle);

/// Sink callback invoked at the start of an encoded trace event block before
/// any bytes are emitted via `pw_trace_SinkAddBytes`.
///
/// Tracing serializes sink sequences under an internal lock, so every
/// `pw_trace_SinkStartBlock` call has a matching `pw_trace_SinkEndBlock` call
/// before another sequence starts, and the total bytes passed across
/// `pw_trace_SinkAddBytes` calls match `size`.
///
/// @note Called while tracing is locked (which may be a critical section);
/// perform only fast operations and do not register or unregister sinks or
/// callbacks, or trigger other trace events.
///
/// @param[in] user_data Application-provided context pointer passed to
/// `pw_trace_RegisterSink`.
/// @param[in] size Total size in bytes of the encoded trace event block.
typedef void (*pw_trace_SinkStartBlock)(void* user_data, size_t size);

/// Sink callback invoked one or more times per trace event with chunks of
/// encoded trace bytes.
///
/// @note Called while tracing is locked; do not register or unregister sinks or
/// callbacks, or trigger other trace events.
///
/// @param[in] user_data Application-provided context pointer passed to
/// `pw_trace_RegisterSink`.
/// @param[in] bytes Pointer to a chunk of encoded trace event bytes.
/// @param[in] size Number of bytes in `bytes`.
typedef void (*pw_trace_SinkAddBytes)(void* user_data,
                                      const void* bytes,
                                      size_t size);

/// Sink callback invoked after all bytes of an encoded trace event block have
/// been emitted via `pw_trace_SinkAddBytes`.
///
/// @note Called while tracing is locked; do not register or unregister sinks or
/// callbacks, or trigger other trace events.
///
/// @param[in] user_data Application-provided context pointer passed to
/// `pw_trace_RegisterSink`.
typedef void (*pw_trace_SinkEndBlock)(void* user_data);

/// Handle used to unregister a registered trace sink.
typedef size_t pw_trace_SinkHandle;

/// Registers a data sink to receive encoded trace events.
///
/// Sinks are invoked only for events that are processed (tracing is enabled and
/// the event is not skipped). Not all callbacks are required; `NULL` may be
/// passed for any callback that the sink does not need.
///
/// @param[in] start_func Optional callback invoked at the start of each block;
/// may be `NULL`.
/// @param[in] add_bytes_func Optional callback invoked with chunks of encoded
/// bytes; may be `NULL`.
/// @param[in] end_block_func Optional callback invoked at the end of each
/// block; may be `NULL`.
/// @param[in] user_data Optional application context pointer passed to the sink
/// callbacks.
/// @param[out] handle Optional output handle that can later be passed to
/// `pw_trace_UnregisterSink`; may be `NULL`.
///
/// @returns
/// * @OK: The sink was registered.
/// * @RESOURCE_EXHAUSTED: All `PW_TRACE_CONFIG_MAX_SINKS` sink slots are in
///   use.
pw_Status pw_trace_RegisterSink(pw_trace_SinkStartBlock start_func,
                                pw_trace_SinkAddBytes add_bytes_func,
                                pw_trace_SinkEndBlock end_block_func,
                                void* user_data,
                                pw_trace_SinkHandle* handle);

/// Unregisters a previously registered sink so it stops receiving trace data.
///
/// @param[in] handle Handle obtained from `pw_trace_RegisterSink`.
///
/// @returns
/// * @OK: The sink was unregistered.
/// * @INVALID_ARGUMENT: @p handle is out of range.
pw_Status pw_trace_UnregisterSink(pw_trace_SinkHandle handle);

/// @endmodule

PW_EXTERN_C_END

#ifdef __cplusplus
namespace pw {
namespace trace {

/// @module{pw_trace_tokenized}

/// C++ registry for tokenized trace event callbacks and encoded data sinks.
///
/// Example:
/// @code{.cpp}
/// pw::trace::GetCallbacks().UnregisterAllSinks();
/// @endcode
class Callbacks {
 public:
  /// Controls whether an event callback is invoked while tracing is disabled.
  enum CallOnEveryEvent {
    /// Invoke the callback only while tracing is enabled.
    kCallOnlyWhenEnabled = PW_TRACE_CALL_ONLY_WHEN_ENABLED,
    /// Invoke the callback on every event even while tracing is disabled.
    kCallOnEveryEvent = PW_TRACE_CALL_ON_EVERY_EVENT,
  };
  /// Alias for `pw_trace_SinkStartBlock`.
  using SinkStartBlock = pw_trace_SinkStartBlock;
  /// Alias for `pw_trace_SinkAddBytes`.
  using SinkAddBytes = pw_trace_SinkAddBytes;
  /// Alias for `pw_trace_SinkEndBlock`.
  using SinkEndBlock = pw_trace_SinkEndBlock;
  /// Alias for `pw_trace_SinkHandle`.
  using SinkHandle = pw_trace_SinkHandle;

  /// Registered callbacks and context pointer for a single data sink slot.
  struct SinkCallbacks {
    /// Application context pointer passed to the sink callbacks.
    void* user_data;
    /// Optional start-of-block callback.
    SinkStartBlock start_block;
    /// Optional byte-chunk callback.
    SinkAddBytes add_bytes;
    /// Optional end-of-block callback.
    SinkEndBlock end_block;
  };
  /// Alias for `pw_trace_EventCallback`.
  using EventCallback = pw_trace_EventCallback;
  /// Alias for `pw_trace_EventCallbackHandle`.
  using EventCallbackHandle = pw_trace_EventCallbackHandle;
  /// Alias for `pw_trace_tokenized_TraceEvent`.
  using TraceEvent = pw_trace_tokenized_TraceEvent;

  /// Registered callback, mode, and context pointer for an event callback slot.
  struct EventCallbacks {
    /// Application context pointer passed to `callback`.
    void* user_data;
    /// Event callback function.
    EventCallback callback;
    /// Whether `callback` is invoked when tracing is disabled.
    CallOnEveryEvent called_on_every_event;
  };

  /// Registers a data sink to receive encoded trace events.
  ///
  /// @param[in] start_func Optional callback invoked at the start of each
  /// block; may be `nullptr`.
  /// @param[in] add_bytes_func Optional callback invoked with chunks of encoded
  /// bytes; may be `nullptr`.
  /// @param[in] end_block_func Optional callback invoked at the end of each
  /// block; may be `nullptr`.
  /// @param[in] user_data Optional context pointer passed to the sink
  /// callbacks.
  /// @param[out] handle Optional output handle for unregistering the sink.
  ///
  /// @returns
  /// * @OK: The sink was registered.
  /// * @RESOURCE_EXHAUSTED: All `PW_TRACE_CONFIG_MAX_SINKS` sink slots are in
  ///   use.
  pw::Status RegisterSink(SinkStartBlock start_func,
                          SinkAddBytes add_bytes_func,
                          SinkEndBlock end_block_func,
                          void* user_data = nullptr,
                          SinkHandle* handle = nullptr);

  /// Unregisters a previously registered sink.
  ///
  /// @param[in] handle Handle returned by `RegisterSink`.
  ///
  /// @returns
  /// * @OK: The sink was unregistered.
  /// * @INVALID_ARGUMENT: @p handle is out of range.
  pw::Status UnregisterSink(SinkHandle handle);

  /// Unregisters all registered sinks.
  ///
  /// @returns
  /// * @OK: All sinks were unregistered.
  pw::Status UnregisterAllSinks();

  /// Looks up a sink slot by handle.
  ///
  /// @param[in] handle Sink handle to look up.
  ///
  /// @returns Pointer to the `SinkCallbacks` entry, or `nullptr` if @p handle
  /// is out of range.
  SinkCallbacks* GetSink(SinkHandle handle);

  /// Emits an encoded trace event header and payload to all registered sinks.
  ///
  /// @param[in] header Encoded event header bytes.
  /// @param[in] data Optional payload bytes attached to the event.
  void CallSinks(span<const std::byte> header, span<const std::byte> data);

  /// Registers an event callback.
  ///
  /// @param[in] callback Function invoked on trace events.
  /// @param[in] called_on_every_event Whether `callback` is invoked even while
  /// tracing is disabled.
  /// @param[in] user_data Optional context pointer passed to `callback`.
  /// @param[out] handle Optional output handle for unregistering the callback.
  ///
  /// @returns
  /// * @OK: The callback was registered.
  /// * @RESOURCE_EXHAUSTED: All `PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS` callback
  ///   slots are in use.
  pw::Status RegisterEventCallback(
      EventCallback callback,
      CallOnEveryEvent called_on_every_event = kCallOnlyWhenEnabled,
      void* user_data = nullptr,
      EventCallbackHandle* handle = nullptr);

  /// Unregisters a previously registered event callback.
  ///
  /// @param[in] handle Handle returned by `RegisterEventCallback`.
  ///
  /// @returns
  /// * @OK: The callback was unregistered.
  /// * @INVALID_ARGUMENT: @p handle is out of range.
  pw::Status UnregisterEventCallback(EventCallbackHandle handle);

  /// Unregisters all registered event callbacks.
  ///
  /// @returns
  /// * @OK: All event callbacks were unregistered.
  pw::Status UnregisterAllEventCallbacks();

  /// Looks up an event callback slot by handle.
  ///
  /// @param[in] handle Event callback handle to look up.
  ///
  /// @returns Pointer to the `EventCallbacks` entry, or `nullptr` if @p handle
  /// is out of range.
  EventCallbacks* GetEventCallback(EventCallbackHandle handle);

  /// Invokes all registered event callbacks matching `called_on_every_event`.
  ///
  /// @param[in] called_on_every_event Callback group to invoke.
  /// @param[in,out] event Trace event passed to each matching callback.
  ///
  /// @returns Bitwise OR of the flags returned by the invoked callbacks.
  pw_trace_TraceEventReturnFlags CallEventCallbacks(
      CallOnEveryEvent called_on_every_event, TraceEvent* event);

  /// Returns the number of registered callbacks configured with
  /// `kCallOnEveryEvent`.
  ///
  /// @returns Count of always-called event callbacks.
  size_t GetCalledOnEveryEventCount() const {
    return called_on_every_event_count_;
  }

 private:
  EventCallbacks event_callbacks_[PW_TRACE_CONFIG_MAX_EVENT_CALLBACKS];
  SinkCallbacks sink_callbacks_[PW_TRACE_CONFIG_MAX_SINKS];
  size_t called_on_every_event_count_ = 0;

  bool IsSinkFree(pw_trace_SinkHandle handle) {
    return sink_callbacks_[handle].start_block == nullptr &&
           sink_callbacks_[handle].add_bytes == nullptr &&
           sink_callbacks_[handle].end_block == nullptr;
  }
};

/// Returns the global tokenized trace `Callbacks` registry.
///
/// @returns Reference to the global `Callbacks` instance.
Callbacks& GetCallbacks();

/// Convenience helper that registers an event callback or data sink on
/// construction (for example, when instantiated at global scope). C++ only.
class RegisterCallbackWhenCreated {
 public:
  /// Registers an event callback with `callbacks` upon construction.
  ///
  /// @param[in,out] callbacks Callback registry to register with.
  /// @param[in] event_callback Event callback function to register.
  /// @param[in] called_on_every_event Whether `event_callback` should be
  /// invoked even while tracing is disabled.
  /// @param[in] user_data Optional context pointer passed to `event_callback`.
  RegisterCallbackWhenCreated(
      Callbacks& callbacks,
      Callbacks::EventCallback event_callback,
      Callbacks::CallOnEveryEvent called_on_every_event =
          Callbacks::kCallOnlyWhenEnabled,
      void* user_data = nullptr)
      : callbacks_(callbacks) {
    callbacks_
        .RegisterEventCallback(event_callback, called_on_every_event, user_data)
        .IgnoreError();  // TODO: b/242598609 - Handle Status properly
  }

  /// Registers a data sink with `callbacks` upon construction.
  ///
  /// @param[in,out] callbacks Callback registry to register with.
  /// @param[in] sink_start Optional start-of-block callback; may be `nullptr`.
  /// @param[in] sink_add_bytes Optional byte-chunk callback; may be `nullptr`.
  /// @param[in] sink_end Optional end-of-block callback; may be `nullptr`.
  /// @param[in] user_data Optional context pointer passed to the sink
  /// callbacks.
  RegisterCallbackWhenCreated(Callbacks& callbacks,
                              Callbacks::SinkStartBlock sink_start,
                              Callbacks::SinkAddBytes sink_add_bytes,
                              Callbacks::SinkEndBlock sink_end,
                              void* user_data = nullptr)
      : callbacks_(callbacks) {
    callbacks_.RegisterSink(sink_start, sink_add_bytes, sink_end, user_data)
        .IgnoreError();  // TODO: b/242598609 - Handle Status properly
  }

 private:
  Callbacks& callbacks_;
};

/// @endmodule

}  // namespace trace
}  // namespace pw
#endif  // __cplusplus

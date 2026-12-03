// Copyright 2023 The Pigweed Authors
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

#include <cstdint>
#include <optional>

#include "pw_status/status.h"
#include "pw_stream/stream.h"
#include "pw_trace_tokenized/trace_tokenized.h"

namespace pw::trace {

/// @module{pw_trace_tokenized}

/// Common base implementation for RPC trace services that start/stop tokenized
/// tracing and flush the trace buffer to a `stream::Writer`.
class BaseTraceService {
 public:
  /// Constructs a `BaseTraceService` and disables `tokenized_tracer`.
  ///
  /// @param[in] tokenized_tracer Tracer instance controlled by this service.
  /// @param[in] trace_writer Destination stream to which trace buffer contents
  /// are written when tracing stops.
  BaseTraceService(TokenizedTracer& tokenized_tracer,
                   stream::Writer& trace_writer);

  /// Sets the `pw_transfer` resource ID reported when tracing stops.
  ///
  /// @param[in] id Transfer resource ID.
  void SetTransferId(uint32_t id) { transfer_id_ = id; }

 protected:
  /// Clears the trace buffer and starts tracing.
  ///
  /// @returns
  /// * @OK: Tracing started.
  /// * @FAILED_PRECONDITION: Tracing is already enabled.
  Status Start();

  /// Stops tracing and writes the deringed trace buffer to `trace_writer`.
  ///
  /// @returns
  /// * @OK: Tracing stopped and trace data was written.
  /// * @FAILED_PRECONDITION: Tracing is not currently enabled.
  /// * @UNAVAILABLE: The trace buffer is empty or corrupted.
  /// * Any error status returned by `stream::Writer::Write`.
  Status Stop();

 private:
  TokenizedTracer& tokenized_tracer_;
  stream::Writer& trace_writer_;

 protected:
  /// Optional `pw_transfer` resource ID populated in stop responses.
  std::optional<uint32_t> transfer_id_;
};

/// @endmodule

}  // namespace pw::trace

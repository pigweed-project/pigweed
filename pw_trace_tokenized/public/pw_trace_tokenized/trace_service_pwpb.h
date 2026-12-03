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

#include "pw_trace_protos/trace_service.rpc.pwpb.h"
#include "pw_trace_tokenized/base_trace_service.h"

namespace pw::trace {

/// @module{pw_trace_tokenized}

class TraceService final
    : public proto::pw_rpc::pwpb::TraceService::Service<TraceService>,
      public BaseTraceService {
 public:
  /// Constructs a `pw_protobuf` `TraceService` controlling `tokenized_tracer`
  /// and writing stopped trace data to `trace_writer`.
  ///
  /// @param[in] tokenized_tracer Tracer instance controlled by this service.
  /// @param[in] trace_writer Destination stream for trace data on `Stop`.
  TraceService(TokenizedTracer& tokenized_tracer, stream::Writer& trace_writer);

  /// Clears the trace buffer and starts tracing (`trace_service.proto`
  /// `pw_protobuf` RPC).
  ///
  /// @param[in] request Start request message.
  /// @param[out] response Start response message.
  ///
  /// @returns
  /// * @OK: Tracing started.
  /// * @FAILED_PRECONDITION: Tracing is already enabled.
  Status Start(const proto::pwpb::StartRequest::Message& request,
               proto::pwpb::StartResponse::Message& response);

  /// Stops tracing and flushes buffered trace data to the configured writer
  /// (`trace_service.proto` `pw_protobuf` RPC).
  ///
  /// @param[in] request Stop request message.
  /// @param[out] response Stop response populated with the optional transfer
  /// ID.
  ///
  /// @returns
  /// * @OK: Tracing stopped and trace data was written.
  /// * @FAILED_PRECONDITION: Tracing is not currently enabled.
  /// * @UNAVAILABLE: The trace buffer is empty or corrupted.
  /// * Any error status returned by `stream::Writer::Write`.
  Status Stop(const proto::pwpb::StopRequest::Message& request,
              proto::pwpb::StopResponse::Message& response);

  /// Queries the platform trace clock tick period (`trace_service.proto`
  /// `pw_protobuf` RPC).
  ///
  /// @param[in] request Clock parameters request message.
  /// @param[out] response Populated with the clock tick period from
  /// `pw_trace_GetTraceTimeTicksPerSecond()`.
  ///
  /// @returns
  /// * @OK: `response` was populated.
  Status GetClockParameters(
      const proto::pwpb::ClockParametersRequest::Message& request,
      proto::pwpb::ClockParametersResponse::Message& response);
};

/// @endmodule

}  // namespace pw::trace

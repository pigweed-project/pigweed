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
#pragma once

#include "pw_trace_protos/trace_rpc.rpc.pb.h"

namespace pw::trace {

class TokenizedTracer;

/// @module{pw_trace_tokenized}

/// `pw_rpc` service for controlling tokenized tracing and retrieving trace
/// data.
///
/// Provided in two protobuf flavors:
/// * `pw_trace_tokenized/trace_rpc_service_nanopb.h` (Nanopb: `Enable`,
///   `IsEnabled`, and server-streaming `GetTraceData`) — deprecated; prefer
///   `pw_trace_tokenized/trace_service_pwpb.h` for new projects.
/// * `pw_trace_tokenized/trace_service_pwpb.h` (`pw_protobuf`: `Start`, `Stop`,
///   and `GetClockParameters`).
class TraceService final
    : public pw_rpc::nanopb::TraceService::Service<TraceService> {
 public:
  /// Constructs a Nanopb `TraceService` controlling `tokenized_tracer`.
  ///
  /// @param[in] tokenized_tracer Tracer instance controlled by this service.
  TraceService(TokenizedTracer& tokenized_tracer);

  /// Enables or disables tokenized tracing (`trace_rpc.proto` Nanopb RPC).
  ///
  /// @param[in] request Request specifying whether tracing should be enabled.
  /// @param[out] response Populated with the resulting enabled state.
  ///
  /// @returns
  /// * @OK: The tracer state was updated.
  pw::Status Enable(const pw_trace_TraceEnableMessage& request,
                    pw_trace_TraceEnableMessage& response);

  /// Queries whether tokenized tracing is currently enabled (`trace_rpc.proto`
  /// Nanopb RPC).
  ///
  /// @param[in] request Empty request message.
  /// @param[out] response Populated with the current enabled state.
  ///
  /// @returns
  /// * @OK: `response` was populated.
  pw::Status IsEnabled(const pw_trace_Empty& request,
                       pw_trace_TraceEnableMessage& response);

  /// Streams buffered trace entries to `writer` and drains the trace buffer
  /// (`trace_rpc.proto` Nanopb server-streaming RPC).
  ///
  /// @param[in] request Empty request message.
  /// @param[in,out] writer Server stream writer receiving trace data chunks.
  void GetTraceData(const pw_trace_Empty& request,
                    ServerWriter<pw_trace_TraceDataMessage>& writer);

 private:
  TokenizedTracer& tokenized_tracer_;
};

/// @endmodule

}  // namespace pw::trace

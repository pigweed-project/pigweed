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
// This files provides support to dump the trace buffer to the logging module.
#pragma once

#include "pw_status/status.h"

namespace pw {
namespace trace {

/// @module{pw_trace_tokenized}

/// Dumps the trace buffer to `pw_log` as Base64-encoded lines surrounded by
/// `[TRACE] begin` and `[TRACE] end` markers. Tracing is paused while the
/// buffer is drained and restored afterward.
///
/// For example, invoking `PW_TRACE_INSTANT` with `"test1"` and `"test2"` and
/// then calling `DumpTraceBufferToLog()` produces log output like:
///
/// @code{.unparsed}
/// [TRACE] begin
/// [TRACE] data: BWdDMRoABWj52YMB
/// [TRACE] end
/// @endcode
///
/// @returns
/// * @OK: The trace buffer was dumped to the log.
pw::Status DumpTraceBufferToLog();

/// @endmodule

}  // namespace trace
}  // namespace pw

// Copyright 2026 The Pigweed Authors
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

import * as googleProtobuf from 'google-protobuf';

// Generated `*_pb.js` files expect `goog` and `jspb` on `globalThis`. In Jest
// this is configured by test shims, so bootstrap them idempotently here for
// standalone browser bundles and non-Jest runtimes.
const globalObj = globalThis as unknown as Record<string, unknown>;
if (!globalObj.goog || !globalObj.jspb) {
  const gpModule = googleProtobuf as unknown as {
    default?: Record<string, unknown>;
  };
  const gp =
    gpModule.default ?? (googleProtobuf as unknown as Record<string, unknown>);
  if (!globalObj.goog) {
    globalObj.goog = gp;
  }
  if (!globalObj.jspb) {
    globalObj.jspb = (gp as { jspb?: unknown }).jspb ?? gp;
  }
}

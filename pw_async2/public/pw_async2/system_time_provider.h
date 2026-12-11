// Copyright 2024 The Pigweed Authors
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

#include "pw_async2/time_provider.h"
#include "pw_chrono/system_clock.h"
namespace pw::async2 {

/// @submodule{pw_async2,time}

/// Returns a `TimeProvider` using the "real" `SystemClock` and `SystemTimer`.
///
/// The returned `TimeProvider` is a global object that is never destroyed. It
/// may be used from any thread, and by tasks on any dispatcher.
///
/// Prefer to pass a `TimeProvider<chrono::SystemClock>&` to code that needs
/// timers rather than calling `GetSystemTimeProvider()` from within it. This
/// allows tests to use a `SimulatedTimeProvider` instead.
TimeProvider<chrono::SystemClock>& GetSystemTimeProvider();

/// @endsubmodule

}  // namespace pw::async2

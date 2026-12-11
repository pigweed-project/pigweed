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
#pragma once

#include "pw_async2/value_future.h"
namespace pw::async2 {

/// @submodule{pw_async2,futures}

/// A notification that multiple futures can wait on.
///
/// @warning `Wait()` returns a `VoidFuture`, which is a `ValueFuture`.
/// `ValueFuture` will be replaced, and the API of `Notification` may change
/// when it is. If your API returns a future from `Wait()`, alias it so that
/// your API does not change when this one does.
/// See https://pwbug.dev/596046408 for details.
///
/// Tasks often need to wait for a single event to occur. A task calls `Wait()`
/// to obtain a future that resolves once the notifier calls `Notify()`. The
/// future does not resolve to a value. Multiple tasks can wait on the same
/// notification, and `Notify()` wakes all of them. Call `Notify()` from any
/// context, including an interrupt handler.
///
/// @code{.cpp}
///   if (!notified_.is_pendable()) {
///     notified_ = notification_.Wait();
///   }
///   PW_AWAIT(notified_, cx);
/// @endcode
///
/// `Notify()` resolves every future that exists when it is called, whether or
/// not a task has pended it yet. A `Notification` does not remember that
/// `Notify()` was called. If no futures exist, `Notify()` does nothing, and a
/// future from a later `Wait()` waits for the next `Notify()`. To observe
/// every event, use a channel of `void` instead, which counts the
/// notifications sent to it.
///
/// A `Notification` must outlive its futures. Destroying a `Notification` that
/// still has unresolved futures crashes. Destroy or reset those futures first.
class Notification {
 public:
  constexpr Notification() = default;

  Notification(Notification&&) = default;
  Notification& operator=(Notification&&) = default;
  Notification(const Notification&) = delete;
  Notification& operator=(const Notification&) = delete;

  /// Returns a future that resolves the next time `Notify()` is called.
  ///
  /// Multiple futures can be obtained and will all resolve at once.
  VoidFuture Wait() { return provider_.Get(); }

  /// Resolves every future that exists and wakes the tasks waiting on them.
  /// Does nothing if there are none.
  ///
  /// This function is thread-safe and interrupt-safe.
  void Notify() { provider_.Resolve(); }

 private:
  BroadcastValueProvider<void> provider_;
};

/// @endsubmodule

}  // namespace pw::async2

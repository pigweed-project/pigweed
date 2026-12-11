// Copyright 2025 The Pigweed Authors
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

#include "pw_async2/runnable_dispatcher.h"
#include "pw_sync/thread_notification.h"

namespace pw::async2 {

/// @submodule{pw_async2,dispatchers}

/// Simple `RunnableDispatcher` implementation that uses a
/// `pw::sync::ThreadNotification` to wait for tasks to wake.
///
/// `BasicDispatcher` suits a thread that only runs tasks. If your tasks share
/// a thread with other work, you can implement your own dispatcher instead.
/// See `Dispatcher`.
///
/// `Post` and `Waker::Wake` are thread-safe and interrupt-safe with a
/// `BasicDispatcher`.
///
/// Destroying a `BasicDispatcher` deregisters any tasks that are still
/// registered with it.
class BasicDispatcher final : public RunnableDispatcher {
 public:
  BasicDispatcher() = default;

  ~BasicDispatcher() override { Terminate(); }

 private:
  void DoWake() override { notify_.release(); }

  void DoWaitForWake() override { notify_.acquire(); }

  pw::sync::ThreadNotification notify_;
};

/// @endsubmodule

}  // namespace pw::async2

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

#include <cinttypes>
#include <optional>

#include "pw_chrono/system_timer.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/thread_notification.h"

namespace chre {

class SystemTimerBase {
 public:
  SystemTimerBase()
      : timer_(std::in_place, [this](pw::chrono::SystemClock::time_point) {
          this->OnExpired();
        }) {}

 protected:
  void OnExpired();

  // CHRE serializes init(), set(), cancel(), and ~SystemTimer() externally
  // (e.g. via TimerPool). lock_ and callback_done_ synchronize the concurrent
  // timer expiry callback (OnExpired()) with destruction and re-entrant
  // set()/cancel() calls from within the callback.
  mutable pw::sync::InterruptSpinLock lock_;
  pw::sync::ThreadNotification callback_done_;
  bool is_active_ = false;
  bool initialized_ = false;
  bool callback_running_ = false;
  bool destroying_ = false;
  std::optional<pw::chrono::SystemTimer> timer_;
};

}  // namespace chre

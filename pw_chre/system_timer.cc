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
#include "chre/platform/system_timer.h"

#include <mutex>

#include "chre/platform/log.h"
#include "chre/util/time.h"

namespace chre {

void SystemTimerBase::OnExpired() {
  SystemTimerCallback* callback = nullptr;
  void* data = nullptr;

  {
    std::lock_guard lock(lock_);
    if (destroying_ || !is_active_) {
      return;
    }
    is_active_ = false;
    callback_running_ = true;
    SystemTimer* timer = static_cast<SystemTimer*>(this);
    callback = timer->mCallback;
    data = timer->mData;
  }

  if (callback != nullptr) {
    callback(data);
  }

  {
    std::lock_guard lock(lock_);
    callback_running_ = false;
    if (destroying_) {
      callback_done_.release();
    }
  }
}

SystemTimer::SystemTimer() {}

SystemTimer::~SystemTimer() {
  {
    std::lock_guard lock(lock_);
    destroying_ = true;
    is_active_ = false;
    initialized_ = false;
  }

  if (timer_.has_value()) {
    timer_->Cancel();
  }

  while (true) {
    {
      std::lock_guard lock(lock_);
      if (!callback_running_) {
        break;
      }
    }
    callback_done_.acquire();
  }

  // Explicitly destroy timer_ while the derived SystemTimer is still alive.
  // Relies on pw::chrono::SystemTimer::~SystemTimer()'s postcondition that any
  // backend-dispatched ExpiryCallback completes before timer_.reset() returns
  // and before SystemTimerBase members are destroyed.
  timer_.reset();
}

bool SystemTimer::init() {
  std::lock_guard lock(lock_);
  initialized_ = true;
  return initialized_;
}

bool SystemTimer::set(SystemTimerCallback* callback,
                      void* data,
                      Nanoseconds delay) {
  {
    std::lock_guard lock(lock_);
    if (!initialized_ || destroying_) {
      return false;
    }
  }

  timer_->Cancel();

  {
    std::lock_guard lock(lock_);
    if (!initialized_ || destroying_) {
      return false;
    }
    mCallback = callback;
    mData = data;
    is_active_ = true;
  }

  pw::chrono::SystemClock::duration interval =
      std::chrono::duration_cast<pw::chrono::SystemClock::duration>(
          std::chrono::nanoseconds(delay.toRawNanoseconds()));
  const pw::chrono::SystemClock::time_point now =
      pw::chrono::SystemClock::now();
  timer_->InvokeAt(now + interval);
  return true;
}

bool SystemTimer::cancel() {
  bool was_active = false;
  {
    std::lock_guard lock(lock_);
    if (!initialized_ || destroying_) {
      return false;
    }
    was_active = is_active_;
    is_active_ = false;
  }

  timer_->Cancel();
  return was_active;
}

bool SystemTimer::isActive() {
  std::lock_guard lock(lock_);
  return is_active_;
}

}  // namespace chre

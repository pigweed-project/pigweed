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

#include <zephyr/spinlock.h>

#include "pw_sync/interrupt_spin_lock.h"
#if PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION
#include "pw_assert/assert.h"
#endif

namespace pw::sync {

constexpr InterruptSpinLock::InterruptSpinLock()
    : native_type_{
          .lock = {},
#if PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION
          .locked = false,
#endif
          .key = {0},
      } {
}

inline bool InterruptSpinLock::try_lock() {
  // This backend will spin the current processor until the deadlock is
  // available and does not implement a 'try' mechanism. Recursive locking is
  // already detected by lock().
  lock();
  return true;
}

inline void InterruptSpinLock::lock() {
  k_spinlock_key_t key = k_spin_lock(&native_type_.lock);
#if PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION
  // On uniprocessor builds without CONFIG_SPIN_VALIDATE, k_spin_lock() only
  // masks interrupts and cannot deadlock or assert, so crash on recursive lock.
  PW_DASSERT(!native_type_.locked);
  native_type_.locked = true;
#endif
  native_type_.key = key;
}

inline void InterruptSpinLock::unlock() {
#if PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION
  native_type_.locked = false;
#endif
  k_spin_unlock(&native_type_.lock, native_type_.key);
}

inline InterruptSpinLock::native_handle_type
InterruptSpinLock::native_handle() {
  return native_type_;
}

}  // namespace pw::sync

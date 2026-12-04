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

// On uniprocessor builds without CONFIG_SPIN_VALIDATE, k_spin_lock() only
// masks interrupts and does not spin or assert on recursive lock.
#if !defined(CONFIG_SMP) && !defined(CONFIG_SPIN_VALIDATE)
#define PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION 1
#else
#define PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION 0
#endif

namespace pw::sync::backend {

struct ZephyrSpinLock {
  struct k_spinlock lock;
#if PW_SYNC_ZEPHYR_SPIN_LOCK_TRACKS_RECURSION
  bool locked;
#endif
  k_spinlock_key_t key;
};

using NativeInterruptSpinLock = struct ZephyrSpinLock;
using NativeInterruptSpinLockHandle = NativeInterruptSpinLock&;

}  // namespace pw::sync::backend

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

#include <stddef.h>

#include <mutex>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_async2/waker.h"
#include "pw_chrono/virtual_clock.h"
#include "pw_containers/intrusive_list.h"
#include "pw_memory/no_destructor.h"
#include "pw_numeric/saturating_arithmetic.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/lock_annotations.h"

namespace pw::async2 {

namespace internal {

// A lock which guards `TimeProvider`'s linked list. Wrapped in NoDestructor so
// an armed SystemTimer callback cannot race static destruction at process exit.
inline pw::sync::InterruptSpinLock& time_lock() {
  static NoDestructor<pw::sync::InterruptSpinLock> lock;
  return *lock;
}

// `TimeFuture` objects must not outlive their `TimeProvider`.
void AssertTimeFutureObjectsAllGone(bool empty);

// Stores a waker for `TimeFuture` outside the `Clock` class template so
// tokenized wait reasons emit a single entry and do not cause section type
// conflicts on GCC when `TimeFuture` is instantiated with both external- and
// internal-linkage clocks in the same translation unit.
void StoreTimeFutureWaker(Context& cx, Waker& waker);

}  // namespace internal

/// @submodule{pw_async2,time}

template <typename Clock>
class TimeFuture;

/// A factory for time and timers.
///
/// This extends the `VirtualClock` interface with the ability to create async
/// timers. A task waits for time to pass by pending the `TimeFuture` returned
/// from `WaitFor` or `WaitUntil`.
///
/// @code{.cpp}
///   if (!timer_.is_pendable()) {
///     timer_ = time_.WaitFor(
///         pw::chrono::SystemClock::for_at_least(std::chrono::seconds(1)));
///   }
///   PW_AWAIT(timer_, cx);
/// @endcode
///
/// `TimeProvider` is designed to be dependency-injection friendly so that
/// code that uses time and timers is not bound to real wall-clock time.
/// This is particularly helpful for testing timing-sensitive code without
/// adding manual delays to tests (which often results in flakiness and
/// long-running tests). Code that needs timers should accept a
/// `TimeProvider<Clock>&`. Pass it `GetSystemTimeProvider()` in production and
/// a `SimulatedTimeProvider` in tests.
///
/// A `TimeFuture` must not outlive the `TimeProvider` that created it.
/// Destroying a `TimeProvider` that still has unexpired futures crashes.
template <typename Clock>
class TimeProvider : public chrono::VirtualClock<Clock> {
  static_assert(std::is_integral_v<typename Clock::rep>,
                "TimeProvider requires a clock with an integral rep");

 public:
  ~TimeProvider() override {
    internal::AssertTimeFutureObjectsAllGone(futures_.empty());
  }

  typename Clock::time_point now() override = 0;

  /// Returns a `TimeFuture` that completes after at least `delay` has elapsed.
  /// The delay is measured from when `WaitFor` is called, not from when the
  /// future is first pended.
  ///
  /// A single clock tick is added to `now() + delay` to account for partial
  /// ticks, ensuring a duration of at least 1 tick waits `[1, 2]` ticks rather
  /// than `[0, 1]`. The deadline saturates to `Clock::time_point::max()` or
  /// `Clock::time_point::min()` rather than overflowing, and negative delays
  /// expire immediately.
  ///
  /// This method is thread-safe, but may not be interrupt-safe on all
  /// platforms.
  [[nodiscard]] TimeFuture<Clock> WaitFor(typename Clock::duration delay) {
    using TimePoint = typename Clock::time_point;
    using Duration = typename Clock::duration;
    using Rep = typename Clock::rep;

    // Add 1 tick before adding `delay` so that:
    // - Non-negative delays wait at least `delay` (handling partial ticks)
    //   and saturate to `time_point::max()` instead of overflowing.
    // - Negative delays always produce a deadline `<= now()`, even when
    //   `now()` is `time_point::min()` or `time_point::max()`.
    const Rep next_tick = add_sat(now().time_since_epoch().count(), Rep{1});
    const Rep deadline_ticks = add_sat(next_tick, delay.count());
    return WaitUntil(TimePoint(Duration(deadline_ticks)));
  }

  /// Returns a `TimeFuture` that completes at or after `timestamp`. If
  /// `timestamp` has already passed, the future completes the first time it is
  /// pended.
  ///
  /// This method is thread-safe, but may not be interrupt-safe on all
  /// platforms.
  [[nodiscard]] TimeFuture<Clock> WaitUntil(
      typename Clock::time_point timestamp) {
    return TimeFuture<Clock>(*this, timestamp);
  }

 protected:
  /// Wakes the tasks waiting on all futures that expire at or before the
  /// provided `time_point`, which should be the current time.
  ///
  /// This method should be invoked by subclasses when the timer scheduled by
  /// `DoInvokeAt` expires.
  void RunExpired(typename Clock::time_point now)
      PW_LOCKS_EXCLUDED(internal::time_lock());

 private:
  friend class TimeFuture<Clock>;

  /// Schedule `RunExpired` to be invoked at `time_point`.
  /// Newer calls to `DoInvokeAt` supersede previous calls.
  virtual void DoInvokeAt(typename Clock::time_point)
      PW_LOCKS_EXCLUDED(internal::time_lock()) = 0;

  /// Optimistically cancels all pending `DoInvokeAt` requests.
  virtual void DoCancel() PW_LOCKS_EXCLUDED(internal::time_lock()) = 0;

  // Head of the waiting timers list.
  IntrusiveList<TimeFuture<Clock>> futures_
      PW_GUARDED_BY(internal::time_lock());
};

/// A future that waits for a point in time. `TimeProvider::WaitFor` and
/// `TimeProvider::WaitUntil` return a `TimeFuture`.
///
/// @warning A `TimeFuture` starts its timer when it is created, not when it is
/// first pended. This does not follow the pw_async2 contract, and will change.
/// Do not rely on a timer that has not been pended.
/// See https://pwbug.dev/596046408 for details.
///
/// The deadline is set when the future is created. It does not change if the
/// future is moved, or if the future is not pended right away. When the future
/// completes, `Pend` returns the deadline, not the current time.
///
/// Destroying a `TimeFuture` cancels its timer. To give another future a
/// deadline, see `Timeout`.
template <typename Clock>
class [[nodiscard]] TimeFuture
    : public IntrusiveForwardList<TimeFuture<Clock>>::Item {
 public:
  using value_type = typename Clock::time_point;

  constexpr TimeFuture() : provider_(nullptr), state_(), expiration_() {}

  TimeFuture(const TimeFuture&) = delete;
  TimeFuture& operator=(const TimeFuture&) = delete;

  TimeFuture(TimeFuture&& other) : TimeFuture() { *this = std::move(other); }

  TimeFuture& operator=(TimeFuture&& other) {
    if (this == &other) {
      return *this;
    }
    Unlist();

    std::lock_guard lock(internal::time_lock());
    provider_ = std::exchange(other.provider_, nullptr);
    expiration_ = std::exchange(other.expiration_, value_type{});
    waker_ = std::move(other.waker_);
    state_ = std::move(other.state_);

    // Replace the entry of `other_` in the list.
    if (!other.unlisted()) {
      auto previous = provider_->futures_.before_begin();
      while (&*std::next(previous) != &other) {
        previous++;
      }
      other.unlist(&*previous);
      provider_->futures_.insert_after(previous, *this);
    }

    return *this;
  }

  /// Destroys the future, cancelling its timer if it has not completed.
  ///
  /// Destruction is thread-safe, but not necessarily interrupt-safe.
  ~TimeFuture() { Unlist(); }

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }

  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  Poll<typename Clock::time_point> Pend(Context& cx)
      PW_LOCKS_EXCLUDED(internal::time_lock()) {
    PW_ASSERT(is_pendable());

    std::lock_guard lock(internal::time_lock());
    if (this->unlisted()) {
      provider_ = nullptr;
      waker_.Clear();
      state_.MarkComplete();
      return Ready(expiration_);
    }
    // NOTE: this is done under the lock in order to ensure that `provider_` is
    // not set to unlisted between it being initially read and `waker_` being
    // set.
    internal::StoreTimeFutureWaker(cx, waker_);
    return Pending();
  }

  /// Returns the provider associated with this future.
  ///
  /// @pre The future must be pendable. An empty or complete future has no
  /// provider.
  TimeProvider<Clock>& provider() PW_NO_LOCK_SAFETY_ANALYSIS {
    // A lock is not required because this value is only mutated in constructors
    // and on the owning task thread.
    return *provider_;
  }

  /// Returns the deadline at which this future completes or completed, or the
  /// clock's epoch if the future is empty.
  typename Clock::time_point expiration() PW_NO_LOCK_SAFETY_ANALYSIS {
    // A lock is not required because this value is only mutated in constructors
    // and move assignment on the owning task thread.
    return expiration_;
  }

 private:
  friend class TimeProvider<Clock>;

  /// Constructs a `TimeFuture` from a `TimeProvider` and a `time_point`.
  TimeFuture(TimeProvider<Clock>& provider,
             typename Clock::time_point expiration)
      : waker_(),
        provider_(&provider),
        state_(FutureState::kPending),
        expiration_(expiration) {
    typename Clock::time_point invoke_at_expiration{};
    bool should_invoke = false;
    {
      std::lock_guard lock(internal::time_lock());
      // Skip enlisting if the expiration of the timer is in the past.
      // NOTE: this *does not* trigger a waker since `Poll` has not yet been
      // invoked, so none has been registered.
      if (provider_->now() < expiration_) {
        if (provider_->futures_.empty() ||
            provider_->futures_.front().expiration_ > expiration_) {
          provider_->futures_.push_front(*this);
          invoke_at_expiration = expiration_;
          should_invoke = true;
        } else {
          auto current = provider_->futures_.begin();
          while (std::next(current) != provider_->futures_.end() &&
                 std::next(current)->expiration_ < expiration_) {
            current++;
          }
          provider_->futures_.insert_after(current, *this);
        }
      }
    }

    if (should_invoke) {
      provider_->DoInvokeAt(invoke_at_expiration);
    }
  }

  // Removes this future from the `TimeProvider`'s list (if listed).
  //
  // If this future was previously the `head` element of the `TimeProvider`'s
  // list, the `TimeProvider` will be rescheduled to wake up based on the
  // new `head`'s expiration time.
  void Unlist() PW_LOCKS_EXCLUDED(internal::time_lock()) {
    typename Clock::time_point next_expiration{};
    bool should_invoke = false;
    bool should_cancel = false;
    TimeProvider<Clock>* provider = nullptr;
    {
      std::lock_guard lock(internal::time_lock());
      if (this->unlisted()) {
        return;
      }
      provider = provider_;
      if (&provider_->futures_.front() == this) {
        provider_->futures_.pop_front();
        if (provider_->futures_.empty()) {
          should_cancel = true;
        } else {
          next_expiration = provider_->futures_.front().expiration_;
          should_invoke = true;
        }
      } else {
        provider_->futures_.remove(*this);
      }
    }

    if (should_cancel) {
      provider->DoCancel();
    } else if (should_invoke) {
      provider->DoInvokeAt(next_expiration);
    }
  }

  Waker waker_;
  // Only the task that owns the future changes these fields, and it holds
  // `time_lock()` when it does. That task may read them without the lock, as
  // `provider`, `expiration`, `is_pendable`, and `is_complete` do. The
  // `TimeProvider` holds the lock when it reads them.
  TimeProvider<Clock>* provider_ PW_GUARDED_BY(internal::time_lock());
  FutureState state_;
  typename Clock::time_point expiration_ PW_GUARDED_BY(internal::time_lock());
};

/// @endsubmodule

template <typename Clock>
void TimeProvider<Clock>::RunExpired(typename Clock::time_point now) {
  while (true) {
    Waker waker_to_wake;
    typename Clock::time_point next_expiration{};
    bool should_invoke = false;
    {
      std::lock_guard lock(internal::time_lock());
      if (futures_.empty()) {
        return;
      }
      if (futures_.front().expiration_ > now) {
        next_expiration = futures_.front().expiration_;
        should_invoke = true;
      } else {
        waker_to_wake = std::move(futures_.front().waker_);
        futures_.pop_front();
      }
    }

    if (should_invoke) {
      DoInvokeAt(next_expiration);
      return;
    }
    waker_to_wake.Wake();
  }
}

}  // namespace pw::async2

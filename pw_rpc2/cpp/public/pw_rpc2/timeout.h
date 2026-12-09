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

#include <type_traits>
#include <utility>

#include "pw_async2/future_timeout.h"
#include "pw_async2/poll.h"
#include "pw_async2/system_time_provider.h"
#include "pw_async2/time_provider.h"
#include "pw_chrono/system_clock.h"
#include "pw_rpc2/status.h"

namespace pw::rpc2 {
namespace internal {

// Resolves a timed-out RPC future to `kDeadlineExceeded`. Works for any RPC
// future whose value type is constructible from an `RpcStatus`, such as
// `RpcResult<T>` or `RpcStatus`.
template <typename T>
struct DeadlineExceededResolution {
  using value_type = T;

  constexpr async2::Poll<T> operator()() const {
    return async2::Ready<T>(std::in_place, RpcStatus::DeadlineExceeded());
  }
};

// Schedules a timer for `timeout` without overflowing `now + timeout + 1` or
// passing `Clock::time_point{}` (the epoch sentinel asserted by `TimeFuture`).
template <typename Clock>
async2::TimeFuture<Clock> StartTimer(async2::TimeProvider<Clock>& time_provider,
                                     typename Clock::duration timeout) {
  using TimePoint = typename Clock::time_point;
  using Duration = typename Clock::duration;
  const TimePoint now = time_provider.now();

  if (timeout < Duration::zero()) {
    TimePoint expired =
        now > TimePoint::min() ? now - Duration(1) : TimePoint::min();
    if (expired == TimePoint{}) {
      expired = TimePoint::min() != TimePoint{} ? TimePoint::min()
                                                : TimePoint(Duration(1));
    }
    return time_provider.WaitUntil(expired);
  }

  const Duration remaining_to_max =
      now >= TimePoint{} ? TimePoint::max() - now : Duration::max();
  TimePoint expiration = timeout >= remaining_to_max
                             ? TimePoint::max()
                             : now + timeout + Duration(1);
  if (expiration == TimePoint{}) {
    expiration = TimePoint(Duration(1));
  }
  return time_provider.WaitUntil(expiration);
}

}  // namespace internal

/// @submodule{pw_rpc2,client}

/// Wraps an RPC future so that it resolves to `kDeadlineExceeded` if it has
/// not completed within `timeout`, as measured by `time_provider`.
///
/// The timeout countdown starts immediately when `WithTimeout()` is called
/// (via `time_provider.WaitFor(timeout)`), not on the first `Pend()`.
/// `time_provider` must outlive the returned future.
///
/// The returned future has the same `value_type` as `future`. On timeout, the
/// wrapped future is destroyed. What that does depends on the future:
///
/// * A `UnaryFuture` or `ResponseFuture`: the call is cancelled. If the request
///   was already sent, the server is notified.
/// * A stream's `ReadFuture` or `WriteFuture`: only that read or write is given
///   up. The call is not cancelled.
///
/// @param[in] future An rvalue RPC future whose `value_type` is constructible
///   from `RpcStatus`.
/// @param[in] time_provider Clock source used to measure `timeout`. Must
///   outlive the returned future.
/// @param[in] timeout Maximum duration to wait before resolving to
///   `kDeadlineExceeded`.
/// @returns A future with the same `value_type` as `future` that resolves to
///   `kDeadlineExceeded` if `timeout` expires first.
template <typename RpcFuture,
          typename Clock,
          typename = std::enable_if_t<!std::is_lvalue_reference_v<RpcFuture>>>
auto WithTimeout(RpcFuture&& future,
                 async2::TimeProvider<Clock>& time_provider,
                 typename Clock::duration timeout) {
  using T = typename std::decay_t<RpcFuture>::value_type;
  static_assert(
      std::is_constructible_v<T, RpcStatus>,
      "WithTimeout() can only be used on futures returned by RPC APIs.");
  return async2::CreateFutureWithTimeout<T>(
      std::forward<RpcFuture>(future),
      internal::StartTimer(time_provider, timeout),
      internal::DeadlineExceededResolution<T>());
}

/// Like `WithTimeout(future, time_provider, timeout)`, but measures `timeout`
/// with the system clock.
///
/// The timeout countdown starts immediately when `WithTimeout()` is called, not
/// on the first `Pend()`.
///
/// @param[in] future An rvalue RPC future whose `value_type` is constructible
///   from `RpcStatus`.
/// @param[in] timeout Maximum duration to wait before resolving to
///   `kDeadlineExceeded`.
/// @returns A future with the same `value_type` as `future` that resolves to
///   `kDeadlineExceeded` if `timeout` expires first.
template <typename RpcFuture,
          typename = std::enable_if_t<!std::is_lvalue_reference_v<RpcFuture>>>
auto WithTimeout(RpcFuture&& future, chrono::SystemClock::duration timeout) {
  return WithTimeout(std::forward<RpcFuture>(future),
                     async2::GetSystemTimeProvider(),
                     timeout);
}

/// @endsubmodule

}  // namespace pw::rpc2

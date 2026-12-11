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

#include <functional>
#include <optional>
#include <type_traits>
#include <utility>

#include "lib/stdcompat/type_traits.h"
#include "pw_assert/assert.h"
#include "pw_async2/channel.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/system_time_provider.h"
#include "pw_async2/task.h"
#include "pw_async2/time_provider.h"
#include "pw_async2/value_future.h"
#include "pw_chrono/system_clock.h"
#include "pw_function/function.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_status/status.h"

namespace pw::async2 {

/// @submodule{pw_async2,time}

/// When used as the `TimeoutResolution` type parameter, causes the
/// `FutureWithTimeout` wrapper to return `Ready()` when there is a timeout.
struct EmptyReadyResolution {
  using value_type = void;
  constexpr Poll<> operator()() const { return Ready(); }
};

/// When used as the `TimeoutResolution` type parameter, causes the
/// `FutureWithTimeout` wrapper to return `Ready(ready_value_fn())` when there
/// is a timeout.
///
/// This is useful when the type is large and shouldn't be stored, or if it
/// should be constructed on demand.
template <typename T>
struct ReadyFunctionResultResolution {
  using value_type = T;

  /// Cannot be invoked when default constructed; will crash.
  constexpr ReadyFunctionResultResolution() = default;

  constexpr explicit ReadyFunctionResultResolution(
      pw::Function<T()> ready_value_fn)
      : ready_(std::move(ready_value_fn)) {}

  constexpr Poll<T> operator()() const {
    return Ready<T>(std::in_place_t{}, ready_());
  }

 private:
  pw::Function<T()> ready_;
};

/// When used as the `TimeoutResolution` type parameter, causes the
/// `FutureWithTimeout` wrapper to return `Ready(constant)` when there is a
/// timeout.
///
/// The constant value is stored in this type when constructed, and
/// adds to the total size of the `FutureWithTimeout`, so prefer to use
/// this when the type is reasonably small. If it is larger, or you want
/// on-demand construction, consider using `ReadyFunctionResultResolution`
/// instead.
template <typename T, typename ConstantType, typename CastType = T>
struct ReadyConstantValueResolution {
  using value_type = T;
  constexpr ReadyConstantValueResolution() = default;
  constexpr explicit ReadyConstantValueResolution(
      const cpp20::remove_cvref_t<ConstantType>& value)
      : constant_(value) {}
  constexpr explicit ReadyConstantValueResolution(
      cpp20::remove_cvref_t<ConstantType>&& value)
      : constant_(std::move(value)) {}

  constexpr Poll<T> operator()() const {
    return Ready<T>(std::in_place_t{}, CastType(constant_));
  }

 private:
  static_assert(
      std::is_default_constructible_v<cpp20::remove_cvref_t<ConstantType>>,
      "ConstantType must be default constructible");
  cpp20::remove_cvref_t<ConstantType> constant_;
};

template <typename T, typename CastType>
struct ReadyConstantValueResolution<T, std::nullopt_t, CastType> {
  using value_type = T;
  constexpr ReadyConstantValueResolution() = default;
  constexpr explicit ReadyConstantValueResolution(std::nullopt_t) {}

  constexpr Poll<T> operator()() const {
    return Ready<T>(std::in_place_t{}, CastType(std::nullopt));
  }
};

/// When used as the `TimeoutResolution` type parameter, causes the
/// `FutureWithTimeout` wrapper to return a `Status.DeadlineExceeded()` value
/// when there is a timeout. Usually this is used in a way that modifies
/// the `Poll<U>` type to instead use `Poll<Result<T>>`, so that the error state
/// is distinct from a non-timeout value.
template <typename T>
using DeadlineExceededResolution = ReadyConstantValueResolution<
    T,
    std::integral_constant<pw::Status::Code, PW_STATUS_DEADLINE_EXCEEDED>,
    pw::Status>;

namespace internal {

template <typename Resolution>
struct IsStatelessTimeoutResolution : std::false_type {};

template <>
struct IsStatelessTimeoutResolution<EmptyReadyResolution> : std::true_type {};

template <typename T, typename CastType>
struct IsStatelessTimeoutResolution<
    ReadyConstantValueResolution<T, std::nullopt_t, CastType>>
    : std::true_type {};

template <typename T, typename ValueType, ValueType kValue, typename CastType>
struct IsStatelessTimeoutResolution<
    ReadyConstantValueResolution<T,
                                 std::integral_constant<ValueType, kValue>,
                                 CastType>> : std::true_type {};

template <typename Resolution>
inline constexpr bool kIsStatelessTimeoutResolution =
    IsStatelessTimeoutResolution<Resolution>::value;

template <typename PrimaryFuture>
struct TimeoutOrClosedTraits {
  static constexpr bool kSupported = false;
};

template <typename T>
struct TimeoutOrClosedTraits<ReceiveFuture<T>> {
  static constexpr bool kSupported = true;
  using value_type = std::optional<T>;
  using resolution_type =
      ReadyConstantValueResolution<std::optional<T>, std::nullopt_t>;
};

template <typename T>
struct TimeoutOrClosedTraits<SendFuture<T>> {
  static constexpr bool kSupported = true;
  using value_type = bool;
  using resolution_type = ReadyConstantValueResolution<bool, std::false_type>;
};

template <typename T>
struct TimeoutOrClosedTraits<ReserveSendFuture<T>> {
  static constexpr bool kSupported = true;
  using value_type = typename ReserveSendFuture<T>::value_type;
  using resolution_type =
      ReadyConstantValueResolution<value_type, std::nullopt_t>;
};

}  // namespace internal

/// While this class is public, it should typically be constructed using the
/// factory functions defined later, as those handle appropriate selection of
/// the `TimeoutFuture` and `TimeoutResolution` type parameters based on the
/// `PrimaryFuture` type and timeout value you use in constructing a
/// `FutureWithTimeout`.
///
/// Combines a primary (value) future with a secondary (timeout) future. This
/// type is itself a future.
///
/// Invoking the `Pend()` member function invokes `Pend()` on both the primary
/// and secondary futures.
///
/// When pended, the primary future is checked first. If that result is
/// `Ready(T)`, then that `Ready` value is returned from the
/// `FutureWithTimeout` wrapper's `Pend()`.
///
/// If the primary future is `Pending`, then the secondary timeout future is
/// checked. If that is `Ready`, then the `TimeoutResolution` policy class type
/// argument is used to decide what value should be returned.
///
/// When either future completes, `FutureWithTimeout` resets the other one,
/// which cancels it.
template <
    typename T,
    typename PrimaryFuture,
    typename TimeoutFuture,
    typename TimeoutResolution,
    typename = std::enable_if_t<!std::is_lvalue_reference_v<PrimaryFuture>>,
    typename = std::enable_if_t<!std::is_lvalue_reference_v<TimeoutFuture>>,
    typename = std::enable_if_t<!std::is_lvalue_reference_v<TimeoutResolution>>>
class [[nodiscard]] FutureWithTimeout {
  static_assert(
      Future<PrimaryFuture>,
      "FutureWithTimeout can only be used when PrimaryFuture is a Future type");
  static_assert(
      Future<TimeoutFuture>,
      "FutureWithTimeout can only be used when TimeoutFuture is a Future type");

 public:
  using value_type = T;

  constexpr FutureWithTimeout() = default;

  FutureWithTimeout(PrimaryFuture&& primary_future,
                    TimeoutFuture&& timeout_future,
                    TimeoutResolution&& timeout_resolution)
      : primary_future_(std::move(primary_future)),
        timeout_future_(std::move(timeout_future)),
        timeout_resolution_(std::move(timeout_resolution)),
        state_(FutureState::kPending) {}

  /// Constructs a `FutureWithTimeout` in place from factory callables.
  ///
  /// Factories are invoked in member declaration order: `make_primary`, then
  /// `make_timeout`, then `make_resolution`.
  template <
      typename PrimaryFn,
      typename TimeoutFn,
      typename ResolutionFn,
      typename = std::enable_if_t<
          std::is_same_v<std::invoke_result_t<PrimaryFn&&>, PrimaryFuture> &&
          std::is_same_v<std::invoke_result_t<TimeoutFn&&>, TimeoutFuture> &&
          std::is_same_v<std::invoke_result_t<ResolutionFn&&>,
                         TimeoutResolution>>>
  explicit constexpr FutureWithTimeout(std::in_place_t,
                                       PrimaryFn&& make_primary,
                                       TimeoutFn&& make_timeout,
                                       ResolutionFn&& make_resolution)
      : primary_future_(std::forward<PrimaryFn>(make_primary)()),
        timeout_future_(std::forward<TimeoutFn>(make_timeout)()),
        timeout_resolution_(std::forward<ResolutionFn>(make_resolution)()),
        state_(FutureState::kPending) {}

  /// Constructs a `FutureWithTimeout` in place from a primary future factory,
  /// time provider, and timeout delay (for stateless timeout resolutions such
  /// as `Timeout` and `TimeoutOrClosed`).
  ///
  /// `make_primary` is invoked before constructing the timeout future via
  /// `time_provider.WaitFor(delay)` (member declaration order).
  template <
      typename PrimaryFn,
      typename TimeProviderT,
      typename Duration,
      typename = std::enable_if_t<
          internal::kIsStatelessTimeoutResolution<TimeoutResolution> &&
          std::is_same_v<std::invoke_result_t<PrimaryFn&&>, PrimaryFuture> &&
          std::is_same_v<decltype(std::declval<TimeProviderT&>().WaitFor(
                             std::declval<Duration>())),
                         TimeoutFuture>>>
  explicit constexpr FutureWithTimeout(std::in_place_t,
                                       PrimaryFn&& make_primary,
                                       TimeProviderT& time_provider,
                                       Duration delay)
      : primary_future_(std::forward<PrimaryFn>(make_primary)()),
        timeout_future_(time_provider.WaitFor(delay)),
        timeout_resolution_(),
        state_(FutureState::kPending) {}

  /// Constructs a `FutureWithTimeout` in place using `GetSystemTimeProvider()`.
  ///
  /// `make_primary` is invoked before constructing the timeout future (member
  /// declaration order).
  template <
      typename PrimaryFn,
      int&... kExplicitGuard,
      typename = std::enable_if_t<
          internal::kIsStatelessTimeoutResolution<TimeoutResolution> &&
          std::is_same_v<std::invoke_result_t<PrimaryFn&&>, PrimaryFuture> &&
          std::is_same_v<
              decltype(GetSystemTimeProvider().WaitFor(
                  std::declval<typename chrono::SystemClock::duration>())),
              TimeoutFuture>>>
  explicit constexpr FutureWithTimeout(
      std::in_place_t,
      PrimaryFn&& make_primary,
      typename chrono::SystemClock::duration delay)
      : FutureWithTimeout(std::in_place,
                          std::forward<PrimaryFn>(make_primary),
                          GetSystemTimeProvider(),
                          delay) {}

  /// Constructs a `FutureWithTimeout` in place from a primary future factory,
  /// time provider, timeout delay, and sentinel value or callback (for
  /// `TimeoutOr`).
  ///
  /// `make_primary` is invoked before constructing the timeout future via
  /// `time_provider.WaitFor(delay)` (member declaration order).
  template <
      typename PrimaryFn,
      typename TimeProviderT,
      typename Duration,
      typename U,
      typename = std::enable_if_t<
          std::is_same_v<std::invoke_result_t<PrimaryFn&&>, PrimaryFuture> &&
          std::is_same_v<decltype(std::declval<TimeProviderT&>().WaitFor(
                             std::declval<Duration>())),
                         TimeoutFuture> &&
          std::is_constructible_v<TimeoutResolution, U&&>>>
  explicit constexpr FutureWithTimeout(std::in_place_t,
                                       PrimaryFn&& make_primary,
                                       TimeProviderT& time_provider,
                                       Duration delay,
                                       U&& value_or_fn_on_timeout)
      : primary_future_(std::forward<PrimaryFn>(make_primary)()),
        timeout_future_(time_provider.WaitFor(delay)),
        timeout_resolution_(std::forward<U>(value_or_fn_on_timeout)),
        state_(FutureState::kPending) {}

  /// Constructs a `FutureWithTimeout` in place using `GetSystemTimeProvider()`
  /// and a sentinel value or callback (for `TimeoutOr`).
  ///
  /// `make_primary` is invoked before constructing the timeout future (member
  /// declaration order).
  template <
      typename PrimaryFn,
      typename U,
      int&... kExplicitGuard,
      typename = std::enable_if_t<
          std::is_same_v<std::invoke_result_t<PrimaryFn&&>, PrimaryFuture> &&
          std::is_same_v<
              decltype(GetSystemTimeProvider().WaitFor(
                  std::declval<typename chrono::SystemClock::duration>())),
              TimeoutFuture> &&
          std::is_constructible_v<TimeoutResolution, U&&>>>
  explicit constexpr FutureWithTimeout(
      std::in_place_t,
      PrimaryFn&& make_primary,
      typename chrono::SystemClock::duration delay,
      U&& value_or_fn_on_timeout)
      : FutureWithTimeout(std::in_place,
                          std::forward<PrimaryFn>(make_primary),
                          GetSystemTimeProvider(),
                          delay,
                          std::forward<U>(value_or_fn_on_timeout)) {}

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }

  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  Poll<value_type> Pend(Context& cx) {
    PW_ASSERT(is_pendable());
    auto result = primary_future_.Pend(cx);
    if (result.IsReady()) {
      // Reset the unused timeout_future_ to unregister any stored waker
      // (e.g. from a timer provider) and prevent wake leaks after completion.
      timeout_future_ = TimeoutFuture();
      state_.MarkComplete();
      return Ready<value_type>(std::in_place, std::move(result).value());
    }

    if (timeout_future_.Pend(cx).IsReady()) {
      // Reset the unused primary_future_ to unregister any stored waker
      // and prevent wake leaks after completion.
      primary_future_ = PrimaryFuture();
      state_.MarkComplete();
      return timeout_resolution_();
    }

    return Pending();
  }

 private:
  PrimaryFuture primary_future_;
  TimeoutFuture timeout_future_;
  PW_NO_UNIQUE_ADDRESS TimeoutResolution timeout_resolution_;
  FutureState state_;
};

/// Helper function to construct a `FutureWithTimeout` instance given the value
/// type `T` along with the types and values which are the components for that
/// future.
///
/// It effectively acts as a class template deduction guide, where all the type
/// parameters are deduced except for the first `T` type parameter. This sort
/// of partial deduction is not possible with CTAD.
template <typename T,
          typename PrimaryFuture,
          typename TimeoutFuture,
          typename TimeoutResolution>
constexpr auto CreateFutureWithTimeout(PrimaryFuture&& primary_future,
                                       TimeoutFuture&& timeout_future,
                                       TimeoutResolution&& timeout_resolution)
    -> FutureWithTimeout<T,
                         std::decay_t<PrimaryFuture>,
                         std::decay_t<TimeoutFuture>,
                         std::decay_t<TimeoutResolution>> {
  return FutureWithTimeout<T,
                           std::decay_t<PrimaryFuture>,
                           std::decay_t<TimeoutFuture>,
                           std::decay_t<TimeoutResolution>>(
      std::forward<PrimaryFuture>(primary_future),
      std::forward<TimeoutFuture>(timeout_future),
      std::forward<TimeoutResolution>(timeout_resolution));
}

/// Overload of `CreateFutureWithTimeout` that constructs each component in
/// place from factory callables.
///
/// Factories are invoked in member declaration order: `make_primary`, then
/// `make_timeout`, then `make_resolution`.
template <typename T,
          typename PrimaryFn,
          typename TimeoutFn,
          typename ResolutionFn,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&> &&
                                      std::is_invocable_v<TimeoutFn&&> &&
                                      std::is_invocable_v<ResolutionFn&&>>>
constexpr auto CreateFutureWithTimeout(std::in_place_t,
                                       PrimaryFn&& make_primary,
                                       TimeoutFn&& make_timeout,
                                       ResolutionFn&& make_resolution)
    -> FutureWithTimeout<T,
                         std::invoke_result_t<PrimaryFn&&>,
                         std::invoke_result_t<TimeoutFn&&>,
                         std::invoke_result_t<ResolutionFn&&>> {
  return FutureWithTimeout<T,
                           std::invoke_result_t<PrimaryFn&&>,
                           std::invoke_result_t<TimeoutFn&&>,
                           std::invoke_result_t<ResolutionFn&&>>(
      std::in_place,
      std::forward<PrimaryFn>(make_primary),
      std::forward<TimeoutFn>(make_timeout),
      std::forward<ResolutionFn>(make_resolution));
}

/// Creates a future, resolving to a `pw::Result<T>` wrapping an existing
/// future that resolves to a `T`.
///
/// If the given future completes before the timeout, the Result-wrapped value
/// is returned. If however the timeout occurs, the returned status matches
/// `status.IsDeadlineExceeded()`.
///
/// The timeout is based on the given time provider, using whatever clock
/// source backs it. The timeout period begins when this call is made, and ends
/// when the time provider decides that the given delay has passed.
///
/// `Timeout` takes ownership of the future, so pass it as an rvalue. A future
/// that produces `void` resolves to a `Result<ReadyType>`.
///
/// If the future already produces a `Status` or a `Result`, use `TimeoutOr`
/// with `Status::DeadlineExceeded()` as the timeout value instead. That
/// avoids a `Result` inside a `Result`.
///
/// To store the returned future in a member, use an alias such as
/// `ValueFutureWithTimeout<T>`, `ReceiveFutureWithTimeout<T>`, or
/// `CustomFutureWithTimeout<MyFuture>`.
///
/// @code{.cpp}
///   // `future_` is declared as pw::async2::ReceiveFutureWithTimeout<int>.
///   future_ = pw::async2::Timeout(receiver_.Receive(), time_, 1s);
///   // ...
///   PW_AWAIT(pw::Result<std::optional<int>> result, future_, cx);
///   if (result.status().IsDeadlineExceeded()) {
///     // Timed out.
///   }
/// @endcode
template <
    typename PrimaryFuture,
    typename TimeProvider,
    typename Duration,
    int&... kExplicitGuard,
    typename = std::enable_if_t<
        !std::is_lvalue_reference_v<PrimaryFuture> &&
        !std::is_same_v<cpp20::remove_cvref_t<PrimaryFuture>, std::in_place_t>>>
auto Timeout(PrimaryFuture&& primary_future,
             TimeProvider& time_provider,
             Duration delay) {
  using ResultType = Result<FutureValue<std::decay_t<PrimaryFuture>>>;
  return CreateFutureWithTimeout<ResultType>(
      std::forward<PrimaryFuture>(primary_future),
      time_provider.WaitFor(delay),
      DeadlineExceededResolution<ResultType>());
}

/// Overload of `Timeout` that constructs the primary and timeout futures in
/// place from a factory callable.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          typename TimeProviderT,
          typename Duration,
          int&... kExplicitGuard,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto Timeout(std::in_place_t,
             PrimaryFn&& make_primary,
             TimeProviderT& time_provider,
             Duration delay) {
  using PrimaryFuture = std::invoke_result_t<PrimaryFn&&>;
  static_assert(Future<PrimaryFuture>,
                "make_primary must return a Future type");
  if constexpr (Future<PrimaryFuture>) {
    using ResultType = Result<FutureValue<PrimaryFuture>>;
    using TimeoutFuture = std::decay_t<decltype(time_provider.WaitFor(delay))>;
    return FutureWithTimeout<ResultType,
                             PrimaryFuture,
                             TimeoutFuture,
                             DeadlineExceededResolution<ResultType>>(
        std::in_place,
        std::forward<PrimaryFn>(make_primary),
        time_provider,
        delay);
  } else {
    return 0;
  }
}

/// Creates a future, resolving to a `pw::Result<T>` wrapping an existing
/// future that resolves to a `T`.
///
/// If the given future completes before the timeout, the Result-wrapped value
/// is returned. If however the timeout occurs, the returned status matches
/// `status.IsDeadlineExceeded()`.
///
/// This overload uses `GetSystemTimeProvider()` to get the system clock time
/// provider for the timeouts. The timeout period begins when this call is
/// made, and ends when the given amount of time has passed according to the
/// system clock.
///
/// To test code that uses timeouts with a `SimulatedTimeProvider`, pass a
/// `TimeProvider&` instead.
template <
    typename PrimaryFuture,
    int&... kExplicitGuard,
    typename = std::enable_if_t<
        !std::is_lvalue_reference_v<PrimaryFuture> &&
        !std::is_same_v<cpp20::remove_cvref_t<PrimaryFuture>, std::in_place_t>>>
auto Timeout(PrimaryFuture&& primary_future,
             typename chrono::SystemClock::duration delay) {
  using ResultType = Result<FutureValue<std::decay_t<PrimaryFuture>>>;
  return CreateFutureWithTimeout<ResultType>(
      std::forward<PrimaryFuture>(primary_future),
      GetSystemTimeProvider().WaitFor(delay),
      DeadlineExceededResolution<ResultType>());
}

/// Overload of `Timeout` that constructs the primary and timeout futures in
/// place using `GetSystemTimeProvider()`.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          int&... kExplicitGuard,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto Timeout(std::in_place_t,
             PrimaryFn&& make_primary,
             typename chrono::SystemClock::duration delay) {
  return Timeout(std::in_place,
                 std::forward<PrimaryFn>(make_primary),
                 GetSystemTimeProvider(),
                 delay);
}

template <typename Clock>
void TimeoutOr([[maybe_unused]] ValueFuture<void>&& future,
               [[maybe_unused]] TimeProvider<Clock>& time_provider,
               [[maybe_unused]] typename Clock::duration delay) {
  static_assert(!std::is_same_v<decltype(future), ValueFuture<void>&&>,
                "ValueFuture<void> cannot be used with TimeoutOr, because a "
                "timeout would be indistinguishable from completion. Use "
                "Timeout instead.");
}

template <
    typename PrimaryFn,
    typename Clock,
    typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>,
    typename = std::enable_if_t<
        std::is_same_v<std::invoke_result_t<PrimaryFn&&>, ValueFuture<void>>>>
void TimeoutOr(std::in_place_t,
               [[maybe_unused]] PrimaryFn&& make_primary,
               [[maybe_unused]] TimeProvider<Clock>& time_provider,
               [[maybe_unused]] typename Clock::duration delay) {
  static_assert(
      !std::is_same_v<std::invoke_result_t<PrimaryFn&&>, ValueFuture<void>>,
      "ValueFuture<void> cannot be used with TimeoutOr, because a timeout "
      "would be indistinguishable from completion. Use Timeout instead.");
}

/// Constructs a `FutureWithTimeout` from a primary future that produces a
/// value of type `T`, a timeout future obtained from a `TimeProvider<Clock>`
/// instance, and the timeout delay. The primary future must not produce
/// `void`.
///
/// On timeout, the `value_or_fn_on_timeout` function is used to obtain a
/// sentinel value to return as the `Ready(T)` from the composed future's
/// `Pend()`, either by invoking it with no arguments if it is a function,
/// or by converting it to the `T` type.
///
/// Note that sentinel values can be problematic. You should generally prefer
/// to use the non-sentinel call `Timeout(...)` which results in a value
/// with a status code you can check.
template <
    typename PrimaryFuture,
    typename Clock,
    typename U,
    typename = std::enable_if_t<
        !std::is_same_v<cpp20::remove_cvref_t<PrimaryFuture>, std::in_place_t>>>
auto TimeoutOr(PrimaryFuture&& primary_future,
               TimeProvider<Clock>& time_provider,
               typename Clock::duration delay,
               U&& value_or_fn_on_timeout) {
  using value_type = typename PrimaryFuture::value_type;

  static_assert(
      std::is_invocable_v<U> || std::is_convertible_v<U, value_type>,
      "value_or_fn_on_timeout (U) must be callable, or convert to the "
      "value_type of the primary_future");

  if constexpr (std::is_invocable_v<U>) {
    return CreateFutureWithTimeout<value_type>(
        std::forward<PrimaryFuture>(primary_future),
        time_provider.WaitFor(delay),
        ReadyFunctionResultResolution<value_type>(
            std::forward<U>(value_or_fn_on_timeout)));
  } else if constexpr (std::is_convertible_v<U, value_type>) {
    return CreateFutureWithTimeout<value_type>(
        std::forward<PrimaryFuture>(primary_future),
        time_provider.WaitFor(delay),
        ReadyConstantValueResolution<value_type, U>(
            std::forward<U>(value_or_fn_on_timeout)));
  }
}

/// Overload of `TimeoutOr` that constructs the primary and timeout futures in
/// place from a factory callable.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          typename Clock,
          typename U,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto TimeoutOr(std::in_place_t,
               PrimaryFn&& make_primary,
               TimeProvider<Clock>& time_provider,
               typename Clock::duration delay,
               U&& value_or_fn_on_timeout) {
  using PrimaryFuture = std::invoke_result_t<PrimaryFn&&>;
  static_assert(Future<PrimaryFuture>,
                "make_primary must return a Future type");
  if constexpr (Future<PrimaryFuture>) {
    using value_type = typename PrimaryFuture::value_type;

    static_assert(!std::is_void_v<value_type>,
                  "Void futures cannot be used with TimeoutOr, because a "
                  "timeout would be indistinguishable from completion. Use "
                  "Timeout instead.");
    static_assert(
        std::is_invocable_v<U> || std::is_convertible_v<U, value_type>,
        "value_or_fn_on_timeout (U) must be callable, or convert to the "
        "value_type of the primary_future");

    if constexpr (!std::is_void_v<value_type>) {
      using TimeoutFuture =
          std::decay_t<decltype(time_provider.WaitFor(delay))>;
      if constexpr (std::is_invocable_v<U>) {
        return FutureWithTimeout<value_type,
                                 PrimaryFuture,
                                 TimeoutFuture,
                                 ReadyFunctionResultResolution<value_type>>(
            std::in_place,
            std::forward<PrimaryFn>(make_primary),
            time_provider,
            delay,
            std::forward<U>(value_or_fn_on_timeout));
      } else if constexpr (std::is_convertible_v<U, value_type>) {
        return FutureWithTimeout<value_type,
                                 PrimaryFuture,
                                 TimeoutFuture,
                                 ReadyConstantValueResolution<value_type, U>>(
            std::in_place,
            std::forward<PrimaryFn>(make_primary),
            time_provider,
            delay,
            std::forward<U>(value_or_fn_on_timeout));
      } else {
        return 0;
      }
    } else {
      return 0;
    }
  } else {
    return 0;
  }
}

/// Helper function for using one of the other `TimeoutOr` overloads which take
/// a TimeProvider.
///
/// This overload uses the system time provider returned by the call to
/// `GetSystemTimeProvider()`, and forwards it as the time provider along with
/// the other arguments to the other overloads. See those other overloads to
/// understand what type of future you will construct.
///
/// To test code that uses timeouts with a `SimulatedTimeProvider`, pass a
/// `TimeProvider&` instead.
template <
    typename PrimaryFuture,
    typename... Args,
    int&... kExplicitGuard,
    typename = std::enable_if_t<
        !std::is_lvalue_reference_v<PrimaryFuture> &&
        !std::is_same_v<cpp20::remove_cvref_t<PrimaryFuture>, std::in_place_t>>>
auto TimeoutOr(PrimaryFuture&& primary_future,
               typename chrono::SystemClock::duration delay,
               Args&&... args) {
  return TimeoutOr<typename std::decay_t<PrimaryFuture>>(
      std::forward<PrimaryFuture>(primary_future),
      GetSystemTimeProvider(),
      delay,
      std::forward<Args>(args)...);
}

/// Overload of `TimeoutOr` that constructs the primary and timeout futures in
/// place using `GetSystemTimeProvider()`.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          typename... Args,
          int&... kExplicitGuard,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto TimeoutOr(std::in_place_t,
               PrimaryFn&& make_primary,
               typename chrono::SystemClock::duration delay,
               Args&&... args) {
  return TimeoutOr(std::in_place,
                   std::forward<PrimaryFn>(make_primary),
                   GetSystemTimeProvider(),
                   delay,
                   std::forward<Args>(args)...);
}

/// Constructs a `FutureWithTimeout` for a `ReceiveFuture<T>` as the primary
/// future, a timeout future obtained from a `TimeProvider<Clock>` instance,
/// and the timeout delay.
///
/// On timeout, an empty `std::optional<T>` value is returned as the
/// `Ready(T)` from the composed future's `Pend()`.
///
/// Note that this return value means that the timeout return value is not
/// distinguishable from the result when the channel is closed. If you prefer
/// a distinct status value, use `Timeout()`.
template <typename T, typename Clock>
auto TimeoutOrClosed(ReceiveFuture<T>&& future,
                     TimeProvider<Clock>& time_provider,
                     typename Clock::duration delay) {
  return CreateFutureWithTimeout<std::optional<T>>(
      std::move(future),
      time_provider.WaitFor(delay),
      ReadyConstantValueResolution<std::optional<T>, std::nullopt_t>(
          std::nullopt));
}

/// Constructs a `FutureWithTimeout` for a `SendFuture<T>` as the primary
/// future, a timeout future obtained from a `TimeProvider<Clock>` instance,
/// and the timeout delay.
///
/// On timeout, a boolean `false` value is returned as the `Ready(T)` from the
/// composed future's `Pend()`.
///
/// Note that this return value means that the timeout return value is not
/// distinguishable from the result when the channel is closed. If you prefer
/// a distinct status value, use `Timeout()`.
template <typename T, typename Clock>
auto TimeoutOrClosed(SendFuture<T>&& future,
                     TimeProvider<Clock>& time_provider,
                     typename Clock::duration delay) {
  return CreateFutureWithTimeout<bool>(
      std::move(future),
      time_provider.WaitFor(delay),
      ReadyConstantValueResolution<bool, std::false_type>());
}

/// Constructs a `FutureWithTimeout` for a `SendFuture<T>` as the primary
/// future, a timeout future obtained from a `TimeProvider<Clock>` instance,
/// and the timeout delay.
///
/// On timeout, an empty `optional<SendReservation<T>>` value is returned
/// as the `Ready(T)` from the composed future's `Pend()`.
///
/// Note that this return value means that the timeout return value is not
/// distinguishable from the result when the channel is closed. If you prefer
/// a distinct status value, use `Timeout()`.
template <typename T, typename Clock>
auto TimeoutOrClosed(ReserveSendFuture<T>&& future,
                     TimeProvider<Clock>& time_provider,
                     typename Clock::duration delay) {
  using ResultType = typename ReserveSendFuture<T>::value_type;
  return CreateFutureWithTimeout<ResultType>(
      std::move(future),
      time_provider.WaitFor(delay),
      ReadyConstantValueResolution<std::optional<SendReservation<T>>,
                                   std::nullopt_t>(std::nullopt));
}

/// Overload of `TimeoutOrClosed` that constructs a channel future (`Receive`,
/// `Send`, or `ReserveSend`) and timeout future in place from a factory
/// callable.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          typename Clock,
          int&... kExplicitGuard,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto TimeoutOrClosed(std::in_place_t,
                     PrimaryFn&& make_primary,
                     TimeProvider<Clock>& time_provider,
                     typename Clock::duration delay) {
  using PrimaryFuture = std::invoke_result_t<PrimaryFn&&>;
  using Traits = internal::TimeoutOrClosedTraits<PrimaryFuture>;
  static_assert(Traits::kSupported,
                "TimeoutOrClosed only supports ReceiveFuture, SendFuture, or "
                "ReserveSendFuture");
  if constexpr (Traits::kSupported) {
    using TimeoutFuture = std::decay_t<decltype(time_provider.WaitFor(delay))>;
    return FutureWithTimeout<typename Traits::value_type,
                             PrimaryFuture,
                             TimeoutFuture,
                             typename Traits::resolution_type>(
        std::in_place,
        std::forward<PrimaryFn>(make_primary),
        time_provider,
        delay);
  } else {
    return 0;
  }
}

/// Helper function for using one of the other `TimeoutOrClosed` overloads which
/// take a TimeProvider.
///
/// This overload uses the system time provider returned by the call to
/// `GetSystemTimeProvider()`, and forwards it as the time provider along with
/// the other arguments to the other overloads. See those other overloads to
/// understand what type of future you will construct.
///
/// To test code that uses timeouts with a `SimulatedTimeProvider`, pass a
/// `TimeProvider&` instead.
template <
    typename PrimaryFuture,
    int&... kExplicitGuard,
    typename = std::enable_if_t<
        !std::is_lvalue_reference_v<PrimaryFuture> &&
        !std::is_same_v<cpp20::remove_cvref_t<PrimaryFuture>, std::in_place_t>>>
auto TimeoutOrClosed(PrimaryFuture&& primary_future,
                     typename chrono::SystemClock::duration delay) {
  return TimeoutOrClosed(std::forward<PrimaryFuture>(primary_future),
                         GetSystemTimeProvider(),
                         delay);
}

/// Overload of `TimeoutOrClosed` that constructs a channel future and timeout
/// future in place using `GetSystemTimeProvider()`.
///
/// `make_primary` is invoked before constructing the timeout future.
template <typename PrimaryFn,
          int&... kExplicitGuard,
          typename = std::enable_if_t<std::is_invocable_v<PrimaryFn&&>>>
auto TimeoutOrClosed(std::in_place_t,
                     PrimaryFn&& make_primary,
                     typename chrono::SystemClock::duration delay) {
  return TimeoutOrClosed(std::in_place,
                         std::forward<PrimaryFn>(make_primary),
                         GetSystemTimeProvider(),
                         delay);
}

/// `ValueFutureWithTimeout<T>` is an alias for the type you get if you invoke
/// `Timeout()` with `ValueFuture<T>` as the future to add a timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using ValueFutureWithTimeout =
    decltype(Timeout(std::declval<ValueFuture<T>&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `ValueFutureWithTimeoutOr<T, U>` is an alias for the type you get if you
/// invoke `TimeoutOr(..., U&&)` with `ValueFuture<T>` as the future to add a
/// timeout to.
///
/// `U` is either the sentinel value type if you specify a constant value, or
/// `Function<T()>` if you use a function to generate the sentinel value.
template <typename T, typename U, typename Clock = chrono::SystemClock>
using ValueFutureWithTimeoutOr =
    decltype(TimeoutOr(std::declval<ValueFuture<T>&&>(),
                       std::declval<TimeProvider<Clock>&>(),
                       std::declval<typename Clock::duration>(),
                       std::declval<U&&>()));

/// `OptionalValueFutureWithTimeout<T>` is an alias for the type you get if you
/// invoke `Timeout()` with `OptionalValueFuture<T>` as the future to add a
/// timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using OptionalValueFutureWithTimeout =
    decltype(Timeout(std::declval<OptionalValueFuture<T>&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `OptionalValueFutureWithTimeoutOr<T, U>` is an alias for the type you get if
/// you invoke `TimeoutOr(..., U&&)` with `OptionalValueFuture<T>` as the future
/// to add a timeout to.
///
/// `U` is either the sentinel value type if you specify a constant value, or
/// `Function<std::optional<T>()>` if you use a function to generate the
/// sentinel value.
template <typename T, typename U, typename Clock = chrono::SystemClock>
using OptionalValueFutureWithTimeoutOr =
    decltype(TimeoutOr(std::declval<OptionalValueFuture<T>&&>(),
                       std::declval<TimeProvider<Clock>&>(),
                       std::declval<typename Clock::duration>(),
                       std::declval<U&&>()));

/// `SendFutureWithTimeout<T>` is an alias for the type you get if you invoke
/// `Timeout()` with `SendFuture<T>` as the future to add a timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using SendFutureWithTimeout =
    decltype(Timeout(std::declval<SendFuture<T>&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `ReceiveFutureWithTimeout<T>` is an alias for the type you get if you
/// invoke `Timeout()` with `ReceiveFuture<T>` as the future to add a timeout
/// to.
template <typename T, typename Clock = chrono::SystemClock>
using ReceiveFutureWithTimeout =
    decltype(Timeout(std::declval<ReceiveFuture<T>&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `ReserveSendFutureWithTimeout<T>` is an alias for the type you get if you
/// invoke `Timeout()` with `ReserveSendFuture<T>` as the future to add a
/// timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using ReserveSendFutureWithTimeout =
    decltype(Timeout(std::declval<ReserveSendFuture<T>&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `SendFutureWithTimeoutOrClosed<T>` is an alias for the type you get if you
/// invoke `TimeoutOrClosed()` with `SendFuture<T>` as the future to add a
/// timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using SendFutureWithTimeoutOrClosed =
    decltype(TimeoutOrClosed(std::declval<SendFuture<T>&&>(),
                             std::declval<TimeProvider<Clock>&>(),
                             std::declval<typename Clock::duration>()));

/// `ReceiveFutureWithTimeoutOrClosed<T>` is an alias for the type you get if
/// you invoke `TimeoutOrClosed()` with `ReceiveFuture<T>` as the future to add
/// a timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using ReceiveFutureWithTimeoutOrClosed =
    decltype(TimeoutOrClosed(std::declval<ReceiveFuture<T>&&>(),
                             std::declval<TimeProvider<Clock>&>(),
                             std::declval<typename Clock::duration>()));

/// `ReserveSendFutureWithTimeoutOrClosed<T>` is an alias for the type you get
/// if you invoke `TimeoutOrClosed()` with `ReserveSendFuture<T>` as the future
/// to add a timeout to.
template <typename T, typename Clock = chrono::SystemClock>
using ReserveSendFutureWithTimeoutOrClosed =
    decltype(TimeoutOrClosed(std::declval<ReserveSendFuture<T>&&>(),
                             std::declval<TimeProvider<Clock>&>(),
                             std::declval<typename Clock::duration>()));

/// `CustomFutureWithTimeout<FutureType>` is an alias for the type you get if
/// you invoke `Timeout()` with a `FutureType`, to generate a composite future
/// with a timeout.
template <typename FutureType, typename Clock = chrono::SystemClock>
using CustomFutureWithTimeout =
    decltype(Timeout(std::declval<FutureType&&>(),
                     std::declval<TimeProvider<Clock>&>(),
                     std::declval<typename Clock::duration>()));

/// `CustomFutureWithTimeoutOr<FutureType, U>` is an alias for the type you get
/// if you invoke `TimeoutOr(..., U&&)` with `FutureType`, to generate a
/// composite future with a timeout.
///
/// `U` is either the sentinel value type if you specify a constant value, or
/// `Function<typename FutureType::value_type()>` if you use a function to
/// generate the sentinel value.
template <typename FutureType, typename U, typename Clock = chrono::SystemClock>
using CustomFutureWithTimeoutOr =
    decltype(TimeoutOr(std::declval<FutureType&&>(),
                       std::declval<TimeProvider<Clock>&>(),
                       std::declval<typename Clock::duration>(),
                       std::declval<U&&>()));

/// @endsubmodule

}  // namespace pw::async2

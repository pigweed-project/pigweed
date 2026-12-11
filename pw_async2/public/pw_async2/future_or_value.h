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
#include <variant>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
namespace pw::async2 {

/// @submodule{pw_async2,futures}

/// @brief A wrapper that holds either a pending future or its resolved value.
///
/// `FutureOrValue` is designed for manual polling state machines (in `DoPend`)
/// where a task must wait for multiple independent asynchronous operations to
/// complete. As operations may complete at different times, the results of each
/// may need to be stored across later suspension points while waiting for the
/// remaining operations. `FutureOrValue` simplifies writing such state machines
/// by holding either a pending future or its resolved result.
///
/// @warning `FutureOrValue` should _only_ be used in manual polling contexts,
/// stored directly as a member within the final consumer of the future. It
/// should never be returned from an API or used as a general purpose container,
/// as it breaks async composability. `FutureOrValue` should never be used if
/// the result of a future is consumed immediately. It only provides value when
/// the result needs to persist across subsequent suspension points before it is
/// used.
///
/// @example{pw_async2/examples/futures.cc,pw_async2-examples-futures-future-or-value}
template <typename FutureType, typename Enable = void>
class FutureOrValue {
 public:
  static_assert(!internal::kIsInvalidInPlaceFactory<FutureType>,
                "The argument to FutureOrValue(std::in_place, ...) must be a "
                "zero-argument factory callable");
  static_assert(!std::is_reference_v<FutureType>,
                "FutureOrValue stores futures by value; reference types are "
                "not supported");
  static_assert(!std::is_const_v<FutureType>,
                "Futures in FutureOrValue must not be const");
  static_assert(!std::is_volatile_v<FutureType>,
                "Futures in FutureOrValue must not be volatile");
  static_assert(internal::kIsInvalidInPlaceFactory<FutureType> ||
                    std::is_reference_v<FutureType> ||
                    std::is_const_v<FutureType> ||
                    std::is_volatile_v<FutureType> || Future<FutureType>,
                "FutureOrValue requires a Future type");

  constexpr FutureOrValue() = default;
  template <typename... Args>
  explicit constexpr FutureOrValue(Args&&...) {}
};

template <typename FutureType>
class FutureOrValue<
    FutureType,
    std::enable_if_t<Future<FutureType> &&
                     !std::is_same_v<FutureValue<FutureType>, ReadyType>>> {
 public:
  using value_type = typename FutureType::value_type;

  constexpr FutureOrValue() = default;

  explicit FutureOrValue(FutureType&& future)
      : state_(std::in_place_type<FutureType>, std::move(future)) {}

  /// Constructs a `FutureType` directly in place from a factory callable.
  template <typename Fn,
            typename = std::enable_if_t<
                std::is_same_v<std::invoke_result_t<Fn&&>, FutureType>>>
  explicit constexpr FutureOrValue(std::in_place_t, Fn&& make_future)
      : state_(std::in_place_type<FutureType>,
               internal::InvokeConstruct(std::forward<Fn>(make_future))) {}

  FutureOrValue(const FutureOrValue&) = delete;
  FutureOrValue& operator=(const FutureOrValue&) = delete;

  FutureOrValue(FutureOrValue&&) = default;
  FutureOrValue& operator=(FutureOrValue&&) = default;

  ~FutureOrValue() = default;

  /// Assigns a new future.
  ///
  /// This destroys any existing future (cancelling it) and clears any stored
  /// value.
  FutureOrValue& operator=(FutureType&& future) {
    state_.template emplace<FutureType>(std::move(future));
    return *this;
  }

  /// Constructs a new future in place from `args...`.
  ///
  /// The existing future or value is destroyed before constructing the new
  /// future; none of `args` may alias this `FutureOrValue`.
  template <typename... Args,
            typename = std::enable_if_t<
                !internal::kIsInPlaceFactoryFor<FutureType, Args...> &&
                std::is_constructible_v<FutureType, Args&&...>>>
  void emplace(Args&&... args) {
    state_.template emplace<FutureType>(std::forward<Args>(args)...);
  }

  /// Constructs a new future in place from a factory callable.
  ///
  /// The existing future or value is destroyed before `make_future` is invoked;
  /// `make_future` must not access this `FutureOrValue`.
  template <typename Fn,
            typename = std::enable_if_t<
                std::is_same_v<std::invoke_result_t<Fn&&>, FutureType>>>
  void emplace(std::in_place_t, Fn&& make_future) {
    state_.template emplace<FutureType>(
        internal::InvokeConstruct(std::forward<Fn>(make_future)));
  }

  /// Advances the stored future.
  ///
  /// If the value is already available, returns `true` immediately.
  /// Otherwise, polls the future. If the future resolves, stores the value and
  /// returns `true`. If the future is pending, returns `false`.
  ///
  /// @pre The `FutureOrValue` must not be empty.
  bool Advance(Context& cx) {
    if (std::holds_alternative<value_type>(state_)) {
      return true;
    }
    PW_ASSERT(std::holds_alternative<FutureType>(state_));
    FutureType& future = std::get<FutureType>(state_);
    PW_ASSERT(future.is_pendable());
    auto result = future.Pend(cx);
    if (result.IsPending()) {
      return false;
    }
    state_.template emplace<value_type>(std::move(*result));
    return true;
  }

  /// Returns true if neither a future nor its result is held.
  bool empty() const { return std::holds_alternative<std::monostate>(state_); }

  /// Returns whether the value is available.
  bool has_value() const { return std::holds_alternative<value_type>(state_); }

  /// Returns whether an active future is stored and pending.
  bool has_future() const {
    return std::holds_alternative<FutureType>(state_) &&
           std::get<FutureType>(state_).is_pendable();
  }

  /// Accesses the stored value. Must only be called if `has_value()` is true.
  value_type& value() & {
    PW_ASSERT(has_value());
    return std::get<value_type>(state_);
  }

  const value_type& value() const& {
    PW_ASSERT(has_value());
    return std::get<value_type>(state_);
  }

  /// Accesses the stored value. Must only be called if `has_value()` is true.
  value_type& operator*() & {
    PW_ASSERT(has_value());
    return std::get<value_type>(state_);
  }

  const value_type& operator*() const& {
    PW_ASSERT(has_value());
    return std::get<value_type>(state_);
  }

  value_type* operator->() {
    PW_ASSERT(has_value());
    return &std::get<value_type>(state_);
  }

  const value_type* operator->() const {
    PW_ASSERT(has_value());
    return &std::get<value_type>(state_);
  }

  /// Moves the value out and resets state to empty.
  /// Must only be called if `has_value()` is true.
  value_type Take() {
    PW_ASSERT(has_value());
    value_type val = std::move(std::get<value_type>(state_));
    state_.template emplace<std::monostate>();
    return val;
  }

  /// Cancels the operation by destroying the future and clearing any value.
  void Reset() { state_.template emplace<std::monostate>(); }

 private:
  std::variant<std::monostate, FutureType, value_type> state_;
};

/// Specialization of `FutureOrValue` for `void` futures.
template <typename FutureType>
class FutureOrValue<
    FutureType,
    std::enable_if_t<Future<FutureType> &&
                     std::is_same_v<FutureValue<FutureType>, ReadyType>>> {
 public:
  using value_type = void;

  constexpr FutureOrValue() = default;

  explicit FutureOrValue(FutureType&& future)
      : state_(std::in_place_type<FutureType>, std::move(future)) {}

  /// Constructs a `FutureType` directly in place from a factory callable.
  template <typename Fn,
            typename = std::enable_if_t<
                std::is_same_v<std::invoke_result_t<Fn&&>, FutureType>>>
  explicit constexpr FutureOrValue(std::in_place_t, Fn&& make_future)
      : state_(std::in_place_type<FutureType>,
               internal::InvokeConstruct(std::forward<Fn>(make_future))) {}

  FutureOrValue(const FutureOrValue&) = delete;
  FutureOrValue& operator=(const FutureOrValue&) = delete;

  FutureOrValue(FutureOrValue&&) = default;
  FutureOrValue& operator=(FutureOrValue&&) = default;

  ~FutureOrValue() = default;

  /// Assigns a new future, cancelling any existing future and clearing any
  /// completion state.
  FutureOrValue& operator=(FutureType&& future) {
    state_.template emplace<FutureType>(std::move(future));
    return *this;
  }

  /// Constructs a new future in place from `args...`.
  ///
  /// The existing future or value is destroyed before constructing the new
  /// future; none of `args` may alias this `FutureOrValue`.
  template <typename... Args,
            typename = std::enable_if_t<
                !internal::kIsInPlaceFactoryFor<FutureType, Args...> &&
                std::is_constructible_v<FutureType, Args&&...>>>
  void emplace(Args&&... args) {
    state_.template emplace<FutureType>(std::forward<Args>(args)...);
  }

  /// Constructs a new future in place from a factory callable.
  ///
  /// The existing future or value is destroyed before `make_future` is invoked;
  /// `make_future` must not access this `FutureOrValue`.
  template <typename Fn,
            typename = std::enable_if_t<
                std::is_same_v<std::invoke_result_t<Fn&&>, FutureType>>>
  void emplace(std::in_place_t, Fn&& make_future) {
    state_.template emplace<FutureType>(
        internal::InvokeConstruct(std::forward<Fn>(make_future)));
  }

  /// Advances the stored future, returning `true` once complete or `false` if
  /// still pending.
  ///
  /// @pre The `FutureOrValue` must not be empty.
  bool Advance(Context& cx) {
    if (std::holds_alternative<ReadyType>(state_)) {
      return true;
    }
    PW_ASSERT(std::holds_alternative<FutureType>(state_));
    FutureType& future = std::get<FutureType>(state_);
    PW_ASSERT(future.is_pendable());
    auto result = future.Pend(cx);
    if (result.IsPending()) {
      return false;
    }
    state_.template emplace<ReadyType>();
    return true;
  }

  /// Returns true if neither a future nor its result is held.
  bool empty() const { return std::holds_alternative<std::monostate>(state_); }

  /// Returns whether the future has completed.
  bool has_value() const { return std::holds_alternative<ReadyType>(state_); }

  /// Returns whether an active future is stored and pending.
  bool has_future() const {
    return std::holds_alternative<FutureType>(state_) &&
           std::get<FutureType>(state_).is_pendable();
  }

  /// Resets a completed `FutureOrValue` to empty.
  ///
  /// @pre `has_value()` is `true`.
  void Take() {
    PW_ASSERT(has_value());
    state_.template emplace<std::monostate>();
  }

  /// Cancels any pending future and resets to empty.
  void Reset() { state_.template emplace<std::monostate>(); }

 private:
  std::variant<std::monostate, FutureType, ReadyType> state_;
};

template <typename FutureType>
FutureOrValue(FutureType) -> FutureOrValue<FutureType>;

template <typename Fn, std::enable_if_t<std::is_invocable_v<Fn&&>, int> = 0>
FutureOrValue(std::in_place_t, Fn&&)
    -> FutureOrValue<std::invoke_result_t<Fn&&>>;

template <typename Fn, std::enable_if_t<!std::is_invocable_v<Fn&&>, int> = 0>
FutureOrValue(std::in_place_t, Fn&&)
    -> FutureOrValue<internal::InvalidInPlaceFactory<Fn>>;

/// @endsubmodule

namespace internal {

template <typename... Ts>
bool AdvanceAll(Context& cx, Ts&... ts) {
  return (... & ts.Advance(cx));
}

}  // namespace internal

/// @submodule{pw_async2,futures}

/// @brief Macro to poll multiple `FutureOrValue` objects.
///
/// Returns `Pending()` if any of the provided slots are not ready.
/// Ensures that all provided futures are polled.
///
/// @pre Every slot must be non-empty.
///
/// @param[in] cx The `pw::async2::Context&` with which to poll the futures.
/// @param[in] ... One or more non-empty `FutureOrValue` lvalues to advance.
#define PW_FOV_TRY_ADVANCE(cx, ...)                               \
  do {                                                            \
    if (!::pw::async2::internal::AdvanceAll((cx), __VA_ARGS__)) { \
      return ::pw::async2::Pending();                             \
    }                                                             \
  } while (0)

/// @endsubmodule

}  // namespace pw::async2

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

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
namespace pw::async2 {
namespace internal {

// Guards `JoinFuture` member types so invalid `Futures` fail cleanly at
// `JoinFuture`'s `static_assert`s without secondary instantiation errors.
template <bool kValid, typename... Futures>
struct JoinFutureTraits {
  using value_type = std::tuple<FutureValue<Futures>...>;
  using Tuple = std::tuple<Futures...>;
  using OutputsTuple = std::tuple<Poll<typename Futures::value_type>...>;
  static constexpr OutputsTuple MakeEmptyOutputs() {
    return OutputsTuple(Poll<typename Futures::value_type>(Pending())...);
  }
};

template <typename... Futures>
struct JoinFutureTraits<false, Futures...> {
  using value_type = ReadyType;
  using Tuple = std::tuple<>;
  using OutputsTuple = std::tuple<>;
  static constexpr OutputsTuple MakeEmptyOutputs() { return {}; }
};

}  // namespace internal

/// @submodule{pw_async2,combinators}

/// Future returned from `Join`. Completes when all of its futures have
/// completed, and resolves to a `std::tuple` of their results.
template <typename... Futures>
class [[nodiscard]] JoinFuture {
 private:
  static constexpr bool kValidFutures =
      internal::kAreValidCombinatorFutures<Futures...>;
  using Traits = internal::JoinFutureTraits<kValidFutures, Futures...>;

 public:
  static_assert(sizeof...(Futures) > 0u, "Cannot join an empty set of futures");
  static_assert((!std::is_reference_v<Futures> && ...),
                "JoinFuture stores futures by value; reference types are not "
                "supported");
  static_assert((!std::is_const_v<std::remove_reference_t<Futures>> && ...),
                "Futures in JoinFuture must not be const");
  static_assert((!std::is_volatile_v<std::remove_reference_t<Futures>> && ...),
                "Futures in JoinFuture must not be volatile");
  static_assert(((std::is_reference_v<Futures> || std::is_const_v<Futures> ||
                  std::is_volatile_v<Futures> || Future<Futures>) &&
                 ...),
                "All types in JoinFuture must be Future types");

  using value_type = typename Traits::value_type;

  constexpr JoinFuture() : outputs_(Traits::MakeEmptyOutputs()) {}

  template <bool kEnable = internal::kAreValidCombinatorFutures<Futures...>,
            std::enable_if_t<kEnable, int> = 0>
  explicit constexpr JoinFuture(Futures&&... futures)
      : futures_(std::move(futures)...),
        outputs_(Poll<typename Futures::value_type>(Pending())...),
        state_(FutureState::kPending) {}

  /// Constructs a `JoinFuture` by invoking each `make_futures` callable to
  /// construct the corresponding sub-future directly in place.
  ///
  /// @note The invocation order of `make_futures` is unspecified.
  template <typename... Fns,
            std::enable_if_t<
                internal::AreFactoriesFor<internal::TypeList<Futures...>,
                                          internal::TypeList<Fns...>>::value,
                int> = 0>
  explicit constexpr JoinFuture(std::in_place_t, Fns&&... make_futures)
      : futures_(internal::InvokeConstruct(std::forward<Fns>(make_futures))...),
        outputs_(Traits::MakeEmptyOutputs()),
        state_(FutureState::kPending) {}

  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }

  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  /// Attempts to complete all of the futures, returning `Ready` with their
  /// results if all are complete.
  Poll<value_type> Pend(Context& cx) {
    PW_ASSERT(is_pendable());
    if constexpr (kValidFutures) {
      if (!PendElements(cx, kTupleIndexSequence)) {
        return Pending();
      }

      state_.MarkComplete();
      return TakeOutputs(kTupleIndexSequence);
    } else {
      return Pending();
    }
  }

 private:
  static constexpr auto kTupleIndexSequence =
      std::make_index_sequence<sizeof...(Futures)>();
  using TupleOfOutputValues = typename Traits::value_type;

  /// Pends all non-completed futures at indices `Is...`.
  ///
  /// Returns whether or not all futures have completed.
  template <size_t... Is>
  bool PendElements(Context& cx, std::index_sequence<Is...>) {
    (PendElement<Is>(cx), ...);
    return (std::get<Is>(outputs_).IsReady() && ...);
  }

  /// For future at `kTupleIndex`, if it has not already returned a `Ready`
  /// result, attempts to complete it and store the result in `outputs_`.
  template <size_t kTupleIndex>
  void PendElement(Context& cx) {
    auto& output = std::get<kTupleIndex>(outputs_);
    if (!output.IsReady()) {
      output = std::get<kTupleIndex>(futures_).Pend(cx);
    }
  }

  /// Takes the results of all futures at indices `Is...`.
  template <size_t... Is>
  Poll<TupleOfOutputValues> TakeOutputs(std::index_sequence<Is...>) {
    return Poll<TupleOfOutputValues>(TupleOfOutputValues(TakeOutput<Is>()...));
  }

  /// Takes the result of the future at index `kTupleIndex`.
  template <size_t kTupleIndex>
  FutureValue<
      typename std::tuple_element<kTupleIndex, typename Traits::Tuple>::type>&&
  TakeOutput() {
    return std::move(std::get<kTupleIndex>(outputs_).value());
  }

  typename Traits::Tuple futures_;
  typename Traits::OutputsTuple outputs_;
  FutureState state_;
};

template <typename... Futures>
JoinFuture(Futures&&...) -> JoinFuture<Futures...>;

template <typename... Fns>
JoinFuture(std::in_place_t, Fns&&...)
    -> JoinFuture<std::invoke_result_t<Fns&&>...>;

/// Creates a future which pends the provided futures until all of them have
/// completed.
///
/// When ready, the resulting future returns a tuple containing each future's
/// output in the order the futures were provided.
///
/// The output of a future that produces `void` is a `ReadyType`.
///
/// `Join` takes ownership of its futures, so pass them as rvalues.
///
/// @code{.cpp}
///   join_ = pw::async2::Join(sensor_a_.Read(), sensor_b_.Read());
///   // ...
///   PW_AWAIT(auto results, join_, cx);
///   auto& [a, b] = results;
/// @endcode
template <typename... Futures>
constexpr auto Join(Futures&&... futures) {
  static_assert(sizeof...(Futures) > 0u, "Cannot join an empty set of futures");
  static_assert((!std::is_lvalue_reference_v<Futures> && ...),
                "Join takes ownership of its futures; pass rvalues "
                "(std::move)");
  static_assert((!std::is_rvalue_reference_v<Futures> && ...),
                "Do not specify explicit reference template arguments to Join");
  static_assert((!std::is_const_v<std::remove_reference_t<Futures>> && ...),
                "Futures passed to Join must not be const");
  static_assert((!std::is_volatile_v<std::remove_reference_t<Futures>> && ...),
                "Futures passed to Join must not be volatile");
  static_assert(((std::is_reference_v<Futures> || std::is_const_v<Futures> ||
                  std::is_volatile_v<Futures> || Future<Futures>) &&
                 ...),
                "All arguments to Join must be Future types");
  if constexpr (internal::kAreValidCombinatorFutures<Futures...>) {
    return JoinFuture<Futures...>(std::forward<Futures>(futures)...);
  } else {
    return 0;
  }
}

/// Overload of `Join` that constructs each sub-future directly in place from
/// factory callables.
///
/// @note The invocation order of `make_futures` is unspecified.
template <typename... Fns>
constexpr auto Join(std::in_place_t, Fns&&... make_futures) {
  static_assert(sizeof...(Fns) > 0u, "Cannot join an empty set of futures");
  static_assert((std::is_invocable_v<Fns&&> && ...),
                "All arguments to Join(std::in_place, ...) must be "
                "zero-argument factory callables");
  if constexpr (sizeof...(Fns) > 0u && (std::is_invocable_v<Fns&&> && ...)) {
    static_assert((!std::is_reference_v<std::invoke_result_t<Fns&&>> && ...),
                  "Join takes ownership of its futures; factories must return "
                  "futures by value");
    static_assert((!std::is_const_v<std::invoke_result_t<Fns&&>> && ...),
                  "Futures returned by Join factories must not be const");
    static_assert((!std::is_volatile_v<std::invoke_result_t<Fns&&>> && ...),
                  "Futures returned by Join factories must not be volatile");
    static_assert(((std::is_reference_v<std::invoke_result_t<Fns&&>> ||
                    std::is_const_v<std::invoke_result_t<Fns&&>> ||
                    std::is_volatile_v<std::invoke_result_t<Fns&&>> ||
                    Future<std::invoke_result_t<Fns&&>>) &&
                   ...),
                  "All factories passed to Join must return Future types");
    if constexpr (internal::kAreValidCombinatorFutures<
                      std::invoke_result_t<Fns&&>...>) {
      return JoinFuture<std::invoke_result_t<Fns&&>...>(
          std::in_place, std::forward<Fns>(make_futures)...);
    } else {
      return 0;
    }
  } else {
    return 0;
  }
}

/// @endsubmodule

}  // namespace pw::async2

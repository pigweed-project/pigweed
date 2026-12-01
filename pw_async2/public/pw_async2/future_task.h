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

#include <memory>
#include <new>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
namespace pw::async2 {
namespace internal {

class FutureTaskBase : public Task {
 protected:
  FutureTaskBase() : Task(PW_ASYNC_TASK_NAME("FutureTask")) {}
};

struct InvalidFutureTaskReferenceFactory {};

template <typename T, typename = void>
struct FutureTaskTraits {
  using future_type = std::remove_reference_t<T>;
  using value_type = void;
  using output_type = ReadyType;
  static constexpr ReturnValuePolicy kDefaultPolicy = ReturnValuePolicy::kKeep;
};

template <typename T>
struct FutureTaskTraits<
    T,
    std::void_t<typename std::remove_reference_t<T>::value_type>> {
  using future_type = std::remove_reference_t<T>;
  using value_type = typename future_type::value_type;
  using output_type = FutureValue<future_type>;
  static constexpr ReturnValuePolicy kDefaultPolicy =
      std::is_void_v<value_type> ? ReturnValuePolicy::kDiscard
                                 : ReturnValuePolicy::kKeep;
};

}  // namespace internal

/// @submodule{pw_async2,tasks}

/// Creates a task that pends a future until it completes.
///
/// `FutureTask` can be initialized in a few ways:
///
/// - Default construct: `FutureTask<MyFuture> task`
/// - Move a future: `FutureTask task(std::move(future))`
/// - Construct a future in place: `FutureTask<MyFuture> task(arg1, arg2)`
/// - Construct in place from a factory:
///   `FutureTask task(std::in_place, factory)`
/// - Refer to an existing future: `FutureTask<MyFuture&> task(future)`
///
/// A `FutureTask` that owns its future can be assigned a new future when the
/// task is not registered with a `Dispatcher`:
///
/// - Assign a future: `task = std::move(future)`
/// - Construct a future in place: `task.emplace_future(arg1, arg2)`
/// - Construct in place from a factory:
///   `task.emplace_future(std::in_place, factory)`
/// - Reset to an empty future: `task.reset()`
///
/// The future's return value is stored and can be accessed through `value()`
/// after joining, or by calling `Wait()`. For futures returning `void`, the
/// return value is discarded by default (`ReturnValuePolicy::kDiscard`). To
/// discard the return value futures returning non-`void`, specify
/// `ReturnValuePolicy::kDiscard`.
///
/// @warning `FutureTask` is intended for test and occasional production use. A
/// `FutureTask` does not contain logic, and relying too much on `FutureTasks`
/// could push logic out of async tasks, which nullifies the benefits of
/// `pw_async2`. Creating a task for each future is also less efficient than
/// having one task work with multiple futures.
template <typename T,
          ReturnValuePolicy policy =
              internal::FutureTaskTraits<T>::kDefaultPolicy>
class FutureTask final : public internal::FutureTaskBase {
 public:
  /// The type of the future that is pended by this task.
  using future_type = std::remove_reference_t<T>;

  /// The type produced by this tasks's future when it completes.
  using value_type = typename internal::FutureTaskTraits<T>::value_type;

  /// Creates a `FutureTask` with a default-constructed future.
  ///
  /// A default-constructed future is empty and cannot be pended
  /// (`is_pendable()` is `false`). A valid future must be assigned before this
  /// task is run by a `Dispatcher`, or `Pend` will crash.
  template <typename U = T,
            typename = std::enable_if_t<!std::is_reference_v<U>>>
  constexpr FutureTask() : FutureTaskBase(), future_(), output_(Pending()) {}

  /// Constructs a `FutureTask`. Forwards arguments to the future's constructor
  /// for `FutureTask`s that own their future. Reference `FutureTask`s take a
  /// mutable reference to their future.
  template <typename Arg = T,
            typename... Args,
            typename = std::enable_if_t<
                !std::is_same_v<std::remove_cv_t<std::remove_reference_t<Arg>>,
                                FutureTask> &&
                !internal::kIsInPlaceFactoryFor<T, Arg, Args...> &&
                std::is_constructible_v<T, Arg, Args...>>>
  explicit constexpr FutureTask(Arg&& arg, Args&&... args)
      : FutureTaskBase(),
        future_(std::forward<Arg>(arg), std::forward<Args>(args)...),
        output_(Pending()) {}

  /// Constructs a `FutureTask` by invoking `make_future` to construct the
  /// inner future directly in place.
  template <typename Fn,
            typename =
                std::enable_if_t<!std::is_reference_v<T> &&
                                 std::is_same_v<std::invoke_result_t<Fn&&>, T>>>
  explicit constexpr FutureTask(std::in_place_t, Fn&& make_future)
      : FutureTaskBase(),
        future_(std::forward<Fn>(make_future)()),
        output_(Pending()) {}

  template <bool kInvalid = !Future<future_type>,
            typename... InvalidArgs,
            std::enable_if_t<kInvalid, int> = 0>
  explicit constexpr FutureTask(std::in_place_t, InvalidArgs&&...)
      : FutureTaskBase(), future_(), output_(Pending()) {}

  FutureTask(const FutureTask&) = delete;
  FutureTask& operator=(const FutureTask&) = delete;
  FutureTask(FutureTask&&) = delete;
  FutureTask& operator=(FutureTask&&) = delete;

  /// Assigns a new future to be pended by this task, resetting any previous
  /// `Poll` result to `Pending`.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  template <typename U = T,
            typename = std::enable_if_t<
                !std::is_same_v<std::remove_cv_t<std::remove_reference_t<U>>,
                                FutureTask> &&
                !std::is_reference_v<T> && std::is_assignable_v<T&, U>>>
  FutureTask& operator=(U&& future) {
    PW_ASSERT(!IsRegistered());
    future_ = std::forward<U>(future);
    output_ = Pending();
    return *this;
  }

  ~FutureTask() override { Deregister(); }

  /// Constructs a new future in place to be pended by this task, resetting any
  /// previous `Poll` result to `Pending`.
  ///
  /// The previous inner future is destroyed before constructing the new one.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  /// @pre None of `args` may alias this `FutureTask`.
  /// @note In C++17 (`[basic.life]/8`), `T` must not have `const` or reference
  /// non-static data members.
  template <
      typename... Args,
      typename = std::enable_if_t<!std::is_reference_v<T> &&
                                  !internal::kIsInPlaceFactoryFor<T, Args...> &&
                                  std::is_constructible_v<T, Args...>>>
  void emplace_future(Args&&... args) {
    PW_ASSERT(!IsRegistered());
    std::destroy_at(std::addressof(future_));
    ::new (static_cast<void*>(std::addressof(future_)))
        T(std::forward<Args>(args)...);
    output_ = Pending();
  }

  /// Constructs a new future in place from a factory callable, resetting any
  /// previous `Poll` result to `Pending`.
  ///
  /// The previous inner future is destroyed before `make_future` is invoked.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  /// @pre `make_future` must not access this `FutureTask`.
  /// @note In C++17 (`[basic.life]/8`), `T` must not have `const` or reference
  /// non-static data members.
  template <typename Fn,
            typename =
                std::enable_if_t<!std::is_reference_v<T> &&
                                 std::is_same_v<std::invoke_result_t<Fn&&>, T>>>
  void emplace_future(std::in_place_t, Fn&& make_future) {
    PW_ASSERT(!IsRegistered());
    std::destroy_at(std::addressof(future_));
    ::new (static_cast<void*>(std::addressof(future_)))
        T(std::forward<Fn>(make_future)());
    output_ = Pending();
  }

  /// Resets the inner future to a default-constructed state and clears any
  /// previous `Poll` result.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  template <typename U = T,
            typename = std::enable_if_t<!std::is_reference_v<U>>>
  void reset() {
    emplace_future();
  }

  /// Returns whether the inner future is pendable.
  ///
  /// A default-constructed future or a completed future is not pendable.
  [[nodiscard]] constexpr bool is_pendable() const {
    if constexpr (Future<future_type>) {
      return future_.is_pendable();
    } else {
      return false;
    }
  }

  /// Returns whether the inner future has completed.
  [[nodiscard]] constexpr bool is_complete() const {
    if constexpr (Future<future_type>) {
      return future_.is_complete();
    } else {
      return false;
    }
  }

  /// Returns whether the task ran and set `value()` to the future's return
  /// value.
  [[nodiscard]] constexpr bool has_value() const { return output_.IsReady(); }

  /// Takes the `Poll` result from the most recent task run. This function is
  /// NOT thread safe. It cannot be called when the task may run on another
  /// thread.
  Poll<value_type> TakePoll() { return std::move(output_); }

  /// Returns the value produced by the future.
  ///
  /// @pre The task MUST have been @ref Task::BlockingJoin "joined" first.
  typename internal::FutureTaskTraits<T>::output_type& value() & {
    return output_.value();
  }
  /// @copydoc value
  const typename internal::FutureTaskTraits<T>::output_type& value() const& {
    return output_.value();
  }
  /// @copydoc value
  typename internal::FutureTaskTraits<T>::output_type&& value() && {
    return std::move(output_).value();
  }
  /// @copydoc value
  const typename internal::FutureTaskTraits<T>::output_type&& value() const&& {
    return std::move(output_).value();
  }

  /// Joins that task, blocking until the future completes, then returns a
  /// reference its value.
  typename internal::FutureTaskTraits<T>::output_type& Wait() {
    Task::BlockingJoin();
    return *output_;
  }

 private:
  static_assert(!internal::kIsInvalidInPlaceFactory<T>,
                "The argument to FutureTask(std::in_place, ...) must be a "
                "zero-argument factory callable");
  static_assert(
      !std::is_same_v<T, internal::InvalidFutureTaskReferenceFactory>,
      "FutureTask(std::in_place, ...) factories must return a Future by value");
  static_assert(!std::is_const_v<future_type>,
                "Futures in FutureTask must not be const");
  static_assert(!std::is_volatile_v<future_type>,
                "Futures in FutureTask must not be volatile");
  static_assert(
      internal::kIsInvalidInPlaceFactory<T> ||
          std::is_same_v<T, internal::InvalidFutureTaskReferenceFactory> ||
          std::is_const_v<future_type> || std::is_volatile_v<future_type> ||
          Future<future_type>,
      "FutureTask requires a Future type");

  Poll<> DoPend(Context& cx) override {
    if constexpr (Future<future_type>) {
      output_ = future_.Pend(cx);
      return output_.Readiness();
    } else {
      return Pending();
    }
  }

  T future_;
  Poll<value_type> output_;
};

/// Specialization of `FutureTask` that discards the return value of the future.
template <typename T>
class FutureTask<T, ReturnValuePolicy::kDiscard> final
    : public internal::FutureTaskBase {
 public:
  /// The type of the future that is pended by this task.
  using future_type = std::remove_reference_t<T>;

  /// The type produced by this tasks's future when it completes.
  using value_type = typename internal::FutureTaskTraits<T>::value_type;

  /// @copydoc FutureTask::FutureTask()
  template <typename U = T,
            typename = std::enable_if_t<!std::is_reference_v<U>>>
  constexpr FutureTask() : FutureTaskBase(), future_() {}

  /// Constructs a `FutureTask`. Forwards arguments to the future's constructor
  /// for `FutureTask`s that own their future. Reference `FutureTask`s take a
  /// mutable reference to their future.
  template <typename Arg = T,
            typename... Args,
            typename = std::enable_if_t<
                !std::is_same_v<std::remove_cv_t<std::remove_reference_t<Arg>>,
                                FutureTask> &&
                !internal::kIsInPlaceFactoryFor<T, Arg, Args...> &&
                std::is_constructible_v<T, Arg, Args...>>>
  explicit constexpr FutureTask(Arg&& arg, Args&&... args)
      : FutureTaskBase(),
        future_(std::forward<Arg>(arg), std::forward<Args>(args)...) {}

  /// @copydoc FutureTask::FutureTask(std::in_place_t, Fn&&)
  template <typename Fn,
            typename =
                std::enable_if_t<!std::is_reference_v<T> &&
                                 std::is_same_v<std::invoke_result_t<Fn&&>, T>>>
  explicit constexpr FutureTask(std::in_place_t, Fn&& make_future)
      : FutureTaskBase(), future_(std::forward<Fn>(make_future)()) {}

  template <bool kInvalid = !Future<future_type>,
            typename... InvalidArgs,
            std::enable_if_t<kInvalid, int> = 0>
  explicit constexpr FutureTask(std::in_place_t, InvalidArgs&&...)
      : FutureTaskBase(), future_() {}

  FutureTask(const FutureTask&) = delete;
  FutureTask& operator=(const FutureTask&) = delete;
  FutureTask(FutureTask&&) = delete;
  FutureTask& operator=(FutureTask&&) = delete;

  /// @copydoc FutureTask::operator=(U&&)
  template <typename U = T,
            typename = std::enable_if_t<
                !std::is_same_v<std::remove_cv_t<std::remove_reference_t<U>>,
                                FutureTask> &&
                !std::is_reference_v<T> && std::is_assignable_v<T&, U>>>
  FutureTask& operator=(U&& future) {
    PW_ASSERT(!IsRegistered());
    future_ = std::forward<U>(future);
    return *this;
  }

  ~FutureTask() override { Deregister(); }

  /// Constructs a new future in place to be pended by this task.
  ///
  /// The previous inner future is destroyed before constructing the new one.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  /// @pre None of `args` may alias this `FutureTask`.
  /// @note In C++17 (`[basic.life]/8`), `T` must not have `const` or reference
  /// non-static data members.
  template <
      typename... Args,
      typename = std::enable_if_t<!std::is_reference_v<T> &&
                                  !internal::kIsInPlaceFactoryFor<T, Args...> &&
                                  std::is_constructible_v<T, Args...>>>
  void emplace_future(Args&&... args) {
    PW_ASSERT(!IsRegistered());
    std::destroy_at(std::addressof(future_));
    ::new (static_cast<void*>(std::addressof(future_)))
        T(std::forward<Args>(args)...);
  }

  /// Constructs a new future in place from a factory callable to be pended by
  /// this task.
  ///
  /// The previous inner future is destroyed before `make_future` is invoked.
  ///
  /// @pre The task MUST NOT be registered with a `Dispatcher`
  /// (`!IsRegistered()`).
  /// @pre `make_future` must not access this `FutureTask`.
  /// @note In C++17 (`[basic.life]/8`), `T` must not have `const` or reference
  /// non-static data members.
  template <typename Fn,
            typename =
                std::enable_if_t<!std::is_reference_v<T> &&
                                 std::is_same_v<std::invoke_result_t<Fn&&>, T>>>
  void emplace_future(std::in_place_t, Fn&& make_future) {
    PW_ASSERT(!IsRegistered());
    std::destroy_at(std::addressof(future_));
    ::new (static_cast<void*>(std::addressof(future_)))
        T(std::forward<Fn>(make_future)());
  }

  /// @copydoc FutureTask::reset
  template <typename U = T,
            typename = std::enable_if_t<!std::is_reference_v<U>>>
  void reset() {
    emplace_future();
  }

  /// @copydoc FutureTask::is_pendable
  [[nodiscard]] constexpr bool is_pendable() const {
    if constexpr (Future<future_type>) {
      return future_.is_pendable();
    } else {
      return false;
    }
  }

  /// @copydoc FutureTask::is_complete
  [[nodiscard]] constexpr bool is_complete() const {
    if constexpr (Future<future_type>) {
      return future_.is_complete();
    } else {
      return false;
    }
  }

 private:
  static_assert(!std::is_const_v<future_type>,
                "Futures in FutureTask must not be const");
  static_assert(!std::is_volatile_v<future_type>,
                "Futures in FutureTask must not be volatile");
  static_assert(std::is_const_v<future_type> ||
                    std::is_volatile_v<future_type> || Future<future_type>,
                "FutureTask requires a Future type");

  Poll<> DoPend(Context& cx) override {
    if constexpr (Future<future_type>) {
      Poll<value_type> poll = future_.Pend(cx);
      return poll.Readiness();
    } else {
      return Pending();
    }
  }

  T future_;
};

template <typename T>
FutureTask(T&& value) -> FutureTask<T>;

template <typename Fn,
          std::enable_if_t<std::is_invocable_v<Fn&&> &&
                               !std::is_reference_v<std::invoke_result_t<Fn&&>>,
                           int> = 0>
FutureTask(std::in_place_t, Fn&&) -> FutureTask<std::invoke_result_t<Fn&&>>;

template <typename Fn,
          std::enable_if_t<std::is_invocable_v<Fn&&> &&
                               std::is_reference_v<std::invoke_result_t<Fn&&>>,
                           int> = 0>
FutureTask(std::in_place_t, Fn&&)
    -> FutureTask<internal::InvalidFutureTaskReferenceFactory>;

template <typename Fn, std::enable_if_t<!std::is_invocable_v<Fn&&>, int> = 0>
FutureTask(std::in_place_t, Fn&&)
    -> FutureTask<internal::InvalidInPlaceFactory<Fn>>;

/// @endsubmodule

}  // namespace pw::async2

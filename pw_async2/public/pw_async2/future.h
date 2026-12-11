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

#include <cstddef>
#include <utility>

#include "pw_containers/intrusive_forward_list.h"
#include "pw_sync/lock_annotations.h"

#ifdef __cpp_concepts
#include <concepts>
#endif  // __cpp_concepts

#include <mutex>
#include <optional>
#include <type_traits>

#include "lib/stdcompat/utility.h"
#include "pw_assert/assert.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_async2/waker.h"
#include "pw_containers/intrusive_list.h"
#include "pw_memory/container_of.h"
#include "pw_sync/interrupt_spin_lock.h"

namespace pw::async2 {

/// @submodule{pw_async2,futures}

#ifdef __cpp_concepts

/// @concept pw::async2::Future
///
/// A future is an object that represents the value of an asynchronous
/// operation which may not yet be complete. Upon completion, the future
/// produces the result of that operation.
///
/// Futures are the core interface to `pw_async2` asynchronous APIs. Each
/// future is a unique concrete type, which all share a common interface.
/// You can verify that a type is a valid future using
/// `static_assert(pw::async2::Future<MyFuture>);`.
///
/// # Future API
/// A future exposes the following API:
///
/// - A default constructor that initializes the future to an empty state. An
///   empty future does not represent an asynchronous operation and is neither
///   pendable nor complete.
/// - A destructor that cancels the future's asynchronous operation.
/// - A move constructor and move assignment operator. Moving a future
///   transfers its asynchronous operation to the destination. The moved-from
///   future is left empty and detached from the operation.
/// - `value_type`: Type alias for the value produced by the future. It is
///   `void` if the future produces no value.
/// - `Poll<value_type> Pend(Context& cx)`: Advances the asynchronous operation
///   until no further progress is possible.
/// - `bool is_pendable() const`: Returns whether the future represents an
///   active asynchronous operation which can be pended.
/// - `bool is_complete() const`: Returns whether the future has already
///   completed and had its result consumed.
///
/// # Ownership and lifetime
/// Futures are owned by the caller of an asynchronous operation. The task that
/// receives the future is responsible for storing and polling it.
///
/// Destroying a future cancels its operation, as does overwriting it with
/// move assignment. Cancellation must complete synchronously, before the
/// destructor or move assignment operator returns.
///
/// A future may only be pended by one task at a time, and is not thread-safe
/// unless documented otherwise.
///
/// # Polling
/// Futures are lazy and do nothing on their own. Creating a future must not
/// start its operation. The task owning a future must poll it to drive it to
/// completion. Calling a future's `Pend` function advances its operation and
/// returns one of two values:
///
/// - `Pending()`: The asynchronous operation has not yet finished. The future
///   must make sure that the task polling it is woken when the future can make
///   additional progress.
/// - `Ready(value)`: The operation has completed, and the value is now
///   available.
///
/// Once a future returns `Ready`, it is complete and its state is final. It is
/// an error to poll it again. Its owner must be free to destroy the future
/// immediately following a `Ready` return without invalidating its result, so
/// the value must not contain references to the future or its internal state.
///
/// A task typically stores a future as a member, creates it when it is needed,
/// and polls it with `PW_AWAIT`:
///
/// @code{.cpp}
///   if (!future_.is_pendable()) {
///     future_ = sensor_.Read();
///   }
///   PW_AWAIT(auto reading, future_, cx);
/// @endcode
///
/// # Composability
/// Futures can be classified into two categories: leaf futures and composite
/// futures.
///
/// A leaf future is woken directly by an external event or provider. It holds
/// a `Waker`, which it stores from the `Context` before it returns `Pending`.
///
/// A composite future is built from one or more child futures. It holds no
/// `Waker`. It passes its `Context` to its children when it polls them, and
/// they wake the task. A composite future must follow these rules:
///
/// - Before returning `Pending`, it must poll every child that it is waiting
///   on.
/// - Before it returns `Pending`, it must re-poll or destroy every child that
///   it polled earlier and that is still pendable.
/// - When it returns `Ready`, it must destroy every child that has not
///   returned `Ready`.
///
/// @example{pw_async2/examples/futures.cc,pw_async2-future-click}
///
/// See [Futures](../../pw_async2/futures.html) and the
/// [async2 contract](../../pw_async2/contract.html) for more information.
template <typename T>
concept Future = requires {
  // Result type produced on completion (may be `void`; `FutureValue<T>` maps
  // `void` to `ReadyType` for generic code).
  typename T::value_type;

  // Returns whether `Pend` may be called.
  static_cast<bool (T::*)() const>(&T::is_pendable);

  // Returns whether `Pend` has returned `Ready`.
  static_cast<bool (T::*)() const>(&T::is_complete);

  // Advances the future. Returns `Ready` when the operation completes.
  // Otherwise, returns `Pending` and makes sure the task that is pending it is
  // woken when the future can make progress. A leaf future does this by
  // storing a waker from the `Context`. Any other future does it by passing
  // the `Context` to the futures it waits on.
  //
  // After `Pend` returns `Ready`, it must not be called again, and the future
  // must be safe to destroy.
  static_cast<Poll<typename T::value_type> (T::*)(Context&)>(&T::Pend);

  // Must default-construct to empty, cancel on destruction, and be movable.
} && std::default_initializable<T> && std::destructible<T> && std::movable<T>;

#else  // C++17 version

namespace internal {

template <typename T, typename = void>
struct is_future : std::false_type {};

template <typename T>
struct is_future<
    T,
    std::void_t<std::enable_if_t<!std::is_const_v<T> && !std::is_volatile_v<T>>,
                typename T::value_type,
                decltype(static_cast<bool (T::*)() const>(&T::is_pendable)),
                decltype(static_cast<bool (T::*)() const>(&T::is_complete)),
                decltype(static_cast<Poll<typename T::value_type> (T::*)(
                             Context&)>(&T::Pend)),
                decltype(std::declval<T&>() = std::declval<T>())>>
    : std::conjunction<
          std::is_default_constructible<T>,
          std::is_nothrow_destructible<T>,
          std::is_move_constructible<T>,
          std::is_convertible<T, T>,
          std::is_same<decltype(std::declval<T&>() = std::declval<T>()), T&>,
          std::is_swappable<T>> {};

}  // namespace internal

// This variable is named as a type to match the C++20 concept. This makes it
// possible to use `Future` in static asserts in either C++17 or C++20.
template <typename T>
inline constexpr bool Future = internal::is_future<T>::value;

#endif  // __cpp_concepts

/// The value type of the future. Maps `void` to `ReadyType`, so that
/// `FutureValue<Future>` can always be instantiated and referenced. Use
/// `Future::value_type` directly if `void` is preferable.
template <typename T>
using FutureValue = std::conditional_t<std::is_void_v<typename T::value_type>,
                                       ReadyType,
                                       typename T::value_type>;

/// Standard pw_async2 future states. Used by `FutureCore` and may be used by
/// custom future implementations.
///
/// A default-constructed `FutureState` is empty. Moving a `FutureState`
/// leaves the moved-from object empty.
class FutureState {
 public:
  /// Tag for constructing an active future, for which `Pend` may be called.
  enum Pending { kPending };

  /// Tag for constructing a future that is guaranteed to return `Ready` from
  /// the next `Pend` call.
  enum ReadyForCompletion { kReadyForCompletion };

  /// Represents an empty future. The future does not yet represent an
  /// asynchronous operation and `Pend` may not be called.
  constexpr FutureState() : pend_state_(PendState::kEmpty) {}

  /// Represents an active future, for which `Pend` may be called.
  constexpr FutureState(Pending) : pend_state_(PendState::kPending) {}

  /// Represents a future that is guaranteed to return `Ready` from the next
  /// `Pend` call. Use of the `ReadyForCompletion` state is optional. Future
  /// implementations may skip from `Pending` to `Complete` if desired. Use it
  /// for a future whose result is already known when it is created.
  constexpr FutureState(ReadyForCompletion)
      : pend_state_(PendState::kPending), ready_(true) {}

  constexpr FutureState(const FutureState&) = delete;
  constexpr FutureState& operator=(const FutureState&) = delete;

  /// Move constructs a `FutureState`, leaving the other in its default
  /// constructed / empty state.
  constexpr FutureState(FutureState&& other)
      : pend_state_(cpp20::exchange(other.pend_state_, PendState::kEmpty)),
        ready_(cpp20::exchange(other.ready_, false)) {}

  constexpr FutureState& operator=(FutureState&& other) {
    pend_state_ = cpp20::exchange(other.pend_state_, PendState::kEmpty);
    ready_ = cpp20::exchange(other.ready_, false);
    return *this;
  }

  /// @returns Whether the future's `Pend()` function can be called.
  [[nodiscard]] constexpr bool is_pendable() const {
    return pend_state_ == PendState::kPending;
  }

  /// @returns Whether `Pend()` returned `Ready`.
  [[nodiscard]] constexpr bool is_complete() const {
    return pend_state_ == PendState::kComplete;
  }

  /// @returns `true` if the next `Pend()` call is guaranteed to return `Ready`.
  /// Not all future implementations use the ready state; `Pend()` may return
  /// `Ready` even though `is_ready` is `false`.
  ///
  /// `is_ready()` is not changed by calls to `MarkComplete`.
  [[nodiscard]] constexpr bool is_ready() const { return ready_; }

  /// @returns `true` if the future was NOT default constructed. The future
  /// either represents an active or completed asynchronous operation.
  [[nodiscard]] constexpr bool is_initialized() const {
    return pend_state_ != PendState::kEmpty;
  }

  /// Indicates that the future is ready for completion. The next `Pend()` call
  /// must return `Ready`. Use of `MarkReady()` is optional; futures can return
  /// `Ready` and be completed while `is_ready()` is false.
  ///
  /// @warning Only call `MarkReady()` when the future will no longer be
  /// accessed outside of `Pend()`.
  void MarkReady() { ready_ = true; }

  /// Indicates that the future has completed and cannot be pended again.
  ///
  /// @warning `MarkComplete()` may only be called within a `Pend()`
  /// implementation when it will return `Ready`.
  void MarkComplete() { pend_state_ = PendState::kComplete; }

 private:
  // The future's pend_state_ is exclusively managed by the task that creates
  // and pends the future.
  enum class PendState : unsigned char {
    // The future is in a default constructed, empty state. It does not
    // represent an async operation and `Pend()` cannot be called.
    kEmpty,

    // `Pend()` may be called to advance the operation represented by this
    // future. `Pend()` may return `Ready()` or `Pending()`.
    kPending,

    // A previous call to `Pend()` returned `Ready()`.
    kComplete,
  } pend_state_;

  // Indicates that a future was put in a ready-to-complete state.
  //
  // The ready flag is only set by code that wakes or advances a future,
  // typically outside of the task that pends it.
  bool ready_ = false;
};

/// `FutureCore` provides common functionality for leaf futures that need to be
/// wakeable and stored in a list.
///
/// This class provides the core mechanism for:
/// - Storing a `Waker` to be woken up.
/// - Tracking future state.
/// - Being part of an intrusive `FutureList`.
///
/// `FutureCore` is an optional helper. A leaf future may store its `Waker` and
/// track its state in any other way. A composite future does not need
/// `FutureCore`, because it holds no `Waker`. It can track its state with a
/// `FutureState`.
///
/// It is designed to be used as a member of a concrete future class
/// (composition) rather than a base class, to simplify move semantics,
/// object lifetime, and thread safety.
///
/// `FutureCore` does not remove itself from its list when it is destroyed, and
/// destroying a `FutureCore` that is still in a list crashes. A future must
/// call `Unlist()` or `Reset()` in its destructor.
///
/// A list of futures usually needs a lock. Annotate the `FutureCore` member
/// with `PW_GUARDED_BY` so that the compiler checks that code holds the lock
/// when it uses the `FutureCore`. The future's destructor and move operations
/// must hold the lock too.
///
/// @example{pw_async2/examples/custom_future.cc,pw_async2-examples-custom-future}
class FutureCore : public IntrusiveForwardList<FutureCore>::Item {
 public:
  constexpr FutureCore() = default;

  FutureCore(FutureCore&& other) noexcept;

  FutureCore& operator=(FutureCore&& other) noexcept;

  /// Constructs a pending `FutureCore` that represents an async operation.
  /// `Pend` must be called until it returns `Ready`.
  ///
  /// A pending `FutureCore` must be tracked by its provider (e.g. in a
  /// `FutureList`).
  explicit constexpr FutureCore(FutureState::Pending)
      : state_(FutureState::kPending) {}

  /// Creates a wakeable future that is ready for completion. The next call to
  /// `Pend` must return `Ready`.
  explicit constexpr FutureCore(FutureState::ReadyForCompletion)
      : state_(FutureState::kReadyForCompletion) {}

  FutureCore(const FutureCore&) = delete;
  FutureCore& operator=(const FutureCore&) = delete;

  ~FutureCore() = default;

  /// @copydoc FutureState::is_pendable
  [[nodiscard]] constexpr bool is_pendable() const {
    return state_.is_pendable();
  }

  /// @copydoc FutureState::is_complete
  [[nodiscard]] constexpr bool is_complete() const {
    return state_.is_complete();
  }

  /// @returns `true` if the next `Pend()` call is guaranteed to return `Ready`.
  /// Depending on the implementation, `Pend()` may return `Ready` while
  /// `is_ready` is `false`.
  ///
  /// Future implementations call `WakeAndMarkReady` to set `is_ready` to
  /// `true`.
  [[nodiscard]] constexpr bool is_ready() const { return state_.is_ready(); }

  /// @copydoc FutureState::is_initialized
  [[nodiscard]] constexpr bool is_initialized() const {
    return state_.is_initialized();
  }

  /// Wakes the task waiting on the future, if any. The future must be pended in
  /// order to make progress.
  void Wake() { waker_.Wake(); }

  /// Wakes the task pending the future and sets `is_ready` to `true`. Only call
  /// this if the next call to the future's `Pend()` will return `Ready`.
  ///
  /// @pre The future must be ready to complete and only accessible by the task
  /// pending it.
  void WakeAndMarkReady() {
    // Mark ready before waking to guarantee so that task will run with the
    // ready future (though `is_ready()` should only be accessed in `Pend()`
    // with a lock held anyway).
    state_.MarkReady();
    Wake();
  }

  /// Provides direct access to the waker for future implementations that
  /// manually store a waker.
  ///
  /// @warning Do not use this function when `FutureCore::DoPend` is used.
  /// `FutureCore::DoPend` stores the waker when `Pend()` returns `Pending`.
  Waker& waker() { return waker_; }

  /// Mark the future as complete, which indicates that a future has returned
  /// `Ready` from its `Pend` function.
  ///
  /// @warning Do not use this function when `FutureCore::DoPend` is used.
  /// `FutureCore::DoPend` calls `MarkComplete` when `Pend()` returns `Ready`.
  void MarkComplete() {
    waker_.Clear();
    state_.MarkComplete();
  }

  /// Removes this future from its list, if it is in one.
  void Unlist() { unlist(); }

  /// Unlists the `FutureCore` and resets it to the empty state.
  void Reset() {
    Unlist();
    waker_.Clear();
    state_ = FutureState();
  }

  /// Optional `Pend()` function that defers to the future implementation's
  /// `DoPend(Context&)` function. `FutureCore::DoPend` does the following:
  ///
  /// - Asserts that the future is pendable.
  /// - If the future's `DoPend` returns `Pending`, stores a waker with
  ///   `FutureType::kWaitReason` as its wait reason.
  /// - If the future's `DoPend` returns `Ready`, marks the future as complete.
  ///
  /// The future type must define `DoPend(Context&)` and a
  /// `static constexpr const char kWaitReason[]`. If they are private, the
  /// future type must declare `FutureCore` as a friend.
  ///
  /// It is recommended for `Pend` to use `FutureCore::DoPend`, but not
  /// required. Custom `Pend` implementations must enforce the same semantics.
  template <typename FutureType>
  auto DoPend(FutureType& future, Context& cx) PW_NO_LOCK_SAFETY_ANALYSIS {
    PW_ASSERT(is_pendable());

    auto poll = future.DoPend(cx);
    if (poll.IsPending()) {
      PW_ASYNC_STORE_WAKER(cx, waker_, FutureType::kWaitReason);
    } else {
      MarkComplete();
    }

    return poll;
  }

  /// @returns whether the future is currently in a list.
  [[nodiscard]] bool in_list() const { return !unlisted(); }

 private:
  friend class BaseFutureList;  // for IntrusiveForwardList::Item functions

  Waker waker_;
  FutureState state_;
};

/// A list of `FutureCore`s with common future-related operations. Future
/// providers may use `BaseFutureList` or `FutureList` in place of a plain
/// `IntrusiveForwardList`.
///
/// This class does not provide any locking. It is the responsibility of the
/// user to ensure safety, typically by holding a lock in the containing
/// provider.
class BaseFutureList {
 public:
  constexpr BaseFutureList() = default;

  bool empty() const { return list_.empty(); }

  size_t size() const;

  using iterator = IntrusiveForwardList<FutureCore>::iterator;
  using const_iterator = IntrusiveForwardList<FutureCore>::const_iterator;

  iterator begin() { return list_.begin(); }
  iterator end() { return list_.end(); }
  const_iterator begin() const { return list_.begin(); }
  const_iterator end() const { return list_.end(); }

  iterator before_begin() { return list_.before_begin(); }
  const_iterator before_begin() const { return list_.before_begin(); }

  iterator erase_after(iterator pos) { return list_.erase_after(pos); }

  FutureCore& front() { return list_.front(); }

  /// Adds `future` to the back of the list. This takes linear time.
  void Push(FutureCore& future) { containers::PushBackSlow(list_, future); }

  /// Adds `future` to the list. Crashes if the list is not empty.
  void PushRequireEmpty(FutureCore& future);

  /// Adds `future` to the list if the list is empty. Returns `false` if it is
  /// not.
  bool PushIfEmpty(FutureCore& future);

  /// Removes and returns the first future, or returns `nullptr` if the list is
  /// empty.
  FutureCore* PopIfAvailable() { return list_.empty() ? nullptr : &Pop(); }

  /// Removes and returns the first future.
  ///
  /// @pre The list must not be empty.
  FutureCore& Pop() {
    FutureCore& future = list_.front();
    list_.pop_front();
    return future;
  }

  /// Pops the next future from the list and calls `WakeAndMarkReady()`.
  ///
  /// @pre The list must not be empty.
  void ResolveOne() {
    list_.front().WakeAndMarkReady();
    list_.pop_front();
  }

  /// Pops the next future from the list, if there is one, and calls
  /// `WakeAndMarkReady()`.
  void ResolveOneIfAvailable() {
    if (!list_.empty()) {
      ResolveOne();
    }
  }

  /// Pops all futures and calls `WakeAndMarkReady()` on them.
  void ResolveAll();

 protected:
  IntrusiveForwardList<FutureCore>& list() { return list_; }

 private:
  IntrusiveForwardList<FutureCore> list_;
};

/// List of futures of a custom future type. This is a minimal extension to
/// `BaseFutureList`.
///
/// @tparam kGetFutureImpl a function that converts a `FutureCore&` to its
///     corresponding future type
/// @tparam kGetFutureCore a function that converts a future reference to its
///     corresponding `FutureCore`.
template <auto kGetFutureImpl, auto kGetFutureCore>
class CustomFutureList : public BaseFutureList {
 public:
  using value_type = std::remove_reference_t<decltype(*kGetFutureImpl(
      std::declval<FutureCore*>()))>;
  using pointer = value_type*;
  using reference = value_type&;

  constexpr CustomFutureList() = default;

  void Push(FutureCore& future) { BaseFutureList::Push(future); }
  void Push(reference future) { Push(kGetFutureCore(future)); }

  void PushRequireEmpty(FutureCore& future) {
    BaseFutureList::PushRequireEmpty(future);
  }
  void PushRequireEmpty(reference future) {
    PushRequireEmpty(kGetFutureCore(future));
  }

  bool PushIfEmpty(FutureCore& future) {
    return BaseFutureList::PushIfEmpty(future);
  }
  bool PushIfEmpty(reference future) {
    return PushIfEmpty(kGetFutureCore(future));
  }

  reference front() { return *kGetFutureImpl(&BaseFutureList::front()); }

  pointer PopIfAvailable() {
    FutureCore* future = BaseFutureList::PopIfAvailable();
    return future == nullptr ? nullptr : kGetFutureImpl(future);
  }

  reference Pop() { return *kGetFutureImpl(&BaseFutureList::Pop()); }

  /// Removes the first future from the list that matches the predicate.
  ///
  /// @returns a pointer to the future that was removed or `nullptr` if no
  ///     futures matched `predicate`
  template <typename Predicate>
  pointer Remove(Predicate predicate) {
    auto previous = list().before_begin();
    auto current = list().begin();
    while (current != list().end()) {
      pointer item = kGetFutureImpl(&(*current));
      if (predicate(*item)) {
        list().erase_after(previous);
        return item;
      }
      previous = current;
      ++current;
    }
    return nullptr;
  }

  /// Pops every future, in order, and calls `resolver` with each one.
  template <typename Resolver>
  void ResolveAllWith(Resolver&& resolver) {
    while (!list().empty()) {
      resolver(Pop());
    }
  }

  /// Pops the first future, if there is one, and calls `resolver` with it.
  template <typename Resolver>
  void ResolveOneWith(Resolver&& resolver) {
    if (!list().empty()) {
      resolver(Pop());
    }
  }
};

/// A `CustomFutureList` that uses a pointer to a `FutureCore` member.
///
/// @tparam kMemberPtr pointer to a `FutureCore` member of a custom future
///     class
template <auto kMemberPtr>
using FutureList =
    CustomFutureList<static_cast<typename ::pw::internal::PointerToMemberTraits<
                         decltype(kMemberPtr)>::class_type* (*)(FutureCore*)>(
                         ContainerOf<kMemberPtr, FutureCore>),
                     MemberOf<kMemberPtr>>;

/// @endsubmodule

namespace internal {

// Trait detecting whether a parameter pack is `(std::in_place_t, Fn)` where
// `Fn` is a zero-argument callable returning `Target`.
template <typename Target, typename Enable, typename... Args>
struct IsInPlaceFactoryForImpl : std::false_type {};

template <typename Target, typename First, typename Second>
struct IsInPlaceFactoryForImpl<
    Target,
    std::enable_if_t<
        std::is_same_v<std::remove_cv_t<std::remove_reference_t<First>>,
                       std::in_place_t> &&
        std::is_invocable_v<Second&&>>,
    First,
    Second> : std::is_same<std::invoke_result_t<Second&&>, Target> {};

template <typename Target, typename... Args>
inline constexpr bool kIsInPlaceFactoryFor =
    IsInPlaceFactoryForImpl<Target, void, Args...>::value;

// Tag used by CTAD guides to diagnose non-callable arguments passed to
// `(std::in_place, fn)` constructors.
template <typename Fn>
struct InvalidInPlaceFactory {};

template <typename T>
inline constexpr bool kIsInvalidInPlaceFactory = false;

template <typename Fn>
inline constexpr bool kIsInvalidInPlaceFactory<InvalidInPlaceFactory<Fn>> =
    true;

// Converting wrapper that invokes a zero-argument callable `fn` when implicitly
// converted to `std::invoke_result_t<Fn&&>`.
//
// Passing `InvokeConstruct(fn)` through `std::variant`, `std::tuple`,
// `Maybe<Tuple>`, or `std::optional` constructors relies on GCC and Clang
// eliding the move from the conversion-function prvalue in C++17+ (CWG2327),
// constructing the result directly in the target storage with zero moves.
template <typename Fn>
class InvokeConstruct {
 public:
  using Result = std::invoke_result_t<Fn&&>;

  explicit constexpr InvokeConstruct(Fn&& fn) noexcept
      : fn_(std::forward<Fn>(fn)) {}

  InvokeConstruct(const InvokeConstruct&) = delete;
  InvokeConstruct& operator=(const InvokeConstruct&) = delete;
  InvokeConstruct(InvokeConstruct&&) = delete;
  InvokeConstruct& operator=(InvokeConstruct&&) = delete;

  constexpr operator Result() && noexcept(std::is_nothrow_invocable_v<Fn&&>) {
    return std::forward<Fn>(fn_)();
  }

 private:
  Fn&& fn_;
};

template <typename Fn>
InvokeConstruct(Fn&&) -> InvokeConstruct<Fn>;

// Checks that a non-empty pack of combinator sub-futures are value-stored
// non-cv-qualified `Future` types. Kept at namespace scope so constructor
// SFINAE in `SelectFuture` and `JoinFuture` can evaluate it without
// instantiating the class template body during GCC CTAD.
template <typename... Futures>
inline constexpr bool kAreValidCombinatorFutures =
    sizeof...(Futures) > 0 && (!std::is_reference_v<Futures> && ...) &&
    (!std::is_const_v<Futures> && ...) &&
    (!std::is_volatile_v<Futures> && ...) && (Future<Futures> && ...);

template <typename... Ts>
struct TypeList {};

template <typename FuturesList, typename FnsList, typename Enable = void>
struct AreFactoriesFor : std::false_type {};

template <typename... Futures, typename... Fns>
struct AreFactoriesFor<TypeList<Futures...>,
                       TypeList<Fns...>,
                       std::enable_if_t<sizeof...(Futures) == sizeof...(Fns) &&
                                        sizeof...(Futures) != 0 &&
                                        (std::is_invocable_v<Fns&&> && ...)>>
    : std::conjunction<std::is_same<std::invoke_result_t<Fns&&>, Futures>...> {
};

}  // namespace internal

}  // namespace pw::async2

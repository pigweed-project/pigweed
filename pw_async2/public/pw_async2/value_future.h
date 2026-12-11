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
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/lock_annotations.h"

namespace pw::async2 {
namespace internal {

inline sync::InterruptSpinLock& ValueProviderLock() {
  PW_CONSTINIT static sync::InterruptSpinLock lock;
  return lock;
}

bool PendValueFutureCore(FutureCore& core, Context& cx)
    PW_EXCLUSIVE_LOCKS_REQUIRED(ValueProviderLock());

}  // namespace internal

template <typename T>
class ValueFuture;

template <typename T>
class ValueProvider;
template <typename T>
class BroadcastValueProvider;
template <typename T, typename FutureType = ValueFuture<T>>
class ValueListProvider;

/// @submodule{pw_async2,futures}

/// Alias for a `ValueListProvider` that vends a custom `ValueFuture` subclass.
template <typename DerivedFuture>
using DerivedValueListProvider =
    ValueListProvider<typename DerivedFuture::value_type, DerivedFuture>;

/// A future that waits for a provider to resolve it with a value.
///
/// @warning `ValueFuture` and its providers do not satisfy all of the rules in
/// the pw_async2 contract, and will be replaced. If your API returns a
/// `ValueFuture`, alias it so that the API does not change when its
/// implementation does.
/// See https://pwbug.dev/596046408 for details.
///
/// @code{.cpp}
///   using ReadFuture = pw::async2::ValueFuture<pw::Result<int>>;
///
///   ReadFuture Read();
/// @endcode
///
/// `ValueFuture` and its providers exist to make asynchronous APIs easy to
/// implement. Give the class that implements the API a provider. In the API's
/// functions, return futures from the provider's `Get()` function. When the
/// value is available, call the provider's `Resolve()` function, which you can
/// do from any thread or interrupt handler.
///
/// @example{pw_async2/examples/futures.cc,pw_async2-value-future-button}
///
/// A provider only resolves the futures that exist when you call `Resolve()`.
/// It does not keep the value for futures that you create later.
///
/// A resolved `ValueFuture` no longer refers to its provider and may outlive
/// it. Destroying an unresolved `ValueFuture` removes it from its provider.
template <typename T>
class ValueFuture {
 public:
  using value_type = T;

  constexpr ValueFuture() = default;

  ValueFuture(ValueFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    *this = std::move(other);
  }

  ValueFuture& operator=(ValueFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    MoveFrom(other);
    return *this;
  }

  /// Cancels the future.
  ///
  /// Always call `Cancel()` in the destructor of any class derived from
  /// `ValueFuture` to ensure the future is unlisted before the derived class
  /// members are destroyed.
  void Cancel() PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::optional<T> discarded;
    {
      std::lock_guard lock(internal::ValueProviderLock());
      core_.Reset();
      discarded.swap(value_);
    }
    // `discarded` is destroyed here, outside the lock: its destructor may use
    // value providers (and thus the lock) itself.
  }

  ~ValueFuture() PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) { Cancel(); }

  /// Creates a `ValueFuture` that is already resolved by constructing its
  /// value in-place.
  template <typename... Args>
  static ValueFuture Resolved(Args&&... args) {
    return ValueFuture(std::in_place, std::forward<Args>(args)...);
  }

  Poll<T> Pend(Context& cx) {
    // ValueFuture uses a global lock so that futures don't have to access their
    // provider to get a lock after they're completed. This ensures the
    // ValueFuture never needs to access the provider.
    //
    // With some care (and complexity), the lock could be moved to the provider.
    // A global lock is simpler and more efficient in practice.
    std::lock_guard lock(internal::ValueProviderLock());
    if (internal::PendValueFutureCore(core_, cx)) {
      return Pending();
    }
    return Ready(std::move(*value_));
  }

  [[nodiscard]] bool is_pendable() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return core_.is_pendable();
  }

  [[nodiscard]] bool is_complete() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return core_.is_complete();
  }

 protected:
  /// Moves the base `ValueFuture` from `other` while holding the provider lock.
  ///
  /// Use this overload when moving a `ValueFuture` or a derived future that has
  /// no additional state accessed by the provider. If the derived class has
  /// member variables that may be inspected by the provider (e.g., via
  /// `ResolveIf` or `ResolveFirstMatching`), use `MoveFrom(other,
  /// move_members)` instead so that those members are moved atomically under
  /// the same lock acquisition.
  void MoveFrom(ValueFuture& other)
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::optional<T> discarded;  // Destroyed after the lock is released.
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      MoveBaseFrom(other, discarded);
    }
  }

  /// Moves the base `ValueFuture` from `other` and invokes `move_members` while
  /// holding the provider lock.
  ///
  /// Always call `MoveFrom` in the move constructor and move assignment
  /// operator of any class derived from `ValueFuture` to ensure derived class
  /// members are initialized before a concurrent provider operation can access
  /// the moved-to future.
  template <typename Fn>
  void MoveFrom(ValueFuture& other, Fn&& move_members)
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::optional<T> discarded;  // Destroyed after the lock is released.
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      MoveBaseFrom(other, discarded);
      move_members();
    }
  }

 private:
  friend class ValueProvider<T>;
  friend class BroadcastValueProvider<T>;
  template <typename DerivedFuture>
  friend class DerivedValueProvider;
  template <typename U, typename FutureType>
  friend class ValueListProvider;

  template <typename... Args>
  explicit ValueFuture(std::in_place_t, Args&&... args)
      : core_(FutureState::kReadyForCompletion),
        value_(std::in_place, std::forward<Args>(args)...) {}

  ValueFuture(FutureState::Pending) : core_(FutureState::kPending) {}

  // Moves `other` into this future. This future's previous value, if any, is
  // moved into `discarded` so the caller can destroy it after releasing the
  // lock.
  void MoveBaseFrom(ValueFuture& other, std::optional<T>& discarded)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::ValueProviderLock()) {
    core_ = std::move(other.core_);
    discarded.swap(value_);
    value_.swap(other.value_);
  }

  template <typename... Args>
  void ResolveLocked(Args&&... args)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::ValueProviderLock()) {
    // SAFETY: This is only called from FutureList with the lock held.
    PW_DASSERT(!value_.has_value());
    value_.emplace(std::forward<Args>(args)...);
    core_.WakeAndMarkReady();
  }

  FutureCore core_ PW_GUARDED_BY(internal::ValueProviderLock());
  std::optional<T> value_ PW_GUARDED_BY(internal::ValueProviderLock());
};

/// Specialization for a future that does not return any value, just a
/// completion signal.
template <>
class ValueFuture<void> {
 public:
  using value_type = void;

  constexpr ValueFuture() = default;

  ValueFuture(ValueFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    *this = std::move(other);
  }

  ValueFuture& operator=(ValueFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    MoveFrom(other);
    return *this;
  }

  /// Cancels the future.
  ///
  /// Always call `Cancel()` in the destructor of any class derived from
  /// `ValueFuture` to ensure the future is unlisted before the derived class
  /// members are destroyed.
  void Cancel() PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::lock_guard lock(internal::ValueProviderLock());
    core_.Reset();
  }

  ~ValueFuture() PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) { Cancel(); }

  Poll<> Pend(Context& cx) {
    std::lock_guard lock(internal::ValueProviderLock());
    if (internal::PendValueFutureCore(core_, cx)) {
      return Pending();
    }
    return Ready();
  }

  [[nodiscard]] bool is_pendable() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return core_.is_pendable();
  }

  [[nodiscard]] bool is_complete() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return core_.is_complete();
  }

  /// Creates a `ValueFuture<void>` that is already resolved.
  static ValueFuture Resolved() {
    return ValueFuture(FutureState::kReadyForCompletion);
  }

 protected:
  /// Moves the base `ValueFuture` from `other` while holding the provider lock.
  ///
  /// Use this overload when moving a `ValueFuture` or a derived future that has
  /// no additional state accessed by the provider. If the derived class has
  /// member variables that may be inspected by the provider (e.g., via
  /// `ResolveIf` or `ResolveFirstMatching`), use `MoveFrom(other,
  /// move_members)` instead so that those members are moved atomically under
  /// the same lock acquisition.
  void MoveFrom(ValueFuture& other)
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      MoveBaseFrom(other);
    }
  }

  /// Moves the base `ValueFuture` from `other` and invokes `move_members` while
  /// holding the provider lock.
  ///
  /// Always call `MoveFrom` in the move constructor and move assignment
  /// operator of any class derived from `ValueFuture` to ensure derived class
  /// members are initialized before a concurrent provider operation can access
  /// the moved-to future.
  template <typename Fn>
  void MoveFrom(ValueFuture& other, Fn&& move_members)
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      MoveBaseFrom(other);
      move_members();
    }
  }

 private:
  friend class ValueProvider<void>;
  friend class BroadcastValueProvider<void>;
  template <typename DerivedFuture>
  friend class DerivedValueProvider;
  template <typename U, typename FutureType>
  friend class ValueListProvider;

  explicit ValueFuture(FutureState::ReadyForCompletion)
      : core_(FutureState::kReadyForCompletion) {}

  explicit ValueFuture(FutureState::Pending) : core_(FutureState::kPending) {}

  void MoveBaseFrom(ValueFuture& other)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::ValueProviderLock()) {
    core_ = std::move(other.core_);
  }

  FutureCore core_ PW_GUARDED_BY(internal::ValueProviderLock());
};

/// A `ValueFuture` that does not return any value, just a completion signal.
using VoidFuture = ValueFuture<void>;

/// A `ValueFuture` that wraps a `std::optional`.
template <typename T>
using OptionalValueFuture = ValueFuture<std::optional<T>>;

/// A one-to-many provider for a single value.
///
/// A `BroadcastValueProvider` can vend multiple `ValueFuture` objects. When the
/// provider is resolved, all futures vended by it are completed with the same
/// value.
///
/// This provider is multi-shot: after `Resolve` is called, new futures can
/// be retrieved with `Get` to wait for the next `Resolve` event.
///
/// A `BroadcastValueProvider` must not have any pending futures when it is
/// destroyed or move-assigned to. Otherwise, it crashes. Resolve or destroy
/// the futures first. `OptionalBroadcastValueProvider`, in contrast, cancels
/// its pending futures when it is destroyed.
///
/// @tparam T The type of value to provide.
template <typename T>
class BroadcastValueProvider {
 public:
  constexpr BroadcastValueProvider() = default;

  BroadcastValueProvider(BroadcastValueProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::lock_guard lock(internal::ValueProviderLock());
    list_ = std::move(other.list_);
  }

  BroadcastValueProvider& operator=(BroadcastValueProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      PW_ASSERT(list_.empty());  // ensure any futures were resolved
      list_ = std::move(other.list_);
    }
    return *this;
  }

  BroadcastValueProvider(const BroadcastValueProvider&) = delete;
  BroadcastValueProvider& operator=(const BroadcastValueProvider&) = delete;

  ~BroadcastValueProvider() { PW_ASSERT(list_.empty()); }

  /// Returns a `ValueFuture` that will be completed when `Resolve` is called.
  ///
  /// Multiple futures can be retrieved and will pend concurrently.
  ValueFuture<T> Get() {
    ValueFuture<T> future(FutureState::kPending);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      list_.Push(future.core_);
    }
    return future;
  }

  /// Resolves every pending `ValueFuture` with a copy of the provided value.
  /// Does nothing if there are no pending futures. The value is not saved for
  /// futures created later.
  template <typename U = T, std::enable_if_t<!std::is_void_v<U>, int> = 0>
  void Resolve(const U& value) {
    std::lock_guard lock(internal::ValueProviderLock());
    list_.ResolveAllWith(
        [&](ValueFuture<T>& future)
            PW_NO_LOCK_SAFETY_ANALYSIS { future.ResolveLocked(value); });
  }

  /// Resolves every pending `ValueFuture`. Does nothing if there are no
  /// pending futures.
  template <typename U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
  void Resolve() {
    std::lock_guard lock(internal::ValueProviderLock());
    list_.ResolveAll();
  }

 private:
  FutureList<&ValueFuture<T>::core_> list_
      PW_GUARDED_BY(internal::ValueProviderLock());
};

/// A one-to-one provider for a single value.
///
/// A `ValueProvider` can only vend one `ValueFuture` at a time.
///
/// This provider is multi-shot: after `Resolve` is called, a new future can
/// be retrieved with `Get` to wait for the next `Resolve` event.
///
/// A `ValueProvider` must not have a pending future when it is destroyed or
/// move-assigned to. Otherwise, it crashes. Resolve or destroy the future
/// first. `OptionalValueProvider`, in contrast, cancels its pending future
/// when it is destroyed.
///
/// @tparam T The type of value to provide.
template <typename T>
class ValueProvider {
 public:
  constexpr ValueProvider() = default;

  ValueProvider(ValueProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::lock_guard lock(internal::ValueProviderLock());
    list_ = std::move(other.list_);
  }

  ValueProvider& operator=(ValueProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      PW_ASSERT(list_.empty());  // ensure any futures were resolved
      list_ = std::move(other.list_);
    }
    return *this;
  }

  ValueProvider(const ValueProvider&) = delete;
  ValueProvider& operator=(const ValueProvider&) = delete;

  ~ValueProvider() { PW_ASSERT(list_.empty()); }

  /// Returns a `ValueFuture` that will be completed when `Resolve` is called.
  ///
  /// If a future has already been vended and is still pending, this crashes.
  ValueFuture<T> Get() {
    ValueFuture<T> future(FutureState::kPending);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      list_.PushRequireEmpty(future.core_);
    }
    return future;
  }

  /// Returns a `ValueFuture` that will be completed when `Resolve` is called.
  ///
  /// If a future has already been vended and is still pending, this will
  /// return `std::nullopt`.
  std::optional<ValueFuture<T>> TryGet() {
    ValueFuture<T> future(FutureState::kPending);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      if (!list_.PushIfEmpty(future.core_)) {
        return std::nullopt;
      }
    }
    return future;
  }

  /// Returns `true` if the provider stores a pending future.
  bool has_future() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return !list_.empty();
  }

  /// Resolves the pending `ValueFuture`, if any, by constructing its value
  /// in-place. Does nothing if there is no pending future. The value is not
  /// saved for a future created later.
  template <typename... Args,
            typename U = T,
            std::enable_if_t<!std::is_void_v<U>, int> = 0>
  void Resolve(Args&&... args) {
    std::lock_guard lock(internal::ValueProviderLock());
    if (ValueFuture<T>* future = list_.PopIfAvailable(); future != nullptr) {
      future->ResolveLocked(std::forward<Args>(args)...);
    };
  }

  /// Resolves the pending `ValueFuture`. Does nothing if there is no pending
  /// future.
  template <typename U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
  void Resolve() {
    std::lock_guard lock(internal::ValueProviderLock());
    list_.ResolveOneIfAvailable();
  }

 protected:
  FutureList<&ValueFuture<T>::core_> list_
      PW_GUARDED_BY(internal::ValueProviderLock());
};

/// A generic provider that vends user-defined derived futures.
///
/// `DerivedValueProvider` allows attaching custom parameters to requests by
/// using a class derived from `ValueFuture`. This enables the provider to
/// inspect the parameters (e.g., requested size) and conditionally fulfill
/// requests via `ResolveIf`.
///
/// Like `ValueProvider`, a `DerivedValueProvider` vends one future at a time.
/// `Get()` crashes if a future is already pending, and the provider crashes
/// if a future is still pending when it is destroyed.
///
/// A derived future must call `Cancel()` in its destructor and `MoveFrom()`
/// in its move constructor and move assignment operator.
///
/// @tparam DerivedFuture The user-defined future type. It must inherit from
///                       `ValueFuture<T>` and provide a constructor that
///                       accepts `ValueFuture<T>&&` as its first argument.
template <typename DerivedFuture>
class DerivedValueProvider final
    : private ValueProvider<typename DerivedFuture::value_type> {
  using T = typename DerivedFuture::value_type;

  static_assert(std::is_base_of_v<ValueFuture<T>, DerivedFuture>,
                "DerivedFuture must derive from ValueFuture");

 public:
  constexpr DerivedValueProvider() = default;

  using ValueProvider<T>::has_future;
  using ValueProvider<T>::Resolve;

  /// Vends a derived future.
  template <typename... Args>
  DerivedFuture Get(Args&&... args) {
    DerivedFuture future(ValueFuture<T>(FutureState::kPending),
                         std::forward<Args>(args)...);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      this->list_.PushRequireEmpty(future.core_);
    }
    return future;
  }

  /// Vends a derived future if none is currently pending.
  template <typename... Args>
  std::optional<DerivedFuture> TryGet(Args&&... args) {
    DerivedFuture future(ValueFuture<T>(FutureState::kPending),
                         std::forward<Args>(args)...);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      if (!this->list_.PushIfEmpty(future.core_)) {
        return std::nullopt;
      }
    }
    return future;
  }

  /// Atomically inspects the derived future and resolves it if the callback
  /// returns a value indicating fulfillment.
  ///
  /// The callback receives a reference to the `DerivedFuture` and should
  /// return a value indicating whether the request can be fulfilled:
  ///
  /// - For non-void futures (producing `T`), the callback should return
  ///   `std::optional<T>`. Returning `std::nullopt` leaves the future pending.
  /// - For void futures, the callback should return `bool`. Returning `false`
  ///   leaves the future pending.
  ///
  /// @warning `callback` runs while a global interrupt spin lock is held. It
  /// must not block, and it must not call any function of a `ValueProvider`, a
  /// `ValueFuture`, or a `Notification`, because they take the same lock.
  ///
  /// @param callback A callable (lambda, function pointer, etc.) invoked with
  ///                 a reference to the `DerivedFuture`.
  /// @returns `true` if the future was resolved, `false` otherwise.
  template <typename F>
  bool ResolveIf(F&& callback) {
    std::lock_guard lock(internal::ValueProviderLock());
    if (this->list_.empty()) {
      return false;
    }

    DerivedFuture& derived_future =
        static_cast<DerivedFuture&>(this->list_.front());

    if constexpr (std::is_void_v<T>) {
      if (callback(derived_future)) {
        this->list_.Pop();
        derived_future.core_.WakeAndMarkReady();
        return true;
      }
    } else {
      auto value_to_resolve = callback(derived_future);
      if (value_to_resolve.has_value()) {
        this->list_.Pop();
        derived_future.ResolveLocked(std::move(*value_to_resolve));
        return true;
      }
    }

    return false;
  }
};

/// A `ValueProvider` that may or may not produce a value.
///
/// Adds a `Cancel()` function that resolves the pending future with
/// `std::nullopt`. The provider also cancels its pending future when it is
/// destroyed.
template <typename T>
class OptionalValueProvider {
 public:
  OptionalValueProvider() = default;

  OptionalValueProvider(OptionalValueProvider&&) = default;
  OptionalValueProvider& operator=(OptionalValueProvider&& other) {
    Cancel();
    provider_ = std::move(other.provider_);
    return *this;
  }

  OptionalValueProvider(const OptionalValueProvider&) = delete;
  OptionalValueProvider& operator=(const OptionalValueProvider&) = delete;

  ~OptionalValueProvider() { Cancel(); }

  /// Returns a `ValueFuture` that will be completed when `Resolve` or `Cancel`
  /// is called.
  OptionalValueFuture<T> Get() { return provider_.Get(); }

  /// Returns a `ValueFuture` that will be completed when `Resolve` or `Cancel`
  /// is called.
  ///
  /// If a future has already been vended and is still pending, this will
  /// return `std::nullopt`.
  std::optional<OptionalValueFuture<T>> TryGet() { return provider_.TryGet(); }

  /// Resolves the pending `ValueFuture` by constructing it in-place.
  template <typename... Args>
  void Resolve(Args&&... args) {
    provider_.Resolve(std::in_place, std::forward<Args>(args)...);
  }

  /// Resolves the pending `ValueFuture` with `std::nullopt`.
  void Cancel() { provider_.Resolve(std::nullopt); }

  /// Returns `true` if the provider stores a pending future.
  bool has_future() const { return provider_.has_future(); }

 private:
  ValueProvider<std::optional<T>> provider_;
};

/// A `BroadcastValueProvider` that may or may not produce a value.
///
/// Adds a `Cancel()` function that resolves all pending futures with
/// `std::nullopt`. The provider also cancels its pending futures when it is
/// destroyed.
template <typename T>
class OptionalBroadcastValueProvider {
 public:
  OptionalBroadcastValueProvider() = default;

  OptionalBroadcastValueProvider(OptionalBroadcastValueProvider&&) = default;
  OptionalBroadcastValueProvider& operator=(
      OptionalBroadcastValueProvider&& other) {
    Cancel();
    provider_ = std::move(other.provider_);
    return *this;
  }

  OptionalBroadcastValueProvider(const OptionalBroadcastValueProvider&) =
      delete;
  OptionalBroadcastValueProvider& operator=(
      const OptionalBroadcastValueProvider&) = delete;

  ~OptionalBroadcastValueProvider() { Cancel(); }

  /// Returns a `ValueFuture` that will be completed when `Resolve` or `Cancel`
  /// is called.
  OptionalValueFuture<T> Get() { return provider_.Get(); }

  /// Resolves all pending `ValueFuture`s with the provided value.
  void Resolve(const T& value) { provider_.Resolve(value); }

  /// Resolves all pending `ValueFuture`s with `std::nullopt`.
  void Cancel() { provider_.Resolve(std::nullopt); }

 private:
  BroadcastValueProvider<std::optional<T>> provider_;
};

/// A general purpose, multi-consumer provider that manages a list of pending
/// futures.
///
/// `ValueListProvider` allows multiple distinct tasks (potentially running on
/// different dispatchers) to register futures in a list. The provider owner
/// can inspect, conditionally resolve, or bulk-abort pending futures from
/// anywhere in the list.
///
/// A `ValueListProvider` must not have any pending futures when it is
/// destroyed or move-assigned to. Otherwise, it crashes. Resolve or destroy
/// the futures first.
///
/// @warning The callbacks passed to `ResolveFirstMatching`,
/// `ResolveAllMatching`, and `ResolveAll` run while a global interrupt spin
/// lock is held. They must not block, and they must not call any function of
/// a `ValueProvider`, a `ValueFuture`, or a `Notification`, because they take
/// the same lock.
///
/// @tparam T The type of value provided by the futures.
/// @tparam FutureType The type of future vended, defaulting to
/// `ValueFuture<T>`. A custom future type must inherit from `ValueFuture<T>`
/// and provide a constructor that accepts `ValueFuture<T>&&` as its first
/// argument.
template <typename T, typename FutureType>
class ValueListProvider {
 public:
  constexpr ValueListProvider() = default;

  ValueListProvider(ValueListProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    std::lock_guard lock(internal::ValueProviderLock());
    list_ = std::move(other.list_);
  }

  ValueListProvider& operator=(ValueListProvider&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::ValueProviderLock()) {
    if (this != &other) {
      std::lock_guard lock(internal::ValueProviderLock());
      PW_ASSERT(list_.empty());  // ensure any futures were resolved
      list_ = std::move(other.list_);
    }
    return *this;
  }

  ValueListProvider(const ValueListProvider&) = delete;
  ValueListProvider& operator=(const ValueListProvider&) = delete;

  ~ValueListProvider() { PW_ASSERT(list_.empty()); }

  /// Vends a future and automatically registers it in the pending list.
  template <typename... Args>
  FutureType Get(Args&&... args) {
    FutureType future(ValueFuture<T>(FutureState::kPending),
                      std::forward<Args>(args)...);
    {
      std::lock_guard lock(internal::ValueProviderLock());
      list_.Push(future.core_);
    }
    return future;
  }

  /// Returns `true` if the list contains no pending futures.
  bool empty() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return list_.empty();
  }

  /// Returns the number of pending futures.
  size_t size() const {
    std::lock_guard lock(internal::ValueProviderLock());
    return list_.size();
  }

  /// Resolves the first (oldest) pending future in the list. Does nothing if
  /// the list is empty.
  template <typename... Args,
            typename U = T,
            std::enable_if_t<!std::is_void_v<U>, int> = 0>
  void ResolveFirst(Args&&... args) {
    std::lock_guard lock(internal::ValueProviderLock());
    if (ValueFuture<T>* future = list_.PopIfAvailable(); future != nullptr) {
      future->ResolveLocked(std::forward<Args>(args)...);
    }
  }

  /// Resolves the first (oldest) pending future in the list. Does nothing if
  /// the list is empty.
  template <typename U = T, std::enable_if_t<std::is_void_v<U>, int> = 0>
  void ResolveFirst() {
    std::lock_guard lock(internal::ValueProviderLock());
    list_.ResolveOneIfAvailable();
  }

  /// Iterates through the list and resolves the FIRST future where the callback
  /// returns a value (or true for void).
  ///
  /// @returns `true` if a future was resolved and removed, `false` otherwise.
  template <typename F>
  bool ResolveFirstMatching(F&& callback) {
    std::lock_guard lock(internal::ValueProviderLock());
    auto previous = list_.before_begin();
    auto current = list_.begin();
    while (current != list_.end()) {
      ValueFuture<T>* base_future =
          pw::ContainerOf<&ValueFuture<T>::core_>(&(*current));
      FutureType& future = static_cast<FutureType&>(*base_future);

      if constexpr (std::is_void_v<T>) {
        if (callback(future)) {
          list_.erase_after(previous);
          future.core_.WakeAndMarkReady();
          return true;
        }
      } else {
        auto value_to_resolve = callback(future);
        if (value_to_resolve.has_value()) {
          list_.erase_after(previous);
          future.ResolveLocked(std::move(*value_to_resolve));
          return true;
        }
      }
      previous = current;
      ++current;
    }
    return false;
  }

  /// Iterates through the list and resolves ALL futures where the callback
  /// returns a value (or true for void).
  ///
  /// @returns The number of futures resolved and removed.
  template <typename F>
  size_t ResolveAllMatching(F&& callback) {
    std::lock_guard lock(internal::ValueProviderLock());
    size_t count = 0;
    auto previous = list_.before_begin();
    auto current = list_.begin();
    while (current != list_.end()) {
      ValueFuture<T>* base_future =
          pw::ContainerOf<&ValueFuture<T>::core_>(&(*current));
      FutureType& future = static_cast<FutureType&>(*base_future);

      if constexpr (std::is_void_v<T>) {
        if (callback(future)) {
          auto next = current;
          ++next;
          list_.erase_after(previous);
          future.core_.WakeAndMarkReady();
          count++;
          current = next;
          continue;
        }
      } else {
        auto value_to_resolve = callback(future);
        if (value_to_resolve.has_value()) {
          auto next = current;
          ++next;
          list_.erase_after(previous);
          future.ResolveLocked(std::move(*value_to_resolve));
          count++;
          current = next;
          continue;
        }
      }
      previous = current;
      ++current;
    }
    return count;
  }

  /// Bulk-resolves all pending futures in the list. Calls `callback` with each
  /// future and resolves the future with the value that it returns. If `T` is
  /// `void`, the return value is ignored.
  template <typename F>
  void ResolveAll(F&& callback) {
    std::lock_guard lock(internal::ValueProviderLock());
    while (!list_.empty()) {
      ValueFuture<T>& base_future = list_.Pop();
      FutureType& future = static_cast<FutureType&>(base_future);
      if constexpr (std::is_void_v<T>) {
        callback(future);
        future.core_.WakeAndMarkReady();
      } else {
        future.ResolveLocked(callback(future));
      }
    }
  }

 private:
  FutureList<&ValueFuture<T>::core_> list_
      PW_GUARDED_BY(internal::ValueProviderLock());
};

/// @endsubmodule

}  // namespace pw::async2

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

#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_async2/waker.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/lock_annotations.h"

namespace pw::async2 {

template <typename T>
class InlineOneshotSender;

template <typename T>
class InlineOneshotReceiver;

template <typename T>
class InlineOneshotReceiveFuture;

template <typename T>
std::pair<InlineOneshotSender<T>, InlineOneshotReceiver<T>>
CreateInlineOneshot();

namespace internal {

// Global spinlock for inline oneshots so the receiver (or receive future) can
// be freely moved or destroyed while the sender lives on another thread or
// ISR. Lock order is always `inline_oneshot_lock()` ->
// `pw::async2::internal::lock()`.
sync::InterruptSpinLock& inline_oneshot_lock();

// Out-of-line helper so `PW_ASYNC_STORE_WAKER` tokenizes in a single
// non-templated function instead of per-`T` template instantiations.
void StoreInlineOneshotWaker(Context& cx, Waker& waker)
    PW_EXCLUSIVE_LOCKS_REQUIRED(inline_oneshot_lock());

template <typename T>
struct is_inline_oneshot_handle : std::false_type {};

template <typename T>
struct is_inline_oneshot_handle<InlineOneshotSender<T>> : std::true_type {};

template <typename T>
struct is_inline_oneshot_handle<InlineOneshotReceiver<T>> : std::true_type {};

template <typename T>
struct is_inline_oneshot_handle<InlineOneshotReceiveFuture<T>>
    : std::true_type {};

template <typename T>
inline constexpr bool is_inline_oneshot_handle_v =
    is_inline_oneshot_handle<std::remove_cv_t<T>>::value;

// Shared inline receiver-side storage owned by either
// `InlineOneshotReceiver<T>` or `InlineOneshotReceiveFuture<T>`. Keeping this
// uniform lets `InlineOneshotSender<T>` target the storage without caring
// whether `Receive()` has transferred ownership into a future yet.
template <typename T>
class InlineOneshotStorage {
 public:
  InlineOneshotStorage(const InlineOneshotStorage&) = delete;
  InlineOneshotStorage& operator=(const InlineOneshotStorage&) = delete;
  InlineOneshotStorage(InlineOneshotStorage&&) = delete;
  InlineOneshotStorage& operator=(InlineOneshotStorage&&) = delete;

 private:
  static_assert(!std::is_reference_v<T>,
                "InlineOneshot<T> does not support reference types");
  static_assert(!is_inline_oneshot_handle_v<T>,
                "InlineOneshot<T> cannot hold an InlineOneshot handle "
                "(would deadlock on inline_oneshot_lock())");

  friend class InlineOneshotSender<T>;
  friend class InlineOneshotReceiver<T>;
  friend class InlineOneshotReceiveFuture<T>;

  constexpr InlineOneshotStorage() = default;
  ~InlineOneshotStorage() = default;

  [[nodiscard]] bool is_open() const PW_LOCKS_EXCLUDED(inline_oneshot_lock()) {
    if (!is_active_) {
      return false;
    }
    std::lock_guard lock(inline_oneshot_lock());
    return sender_ != nullptr || value_.has_value();
  }

  void Close() PW_LOCKS_EXCLUDED(inline_oneshot_lock());
  void MoveFrom(InlineOneshotStorage& other) noexcept
      PW_LOCKS_EXCLUDED(inline_oneshot_lock());

  InlineOneshotSender<T>* sender_ PW_GUARDED_BY(inline_oneshot_lock()) =
      nullptr;
  Waker waker_ PW_GUARDED_BY(inline_oneshot_lock());
  // Written only by the sender under `inline_oneshot_lock()` before clearing
  // `sender_`; moved or destroyed outside the lock only by the owning
  // receiver/future once `sender_ == nullptr`.
  std::optional<T> value_;
  // Owner-thread fast-path flag: `true` while this storage may still hold a
  // live sender link, waker, or unconsumed payload; `false` when empty,
  // moved-from, consumed, or closed so no-op moves/destructors skip the lock.
  bool is_active_ = false;
};

}  // namespace internal

/// @submodule{pw_async2,channels}

/// Sending half of an inline oneshot channel backed directly by its paired
/// `InlineOneshotReceiver<T>` or `InlineOneshotReceiveFuture<T>` (no external
/// storage and no dynamic allocation).
///
/// The sender and its paired receiver/future may be used concurrently from
/// different threads or from an ISR (`Send()`, `Emplace()`, `Close()`, and
/// `is_open()` synchronize via an internal `InterruptSpinLock`). A single
/// `InlineOneshotSender` instance itself is not safe for concurrent access from
/// multiple threads without external synchronization.
template <typename T>
class InlineOneshotSender final {
 public:
  static_assert(!std::is_reference_v<T>,
                "InlineOneshot<T> does not support reference types");
  static_assert(!internal::is_inline_oneshot_handle_v<T>,
                "InlineOneshot<T> cannot hold an InlineOneshot handle "
                "(would deadlock on inline_oneshot_lock())");

  /// Constructs a disconnected (empty) sender.
  constexpr InlineOneshotSender() = default;

  InlineOneshotSender(const InlineOneshotSender&) = delete;
  InlineOneshotSender& operator=(const InlineOneshotSender&) = delete;

  /// Transfers ownership of the sender half.
  InlineOneshotSender(InlineOneshotSender&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    MoveFrom(other);
  }

  /// Closes this sender (if open) and transfers ownership from `other`.
  InlineOneshotSender& operator=(InlineOneshotSender&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (this != &other) {
      Close();
      MoveFrom(other);
    }
    return *this;
  }

  /// Closes the sender if it has not already sent or been closed.
  ~InlineOneshotSender() PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    Close();
  }

  /// @returns `true` if this sender has not been used or closed and the paired
  ///     receiver (or receive future) is still open.
  [[nodiscard]] bool is_open() const
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (!is_active_) {
      return false;
    }
    std::lock_guard lock(internal::inline_oneshot_lock());
    return storage_ != nullptr;
  }

  /// Closes the sender without sending a value, waking any waiting receive
  /// future to complete with `std::nullopt`.
  ///
  /// Safe to call from any thread or ISR context.
  void Close() PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (!is_active_) {
      return;
    }
    std::lock_guard lock(internal::inline_oneshot_lock());
    internal::InlineOneshotStorage<T>* storage =
        std::exchange(storage_, nullptr);
    is_active_ = false;
    if (storage != nullptr) {
      storage->sender_ = nullptr;
      storage->waker_.Wake();
    }
  }

  /// Sends a value and consumes this sender.
  ///
  /// Safe to call from any thread or ISR context, provided `T`'s
  /// constructor/move-constructor is fast, non-blocking, ISR-safe, and does not
  /// acquire locks or interact with any `InlineOneshot` handles (it executes
  /// while holding an internal `InterruptSpinLock`).
  ///
  /// @param[in] value The value to construct into the receiver's storage. Not
  ///     consumed if this call returns `false`.
  ///
  /// @returns `true` if the value was delivered to an open receiver or receive
  ///     future; `false` if this sender was already used/closed or the receiver
  ///     was already closed.
  template <typename U = T,
            std::enable_if_t<std::is_convertible_v<U&&, T>, int> = 0>
  bool Send(U&& value) PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    return Emplace(std::forward<U>(value));
  }

  /// Constructs a value in-place into the receiver's storage and consumes this
  /// sender.
  ///
  /// Safe to call from any thread or ISR context, provided `T(args...)` is
  /// fast, non-blocking, ISR-safe, and does not acquire locks or interact with
  /// any `InlineOneshot` handles (it executes while holding an internal
  /// `InterruptSpinLock`).
  ///
  /// @param[in] args Arguments forwarded to `T`'s constructor. Not consumed if
  ///     this call returns `false`.
  ///
  /// @returns `true` if the value was constructed into an open receiver or
  ///     receive future; `false` if this sender was already used/closed or the
  ///     receiver was already closed.
  template <typename... Args,
            std::enable_if_t<std::is_constructible_v<T, Args&&...>, int> = 0>
  bool Emplace(Args&&... args)
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (!is_active_) {
      return false;
    }
    std::lock_guard lock(internal::inline_oneshot_lock());
    internal::InlineOneshotStorage<T>* storage =
        std::exchange(storage_, nullptr);
    is_active_ = false;
    if (storage == nullptr) {
      return false;
    }
    storage->sender_ = nullptr;
    storage->value_.emplace(std::forward<Args>(args)...);
    storage->waker_.Wake();
    return true;
  }

 private:
  friend class internal::InlineOneshotStorage<T>;
  friend class InlineOneshotReceiver<T>;

  void MoveFrom(InlineOneshotSender& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (!other.is_active_) {
      return;
    }
    std::lock_guard lock(internal::inline_oneshot_lock());
    internal::InlineOneshotStorage<T>* storage =
        std::exchange(other.storage_, nullptr);
    other.is_active_ = false;
    if (storage != nullptr) {
      storage_ = storage;
      is_active_ = true;
      storage->sender_ = this;
    } else {
      storage_ = nullptr;
      is_active_ = false;
    }
  }

  internal::InlineOneshotStorage<T>* storage_
      PW_GUARDED_BY(internal::inline_oneshot_lock()) = nullptr;
  // Owner-thread fast-path flag: `true` while this sender may still hold a
  // link to receiver storage; `false` when empty, moved-from, sent, or closed
  // so no-op moves/destructors skip the lock.
  bool is_active_ = false;
};

/// Standalone `Future` returned by `InlineOneshotReceiver<T>::Receive()`.
///
/// Owns the inline payload storage transferred from `InlineOneshotReceiver<T>`
/// so it may freely outlive both the receiver and the sender, and be moved or
/// returned by value from async factory functions. Dropping it before
/// completion synchronously cancels the oneshot and disconnects the paired
/// `InlineOneshotSender<T>`.
///
/// Like all `pw_async2` futures, `Pend()` must only be called from a single
/// dispatcher thread.
template <typename T>
class [[nodiscard]] InlineOneshotReceiveFuture final {
 public:
  /// Resolves to the sent `T`, or `std::nullopt` if the sender closed without
  /// sending.
  using value_type = std::optional<T>;

  /// Constructs an empty (non-pendable) future.
  constexpr InlineOneshotReceiveFuture() = default;

  InlineOneshotReceiveFuture(const InlineOneshotReceiveFuture&) = delete;
  InlineOneshotReceiveFuture& operator=(const InlineOneshotReceiveFuture&) =
      delete;

  /// Transfers ownership of the future, including any stored waker and inline
  /// storage.
  InlineOneshotReceiveFuture(InlineOneshotReceiveFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock())
      : future_state_(std::move(other.future_state_)) {
    storage_.MoveFrom(other.storage_);
  }

  /// Cancels this future (if active) and transfers ownership from `other`.
  InlineOneshotReceiveFuture& operator=(
      InlineOneshotReceiveFuture&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (this != &other) {
      storage_.Close();
      storage_.MoveFrom(other.storage_);
      future_state_ = std::move(other.future_state_);
    }
    return *this;
  }

  /// Cancels the oneshot synchronously if this future has not completed.
  ~InlineOneshotReceiveFuture()
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    storage_.Close();
  }

  /// @copydoc FutureState::is_pendable
  [[nodiscard]] bool is_pendable() const { return future_state_.is_pendable(); }

  /// @copydoc FutureState::is_complete
  [[nodiscard]] bool is_complete() const { return future_state_.is_complete(); }

  /// Polls for the sent value or sender closure.
  ///
  /// @pre `is_pendable()` must be `true`. Asserted via `PW_ASSERT`.
  ///
  /// @param[in] cx Execution context used to register a waker if pending.
  ///
  /// @returns `Ready(value)` if the sender sent a value, `Ready(std::nullopt)`
  ///     if the sender closed without sending, or `Pending()` if the sender is
  ///     still open.
  Poll<std::optional<T>> Pend(Context& cx)
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    PW_ASSERT(future_state_.is_pendable());
    if (!storage_.is_active_) {
      future_state_.MarkComplete();
      return Poll<std::optional<T>>(std::in_place, std::nullopt);
    }

    bool has_value = false;
    {
      std::lock_guard lock(internal::inline_oneshot_lock());
      if (storage_.sender_ != nullptr) {
        internal::StoreInlineOneshotWaker(cx, storage_.waker_);
        return Pending();
      }
      has_value = storage_.value_.has_value();
      storage_.is_active_ = false;
      storage_.waker_.Clear();
      future_state_.MarkComplete();
    }

    if (!has_value) {
      return Poll<std::optional<T>>(std::in_place, std::nullopt);
    }
    // Sender has detached, so moving and destroying `T` outside the spinlock
    // is race-free.
    Poll<std::optional<T>> result(
        std::in_place, std::in_place, std::move(*storage_.value_));
    storage_.value_.reset();
    return result;
  }

 private:
  friend class InlineOneshotReceiver<T>;

  explicit InlineOneshotReceiveFuture(internal::InlineOneshotStorage<T>& source)
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock())
      : future_state_(FutureState::kPending) {
    storage_.MoveFrom(source);
  }

  internal::InlineOneshotStorage<T> storage_;
  FutureState future_state_;
};

static_assert(Future<InlineOneshotReceiveFuture<int>>);

/// Receiving half of an inline oneshot channel for a value of type `T`.
///
/// Call `Receive()` to consume this receiver into a standalone
/// `InlineOneshotReceiveFuture<T>`, or `TryReceive()` to check synchronously.
///
/// Synchronized against concurrent operations on its paired
/// `InlineOneshotSender<T>` from other threads or ISRs. A single
/// `InlineOneshotReceiver` instance itself is not safe for concurrent access
/// from multiple threads without external synchronization.
template <typename T>
class [[nodiscard]] InlineOneshotReceiver final {
 public:
  static_assert(!std::is_reference_v<T>,
                "InlineOneshot<T> does not support reference types");
  static_assert(!internal::is_inline_oneshot_handle_v<T>,
                "InlineOneshot<T> cannot hold an InlineOneshot handle "
                "(would deadlock on inline_oneshot_lock())");

  /// Constructs a disconnected (empty) receiver.
  constexpr InlineOneshotReceiver() = default;

  InlineOneshotReceiver(const InlineOneshotReceiver&) = delete;
  InlineOneshotReceiver& operator=(const InlineOneshotReceiver&) = delete;

  /// Transfers ownership of the receiver half and its inline storage.
  InlineOneshotReceiver(InlineOneshotReceiver&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    storage_.MoveFrom(other.storage_);
  }

  /// Closes this receiver (if open) and transfers ownership from `other`.
  InlineOneshotReceiver& operator=(InlineOneshotReceiver&& other) noexcept
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    if (this != &other) {
      storage_.Close();
      storage_.MoveFrom(other.storage_);
    }
    return *this;
  }

  /// Closes the receiver if it has not been consumed or closed.
  ~InlineOneshotReceiver() PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    storage_.Close();
  }

  /// @returns `true` if this receiver has not been consumed or closed and
  ///     either the sender is still open or a sent value is waiting to be
  ///     received.
  [[nodiscard]] bool is_open() const
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    return storage_.is_open();
  }

  /// Consumes this receiver, transferring its inline storage and sender link
  /// into a standalone `InlineOneshotReceiveFuture<T>`.
  ///
  /// Because this call immediately consumes the receiver (leaving it empty),
  /// dropping the returned future without ever calling `Pend()` disconnects
  /// the sender and discards any value that was already sent.
  ///
  /// @returns A future resolving to the sent value, or `std::nullopt` if this
  ///     receiver was already empty, closed, or consumed, or if the sender
  ///     closes without sending.
  InlineOneshotReceiveFuture<T> Receive()
      PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    return InlineOneshotReceiveFuture<T>(storage_);
  }

  /// Attempts to receive the value immediately without blocking or suspending.
  ///
  /// If a value is received or the sender has closed, this receiver is
  /// consumed. If `@UNAVAILABLE` is returned, the receiver remains open and
  /// may still be polled via `TryReceive()` or `Receive()`.
  ///
  /// @returns @Result{the sent value}
  /// * @UNAVAILABLE: The sender is still open and has not sent a value yet.
  /// * @FAILED_PRECONDITION: This receiver is empty, closed, or consumed, or
  ///   the sender closed without sending a value.
  Result<T> TryReceive() PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    auto make_error = [](Status status) {
      Result<T> result;
      result.reset(status);
      return result;
    };

    if (!storage_.is_active_) {
      return make_error(Status::FailedPrecondition());
    }

    bool has_value = false;
    {
      std::lock_guard lock(internal::inline_oneshot_lock());
      if (storage_.sender_ != nullptr) {
        return make_error(Status::Unavailable());
      }
      has_value = storage_.value_.has_value();
      storage_.is_active_ = false;
    }

    if (!has_value) {
      return make_error(Status::FailedPrecondition());
    }
    Result<T> result(std::in_place, std::move(*storage_.value_));
    storage_.value_.reset();
    return result;
  }

  /// Closes the receiver side of the oneshot and disconnects its sender.
  void Close() PW_LOCKS_EXCLUDED(internal::inline_oneshot_lock()) {
    storage_.Close();
  }

 private:
  template <typename U>
  friend std::pair<InlineOneshotSender<U>, InlineOneshotReceiver<U>>
  CreateInlineOneshot();

  // Called during `CreateInlineOneshot()` before either handle is visible to
  // any other thread.
  explicit InlineOneshotReceiver(InlineOneshotSender<T>& sender)
      PW_NO_LOCK_SAFETY_ANALYSIS {
    storage_.sender_ = &sender;
    storage_.is_active_ = true;
    sender.storage_ = &storage_;
    sender.is_active_ = true;
  }

  internal::InlineOneshotStorage<T> storage_;
};

/// @endsubmodule

namespace internal {

template <typename T>
void InlineOneshotStorage<T>::Close() {
  if (!is_active_) {
    return;
  }
  {
    std::lock_guard lock(inline_oneshot_lock());
    if (sender_ != nullptr) {
      sender_->storage_ = nullptr;
      sender_ = nullptr;
    }
    waker_.Clear();
    is_active_ = false;
  }
  // Destroy any unconsumed value outside the spinlock.
  value_.reset();
}

template <typename T>
void InlineOneshotStorage<T>::MoveFrom(InlineOneshotStorage& other) noexcept {
  if (!other.is_active_) {
    return;
  }
  bool has_value = false;
  {
    std::lock_guard lock(inline_oneshot_lock());
    sender_ = std::exchange(other.sender_, nullptr);
    if (sender_ != nullptr) {
      sender_->storage_ = this;
    }
    waker_ = std::move(other.waker_);
    has_value = other.value_.has_value();
    other.is_active_ = false;
    is_active_ = true;
  }
  if (has_value) {
    value_.emplace(std::move(*other.value_));
    other.value_.reset();
  }
}

}  // namespace internal

/// @submodule{pw_async2,channels}

/// Creates an inline oneshot pair with storage embedded in
/// `InlineOneshotReceiver<T>` (and transferred into
/// `InlineOneshotReceiveFuture<T>` on `Receive()`).
///
/// @returns A pair of connected `(InlineOneshotSender<T>,
///     InlineOneshotReceiver<T>)` handles.
template <typename T>
[[nodiscard]] std::pair<InlineOneshotSender<T>, InlineOneshotReceiver<T>>
CreateInlineOneshot() {
  InlineOneshotSender<T> sender;
  InlineOneshotReceiver<T> receiver(sender);
  return {std::move(sender), std::move(receiver)};
}

/// @endsubmodule

}  // namespace pw::async2

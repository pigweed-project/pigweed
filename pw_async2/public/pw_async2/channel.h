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
#include <cstdint>
#include <mutex>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>

#include "lib/stdcompat/type_traits.h"
#include "pw_allocator/allocator.h"
#include "pw_allocator/deallocator.h"
#include "pw_assert/assert.h"
#include "pw_async2/callback_task.h"
#include "pw_async2/dispatcher.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_chrono/system_clock.h"
#include "pw_containers/deque.h"
#include "pw_containers/storage.h"
#include "pw_numeric/checked_arithmetic.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/lock_annotations.h"
#include "pw_sync/timed_thread_notification.h"

namespace pw::async2 {

/// Channels are the primary mechanism for communicating between asynchronous
/// tasks in `pw_async2`. They can be used between tasks on the same
/// dispatcher, between tasks on different dispatchers, and between tasks and
/// code that is not async, such as another thread or an interrupt handler.
///
/// A channel is a fixed-capacity queue that supports multiple senders and
/// multiple receivers. A static channel uses storage that the user manages.
/// A dynamic channel is allocated and manages its own lifetime.
///
/// @submodule{pw_async2,channels}
/// @endsubmodule

template <typename T>
class Receiver;

template <typename T>
class ReceiveFuture;

template <typename T>
class Sender;

template <typename T>
class SendFuture;

template <typename T>
class ReserveSendFuture;

template <typename T>
class SendReservation;

template <typename T, uint16_t kCapacity>
class ChannelStorage;

namespace internal {

template <typename T>
class Channel;

class BaseChannel;

class BaseChannelFuture {
 public:
  constexpr BaseChannelFuture() : channel_(nullptr) {}

  BaseChannelFuture(const BaseChannelFuture&) = delete;
  BaseChannelFuture& operator=(const BaseChannelFuture&) = delete;

  // Derived classes call MoveAssignFrom to move rather than use the operator.
  BaseChannelFuture& operator=(BaseChannelFuture&&) = delete;

  /// True if the `Pend` can be called on the future.
  [[nodiscard]] bool is_pendable() const { return core_.is_pendable(); }

  /// True if the future has returned `Ready()`.
  [[nodiscard]] bool is_complete() const { return core_.is_complete(); }

 protected:
  // Creates a new future, storing nullptr if `channel` is nullptr or if the
  // channel is closed.
  explicit BaseChannelFuture(BaseChannel* channel) PW_LOCKS_EXCLUDED(*channel);

  enum AllowClosed { kAllowClosed };

  // Creates a new future. Always increases the ref count, even if the channel
  // is closed. This allows ReceiveFutures to read values from closed channels.
  BaseChannelFuture(BaseChannel* channel, AllowClosed)
      PW_LOCKS_EXCLUDED(*channel)
      : core_(FutureState::kPending) {
    StoreAndAddRefIfNonnull(channel);
  }

  BaseChannelFuture(BaseChannelFuture&& other)
      PW_LOCKS_EXCLUDED(*channel_, *other.channel_)
      : channel_(other.channel_) {
    MoveFrom(other);
  }

  BaseChannelFuture& MoveAssignFrom(BaseChannelFuture& other)
      PW_LOCKS_EXCLUDED(*channel_, *other.channel_);

  // Unlists this future and removes a reference from the channel.
  void RemoveFromChannel() PW_LOCKS_EXCLUDED(*channel_);

  bool StoreWakerForReceiveIfOpen(Context& cx) PW_UNLOCK_FUNCTION(*channel_);

  void StoreWakerForSend(Context& cx) PW_UNLOCK_FUNCTION(*channel_);

  void StoreWakerForReserveSend(Context& cx) PW_UNLOCK_FUNCTION(*channel_);

  void MarkCompleted() { core_.MarkComplete(); }

  void Complete() PW_UNLOCK_FUNCTION(*channel_);

  BaseChannel* base_channel() PW_LOCK_RETURNED(channel_) { return channel_; }

 private:
  void StoreAndAddRefIfNonnull(BaseChannel* channel)
      PW_LOCKS_EXCLUDED(*channel);

  void MoveFrom(BaseChannelFuture& other)
      PW_LOCKS_EXCLUDED(*channel_, *other.channel_);

  BaseChannel* channel_;
  FutureCore core_;

 public:
  using List = FutureList<&BaseChannelFuture::core_>;
};

// Adds a Pend function to BaseChannelFuture.
template <typename Derived, typename T, typename FutureValue>
class ChannelFuture : public BaseChannelFuture {
 public:
  using value_type = FutureValue;

  Poll<value_type> Pend(Context& cx) PW_LOCKS_EXCLUDED(*this->channel()) {
    Poll<value_type> result = static_cast<Derived&>(*this).DoPend(cx);
    if (result.IsReady()) {
      // If Ready(), the future is no longer associated with the channel, so it
      // can be marked complete without the lock held.
      MarkCompleted();
    }
    return result;
  }

 protected:
  constexpr ChannelFuture() = default;

  explicit ChannelFuture(Channel<T>* channel) : BaseChannelFuture(channel) {}

  ChannelFuture(Channel<T>* channel, AllowClosed)
      : BaseChannelFuture(channel, kAllowClosed) {}

  ChannelFuture(ChannelFuture&& other) : BaseChannelFuture(std::move(other)) {}

  Channel<T>* channel() PW_LOCK_RETURNED(this->base_channel()) {
    return static_cast<Channel<T>*>(base_channel());
  }

 private:
  using BaseChannelFuture::base_channel;
  using BaseChannelFuture::MarkCompleted;
};

// Internal generic channel type. BaseChannel is not exposed to users. Its
// public interface is for internal consumption.
class PW_LOCKABLE("pw::async2::internal::BaseChannel") BaseChannel {
 public:
  static constexpr chrono::SystemClock::duration kWaitForever =
      chrono::SystemClock::duration::max();

  // Acquires the channel's lock.
  void lock() const PW_EXCLUSIVE_LOCK_FUNCTION() { lock_.lock(); }

  // Releases the channel's lock.
  void unlock() const PW_UNLOCK_FUNCTION() { lock_.unlock(); }

  [[nodiscard]] bool is_open() const PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard lock(*this);
    return is_open_locked();
  }

  bool is_open_locked() const PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return !closed_;
  }

  [[nodiscard]] bool active_locked() const PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return ref_count_ != 0;
  }

  // Removes a reference to this channel and destroys the channel if needed.
  void RemoveRefAndDestroyIfUnreferenced() PW_UNLOCK_FUNCTION();

  void Close() PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard lock(*this);
    CloseLocked();
  }

  // Adds a SendFuture or ReserveSendFuture to the list of pending futures.
  void add_send_future(BaseChannelFuture& future)
      PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    send_futures_.Push(future);
  }

  // Adds a ReceiveFuture to the list of pending futures.
  void add_receive_future(BaseChannelFuture& future)
      PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    receive_futures_.Push(future);
  }

  void DropReservationAndRemoveRef() PW_LOCKS_EXCLUDED(*this);

  void add_receiver() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    add_object(receiver_count_);
  }

  void add_sender() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    add_object(sender_count_);
  }

  void add_handle() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    add_object(handle_count_);
  }

  void add_reservation() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    reservations_ += 1;
  }

  void remove_reservation() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    PW_DASSERT(reservations_ > 0);
    reservations_ -= 1;
  }

  void remove_sender() PW_LOCKS_EXCLUDED(*this) {
    remove_object(&sender_count_);
  }

  void remove_receiver() PW_LOCKS_EXCLUDED(*this) {
    remove_object(&receiver_count_);
  }

  void remove_handle() PW_LOCKS_EXCLUDED(*this) {
    remove_object(&handle_count_);
  }

  void add_ref() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    PW_ASSERT(CheckedIncrement(ref_count_, 1));
  }

 protected:
  constexpr BaseChannel() = default;

  ~BaseChannel();

  void WakeOneReceiver() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    receive_futures_.ResolveOneIfAvailable();
  }

  void WakeOneSender() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    send_futures_.ResolveOneIfAvailable();
  }

  uint16_t reservations() const PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return reservations_;
  }

  // Reopens the channel for reuse.
  void ReopenLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    PW_DASSERT(!active_locked());
    PW_DASSERT(reservations_ == 0);
    closed_ = false;
    sender_count_ = 0;
    receiver_count_ = 0;
    handle_count_ = 0;
  }

 private:
  void add_object(uint8_t& counter) PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    if (is_open_locked()) {
      PW_ASSERT(CheckedIncrement(counter, 1));
    }
    add_ref();
  }

  // Takes a pointer since otherwise Clang's thread safety analysis complains
  // about taking a reference without the lock held.
  void remove_object(uint8_t* counter) PW_LOCKS_EXCLUDED(*this);

  // Returns true if the channel should be closed following a reference
  // decrement.
  //
  // Handles can create new senders and receivers, so as long as one exists, the
  // channel should remain open. Without active handles, the channel closes when
  // either end fully hangs up.
  bool should_close() const PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return handle_count_ == 0 && (sender_count_ == 0 || receiver_count_ == 0);
  }

  void CloseLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(*this);

  // Destroys the channel if it is dynamically allocated.
  virtual void Destroy() {}

  BaseChannelFuture::List send_futures_ PW_GUARDED_BY(*this);
  BaseChannelFuture::List receive_futures_ PW_GUARDED_BY(*this);

  uint16_t reservations_ PW_GUARDED_BY(*this) = 0;
  bool closed_ PW_GUARDED_BY(*this) = false;
  mutable sync::InterruptSpinLock lock_;

  // Channels are reference counted in two ways:
  //
  // - Senders and receivers are tracked independently. Once either reaches
  //   zero, the channel is closed, but not destroyed. No new values can be
  //   sent, but any buffered values can still be read.
  //
  // - Overall object reference count, including senders, receivers, futures,
  //   and channel handles. Once this reaches zero, the channel is destroyed.
  //
  uint8_t sender_count_ PW_GUARDED_BY(*this) = 0;
  uint8_t receiver_count_ PW_GUARDED_BY(*this) = 0;
  uint8_t handle_count_ PW_GUARDED_BY(*this) = 0;
  uint16_t ref_count_ PW_GUARDED_BY(*this) = 0;
};

template <typename T>
class ChannelDeque {
  using size_type = uint16_t;

 public:
  [[nodiscard]] static ChannelDeque TryAllocate(Allocator& alloc,
                                                uint16_t capacity) {
    return ChannelDeque(FixedDeque<T>::TryAllocate(alloc, capacity));
  }

  template <size_t kAlignment, size_t kCapacity>
  explicit ChannelDeque(containers::Storage<kAlignment, kCapacity>& storage)
      : deque_(storage) {}

  // Exposes the minimal deque api needed by a data channel.
  [[nodiscard]] size_type capacity() const { return deque_.capacity(); }
  [[nodiscard]] size_type size() const { return deque_.size(); }
  [[nodiscard]] bool empty() const { return deque_.empty(); }
  [[nodiscard]] auto deallocator() const { return deque_.deallocator(); }
  [[nodiscard]] T& front() { return deque_.front(); }
  [[nodiscard]] const T& front() const { return deque_.front(); }

  void pop_front() { deque_.pop_front(); }

  void clear() { deque_.clear(); }

  template <typename U>
  void push_back(U&& value) {
    deque_.push_back(std::forward<U>(value));
  }

  template <typename... Args>
  void emplace_back(Args&&... args) {
    deque_.emplace_back(std::forward<Args>(args)...);
  }

 private:
  explicit ChannelDeque(FixedDeque<T>&& other) : deque_(std::move(other)) {}

  FixedDeque<T> deque_;
};

template <>
class ChannelDeque<void> {
  using size_type = uint16_t;

 public:
  ~ChannelDeque() = default;
  ChannelDeque(const ChannelDeque& other) = delete;
  ChannelDeque& operator=(const ChannelDeque& other) = delete;
  ChannelDeque(ChannelDeque&& other) = default;
  ChannelDeque& operator=(ChannelDeque&& other) = default;

  explicit ChannelDeque(uint16_t capacity) : capacity_(capacity) {}

  [[nodiscard]] static ChannelDeque TryAllocate(Allocator& alloc,
                                                uint16_t capacity) {
    return ChannelDeque(alloc, capacity);
  }

  // Exposes a minimal deque-like api needed by a notification channel.
  [[nodiscard]] size_type capacity() const { return capacity_; }
  [[nodiscard]] size_type size() const { return size_; }
  [[nodiscard]] bool empty() const { return size_ == 0; }
  [[nodiscard]] Deallocator* deallocator() const { return deallocator_; }

  void push_back() {
    PW_ASSERT(size_ < capacity_);
    ++size_;
  }

  void pop_front() {
    PW_ASSERT(size_ != 0);
    --size_;
  }

  void clear() { size_ = 0; }

 private:
  ChannelDeque(Allocator& alloc, uint16_t capacity)
      : deallocator_(&alloc), capacity_(capacity) {}

  Deallocator* deallocator_ = nullptr;
  uint16_t capacity_ = 0;
  uint16_t size_ = 0;
};

// Like BaseChannel, Channel is an internal class that is not exposed to
// users. Its public interface is for internal consumption.
template <typename T>
class Channel : public BaseChannel {
 public:
  // Resets the channel for reuse when no references remain.
  void ResetLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    this->ReopenLocked();
    deque_.clear();
  }

  Sender<T> CreateSender() PW_LOCKS_EXCLUDED(*this) {
    {
      std::lock_guard guard(*this);
      if (is_open_locked()) {
        return Sender<T>(*this);
      }
    }
    return Sender<T>();
  }

  Receiver<T> CreateReceiver() PW_LOCKS_EXCLUDED(*this) {
    {
      std::lock_guard guard(*this);
      if (is_open_locked()) {
        return Receiver<T>(*this);
      }
    }
    return Receiver<T>();
  }

  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<std::is_same_v<::cpp20::remove_cvref_t<U>, T>,
                             bool> = true>
  void PushAndWake(U&& value) PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    deque_.push_back(std::forward<U>(value));
    WakeOneReceiver();
  }

  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<!std::is_same_v<::cpp20::remove_cvref_t<U>, T> &&
                                 std::is_constructible_v<T, U>,
                             bool> = true>
  void PushAndWake(U&& value) PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    PushAndWake(T(value));
  }

  void PushAndWake() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    deque_.push_back();
    WakeOneReceiver();
  }

  template <typename... Args>
  void EmplaceAndWake(Args&&... args) PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    deque_.emplace_back(std::forward<Args>(args)...);
    WakeOneReceiver();
  }

  auto PopAndWake() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    if constexpr (std::is_void_v<T>) {
      deque_.pop_front();
      WakeOneSender();
    } else {
      T value = std::move(deque_.front());
      deque_.pop_front();

      WakeOneSender();
      return value;
    }
  }

  bool full() const PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return remaining_capacity_locked() == 0;
  }

  uint16_t remaining_capacity() PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard guard(*this);
    return remaining_capacity_locked();
  }

  uint16_t remaining_capacity_locked() const
      PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return static_cast<uint16_t>(deque_.capacity() - deque_.size() -
                                 reservations());
  }

  uint16_t capacity() const PW_NO_LOCK_SAFETY_ANALYSIS {
    // SAFETY: The capacity of `deque_` cannot change.
    return deque_.capacity();
  }

  [[nodiscard]] bool empty() PW_EXCLUSIVE_LOCKS_REQUIRED(*this) {
    return deque_.empty();
  }

  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<std::is_same_v<::cpp20::remove_cvref_t<U>, T>,
                             bool> = true>
  Status TrySend(U&& value) PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard guard(*this);
    if (!is_open_locked()) {
      return Status::FailedPrecondition();
    }
    if (full()) {
      return Status::Unavailable();
    }
    PushAndWake(std::forward<U>(value));
    return OkStatus();
  }

  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<!std::is_same_v<::cpp20::remove_cvref_t<U>, T> &&
                                 std::is_constructible_v<T, U>,
                             bool> = true>
  Status TrySend(U&& value) PW_LOCKS_EXCLUDED(*this) {
    return TrySend(T(value));
  }

  Status TrySend() PW_LOCKS_EXCLUDED(*this) {
    static_assert(
        std::is_void_v<T>,
        "TrySend() with no arguments is for notification channels only");

    std::lock_guard guard(*this);
    if (!is_open_locked()) {
      return Status::FailedPrecondition();
    }
    if (full()) {
      return Status::Unavailable();
    }
    PushAndWake();
    return OkStatus();
  }

  std::conditional_t<std::is_void_v<T>, Status, Result<T>> TryReceive()
      PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard guard(*this);
    if (deque_.empty()) {
      return is_open_locked() ? Status::Unavailable()
                              : Status::FailedPrecondition();
    }
    if constexpr (std::is_void_v<T>) {
      PopAndWake();
      return OkStatus();
    } else {
      return Result(PopAndWake());
    }
  }

  Result<SendReservation<T>> TryReserveSend() PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard guard(*this);
    if (!is_open_locked()) {
      return Status::FailedPrecondition();
    }
    if (full()) {
      return Status::Unavailable();
    }
    add_reservation();
    return SendReservation<T>(*this);
  }

  template <typename... Args>
  void CommitReservationAndRemoveRef(Args&&... args) PW_LOCKS_EXCLUDED(*this) {
    lock();
    remove_reservation();
    if (is_open_locked()) {
      EmplaceAndWake(std::forward<Args>(args)...);
    }
    RemoveRefAndDestroyIfUnreferenced();
  }

  void CommitNotificationReservationAndRemoveRef() PW_LOCKS_EXCLUDED(*this) {
    lock();
    remove_reservation();
    if (is_open_locked()) {
      PushAndWake();
    }
    RemoveRefAndDestroyIfUnreferenced();
  }

 protected:
  constexpr explicit Channel(ChannelDeque<T>&& deque)
      : deque_(std::move(deque)) {}

  template <size_t kAlignment, size_t kCapacity>
  explicit Channel(containers::Storage<kAlignment, kCapacity>& storage)
      : deque_(storage) {}

  ~Channel() = default;

  Deallocator* deallocator() const PW_NO_LOCK_SAFETY_ANALYSIS {
    // SAFETY: deque_.deallocator() cannot change.
    return deque_.deallocator();
  }

 private:
  ChannelDeque<T> deque_ PW_GUARDED_BY(*this);
};

template <typename T>
class DynamicChannel final : public Channel<T> {
 public:
  static Channel<T>* Allocate(Allocator& alloc, uint16_t capacity) {
    ChannelDeque<T> deque = ChannelDeque<T>::TryAllocate(alloc, capacity);
    if (deque.capacity() == 0) {
      return nullptr;
    }
    return alloc.New<DynamicChannel<T>>(std::move(deque));
  }

  explicit DynamicChannel(ChannelDeque<T>&& deque)
      : Channel<T>(std::move(deque)) {}

 private:
  ~DynamicChannel() = default;

  void Destroy() final PW_LOCKS_EXCLUDED(*this) {
    Deallocator* const deallocator = this->deallocator();
    this->~DynamicChannel();
    deallocator->Deallocate(this);
  }
};

template <typename T, uint16_t kCapacity>
class BaseChannelStorage : public containers::StorageBaseFor<T, kCapacity>,
                           public Channel<T> {
 public:
  BaseChannelStorage() : Channel<T>(this->storage()) {}

 protected:
  ~BaseChannelStorage() = default;
};

template <uint16_t kCapacity>
class BaseChannelStorage<void, kCapacity> : public Channel<void> {
 public:
  BaseChannelStorage() : Channel<void>(ChannelDeque<void>(kCapacity)) {}

 protected:
  ~BaseChannelStorage() = default;
};

/// A handle to a channel, used to create senders and receivers.
///
/// After all desired senders and receivers are created, the handle should be
/// released. The channel will remain allocated and open as long as at least
/// one sender and one receiver are alive.
class BaseChannelHandle {
 public:
  constexpr BaseChannelHandle() : channel_(nullptr) {}

  BaseChannelHandle(const BaseChannelHandle& other) PW_LOCKS_EXCLUDED(channel_);

  ~BaseChannelHandle() PW_LOCKS_EXCLUDED(channel_) { Release(); }

  /// Returns `true` if this handle is connected to an open channel.
  [[nodiscard]] bool is_open() const PW_LOCKS_EXCLUDED(channel_) {
    return channel_ != nullptr && channel_->is_open();
  }

  /// Forces the channel to close, even if there are still active senders or
  /// receivers.
  ///
  /// Receivers can still receive the values that are already in the channel.
  void Close() PW_LOCKS_EXCLUDED(channel_);

  /// Drops the handle to the channel, preventing creation of new senders and
  /// receivers.
  ///
  /// This function should always be called when the handle is no longer
  /// needed. Holding onto an unreleased handle can prevent the channel from
  /// being closed (and deallocated if the channel is dynamic).
  ///
  /// Destroying the handle releases it as well.
  void Release() PW_LOCKS_EXCLUDED(channel_);

 protected:
  explicit BaseChannelHandle(BaseChannel& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channel)
      : channel_(&channel) {
    channel_->add_handle();
  }

  BaseChannelHandle& operator=(const BaseChannelHandle& other)
      PW_LOCKS_EXCLUDED(channel_);

  BaseChannelHandle(BaseChannelHandle&& other) noexcept
      : channel_(std::exchange(other.channel_, nullptr)) {}

  BaseChannelHandle& operator=(BaseChannelHandle&& other) noexcept
      PW_LOCKS_EXCLUDED(channel_);

  constexpr BaseChannel* channel() const PW_LOCK_RETURNED(channel_) {
    return channel_;
  }

 private:
  BaseChannel* channel_;
};

}  // namespace internal

/// @submodule{pw_async2,channels}

/// Channel handle for a particular type `T`.
///
/// `ChannelHandle` is the base class of the concrete handle types, such as
/// `MpscChannelHandle`. Each concrete type makes `CreateSender` or
/// `CreateReceiver` public if its channel allows more than one sender or
/// receiver.
template <typename T>
class ChannelHandle : public internal::BaseChannelHandle {
 public:
  constexpr ChannelHandle() = default;

  ChannelHandle(const ChannelHandle&) = default;
  ChannelHandle& operator=(const ChannelHandle&) = default;

  ChannelHandle(ChannelHandle&&) = default;
  ChannelHandle& operator=(ChannelHandle&&) = default;

 protected:
  explicit ChannelHandle(internal::Channel<T>& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channel)
      : internal::BaseChannelHandle(channel) {}

  /// Creates a new sender for the channel, increasing the active sender count.
  /// Cannot be called following `Release`.
  Sender<T> CreateSender() {
    PW_ASSERT(channel() != nullptr);
    return static_cast<internal::Channel<T>&>(*channel()).CreateSender();
  }

  /// Creates a new receiver for the channel, increasing the active receiver
  /// count. Cannot be called following `Release`.
  Receiver<T> CreateReceiver() {
    PW_ASSERT(channel() != nullptr);
    return static_cast<internal::Channel<T>&>(*channel()).CreateReceiver();
  }
};

/// A handle to a multi-producer, multi-consumer channel.
template <typename T>
class MpmcChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr MpmcChannelHandle() = default;

  using ChannelHandle<T>::CreateReceiver;
  using ChannelHandle<T>::CreateSender;

 private:
  explicit MpmcChannelHandle(internal::Channel<T>& channel)
      : ChannelHandle<T>(channel) {}

  template <typename U>
  friend std::optional<MpmcChannelHandle<U>> CreateMpmcChannel(Allocator&,
                                                               uint16_t);

  template <typename U, uint16_t kCapacity>
  friend MpmcChannelHandle<U> CreateMpmcChannel(
      ChannelStorage<U, kCapacity>& storage);
};

/// A handle to a multi-producer, single-consumer channel.
template <typename T>
class MpscChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr MpscChannelHandle() = default;

  using ChannelHandle<T>::CreateSender;

 private:
  explicit MpscChannelHandle(internal::Channel<T>& channel)
      : ChannelHandle<T>(channel) {}

  template <typename U>
  friend std::optional<std::tuple<MpscChannelHandle<U>, Receiver<U>>>
  CreateMpscChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<MpscChannelHandle<U>, Receiver<U>> CreateMpscChannel(
      ChannelStorage<U, kCapacity>& storage);
};

/// A handle to a single-producer, multi-consumer channel.
template <typename T>
class SpmcChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr SpmcChannelHandle() = default;

  using ChannelHandle<T>::CreateReceiver;

 private:
  explicit SpmcChannelHandle(internal::Channel<T>& channel)
      : ChannelHandle<T>(channel) {}

  template <typename U>
  friend std::optional<std::tuple<SpmcChannelHandle<U>, Sender<U>>>
  CreateSpmcChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<SpmcChannelHandle<U>, Sender<U>> CreateSpmcChannel(
      ChannelStorage<U, kCapacity>& storage);
};

/// A handle to a single-producer, single-consumer channel.
template <typename T>
class SpscChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr SpscChannelHandle() = default;

 private:
  explicit SpscChannelHandle(internal::Channel<T>& channel)
      : ChannelHandle<T>(channel) {}

  template <typename U>
  friend std::optional<std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>>
  CreateSpscChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>
  CreateSpscChannel(ChannelStorage<U, kCapacity>& storage);
};

/// Handle to a multi-producer channel, which may be either single or multi
/// consumer. Created from either a `MpmcChannelHandle` or a
/// `MpscChannelHandle`.
template <typename T>
class MpChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr MpChannelHandle() = default;

  MpChannelHandle(const MpmcChannelHandle<T>& other)
      : ChannelHandle<T>(other) {}

  MpChannelHandle& operator=(const MpmcChannelHandle<T>& other) {
    ChannelHandle<T>::operator=(other);
    return *this;
  }

  MpChannelHandle(MpmcChannelHandle<T>&& other)
      : ChannelHandle<T>(std::move(other)) {}

  MpChannelHandle& operator=(MpmcChannelHandle<T>&& other) {
    ChannelHandle<T>::operator=(std::move(other));
    return *this;
  }

  MpChannelHandle(const MpscChannelHandle<T>& other)
      : ChannelHandle<T>(other) {}

  MpChannelHandle& operator=(const MpscChannelHandle<T>& other) {
    ChannelHandle<T>::operator=(other);
    return *this;
  }

  MpChannelHandle(MpscChannelHandle<T>&& other)
      : ChannelHandle<T>(std::move(other)) {}

  MpChannelHandle& operator=(MpscChannelHandle<T>&& other) {
    ChannelHandle<T>::operator=(std::move(other));
    return *this;
  }

  using ChannelHandle<T>::CreateSender;
};

/// Handle to a multi-consumer channel, which may be either single or multi
/// producer. Created from either a `MpmcChannelHandle` or a
/// `SpmcChannelHandle`.
template <typename T>
class McChannelHandle final : public ChannelHandle<T> {
 public:
  constexpr McChannelHandle() = default;

  McChannelHandle(const MpmcChannelHandle<T>& other)
      : ChannelHandle<T>(other) {}

  McChannelHandle& operator=(const MpmcChannelHandle<T>& other) {
    ChannelHandle<T>::operator=(other);
    return *this;
  }

  McChannelHandle(MpmcChannelHandle<T>&& other)
      : ChannelHandle<T>(std::move(other)) {}

  McChannelHandle& operator=(MpmcChannelHandle<T>&& other) {
    ChannelHandle<T>::operator=(std::move(other));
    return *this;
  }

  McChannelHandle(const SpmcChannelHandle<T>& other)
      : ChannelHandle<T>(other) {}

  McChannelHandle& operator=(const SpmcChannelHandle<T>& other) {
    ChannelHandle<T>::operator=(other);
    return *this;
  }

  McChannelHandle(SpmcChannelHandle<T>&& other)
      : ChannelHandle<T>(std::move(other)) {}

  McChannelHandle& operator=(SpmcChannelHandle<T>&& other) {
    ChannelHandle<T>::operator=(std::move(other));
    return *this;
  }

  using ChannelHandle<T>::CreateReceiver;
};

/// Fixed capacity storage for an asynchronous channel which supports multiple
/// producers and multiple consumers.
///
/// `ChannelStorage` must outlive the channel in which it is used.
///
/// A `ChannelStorage` must not be destroyed while a handle, sender, receiver,
/// reservation, or future still refers to its channel. Doing so crashes. Once
/// `active()` returns `false`, the storage can be destroyed or used for a new
/// channel.
template <typename T, uint16_t kCapacity>
class ChannelStorage final
    : private internal::BaseChannelStorage<T, kCapacity> {
 public:
  template <typename U, uint16_t kCap>
  friend std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>
  CreateSpscChannel(ChannelStorage<U, kCap>& storage);

  template <typename U, uint16_t kCap>
  friend std::tuple<MpscChannelHandle<U>, Receiver<U>> CreateMpscChannel(
      ChannelStorage<U, kCap>& storage);

  template <typename U, uint16_t kCap>
  friend std::tuple<SpmcChannelHandle<U>, Sender<U>> CreateSpmcChannel(
      ChannelStorage<U, kCap>& storage);

  template <typename U, uint16_t kCap>
  friend MpmcChannelHandle<U> CreateMpmcChannel(
      ChannelStorage<U, kCap>& storage);

  ~ChannelStorage() = default;

  /// Returns true if this channel storage is in use.
  /// If `false`, the storage can either be reused or safely destroyed.
  [[nodiscard]] bool active() const PW_LOCKS_EXCLUDED(*this) {
    std::lock_guard lock(static_cast<const internal::Channel<T>&>(*this));
    return this->active_locked();
  }

  /// Returns the number of values that the storage can hold.
  constexpr uint16_t capacity() const { return kCapacity; }
};

/// Future returned from `Receiver::Receive`. Resolves to a `std::optional<T>`
/// that contains the next value from the channel, or `std::nullopt` if the
/// channel is closed and all of its buffered values have been received.
///
/// A value is removed from the channel when the future is pended and returns
/// `Ready`. Destroying the future before then cancels the receive without
/// removing a value.
template <typename T>
class [[nodiscard]] ReceiveFuture final
    : public internal::ChannelFuture<ReceiveFuture<T>, T, std::optional<T>> {
 private:
  using Base = internal::ChannelFuture<ReceiveFuture, T, std::optional<T>>;

 public:
  constexpr ReceiveFuture() = default;

  ReceiveFuture(ReceiveFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel())
      : Base(std::move(other)) {}

  ReceiveFuture& operator=(ReceiveFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel()) {
    // NOLINTNEXTLINE(misc-unconventional-assign-operator)
    return static_cast<ReceiveFuture&>(this->MoveAssignFrom(other));
  }

  ~ReceiveFuture() PW_LOCKS_EXCLUDED(*this->channel()) {
    this->RemoveFromChannel();
  }

 private:
  friend Base;
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<T>;
  /// @endcond
  friend Receiver<T>;
  template <typename, typename>
  friend class CallbackTask;

  explicit ReceiveFuture(internal::Channel<T>* channel)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel, this->kAllowClosed) {}

  PollOptional<T> DoPend(Context& cx) PW_LOCKS_EXCLUDED(*this->channel()) {
    if (this->channel() == nullptr) {
      PW_DASSERT(this->is_pendable());
      return Ready<std::optional<T>>(std::nullopt);
    }

    this->channel()->lock();
    PW_DASSERT(this->is_pendable());
    if (this->channel()->empty()) {
      return this->StoreWakerForReceiveIfOpen(cx)
                 ? Pending()
                 : Ready<std::optional<T>>(std::nullopt);
    }

    auto result = Ready(this->channel()->PopAndWake());
    this->Complete();
    return result;
  }
};

/// Future returned from `Receiver::Receive` for a notification channel.
/// Resolves to `true` when a notification is received, or `false` if the
/// channel is closed and all of its notifications have been received.
template <>
class [[nodiscard]] ReceiveFuture<void> final
    : public internal::ChannelFuture<ReceiveFuture<void>, void, bool> {
 private:
  using Base = internal::ChannelFuture<ReceiveFuture, void, bool>;

 public:
  constexpr ReceiveFuture() = default;

  ReceiveFuture(ReceiveFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel())
      : Base(std::move(other)) {}

  ReceiveFuture& operator=(ReceiveFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel()) {
    // NOLINTNEXTLINE(misc-unconventional-assign-operator)
    return static_cast<ReceiveFuture&>(this->MoveAssignFrom(other));
  }

  ~ReceiveFuture() PW_LOCKS_EXCLUDED(*this->channel()) {
    this->RemoveFromChannel();
  }

 private:
  friend Base;
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<void>;
  /// @endcond
  friend Receiver<void>;
  template <typename, typename>
  friend class CallbackTask;

  explicit ReceiveFuture(internal::Channel<void>* channel)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel, this->kAllowClosed) {}

  Poll<bool> DoPend(Context& cx) PW_LOCKS_EXCLUDED(*this->channel()) {
    if (this->channel() == nullptr) {
      PW_DASSERT(this->is_pendable());
      return Ready(false);
    }

    this->channel()->lock();
    PW_DASSERT(this->is_pendable());
    if (this->channel()->empty()) {
      return this->StoreWakerForReceiveIfOpen(cx) ? Pending() : Ready(false);
    }

    this->channel()->PopAndWake();
    this->Complete();
    return Ready(true);
  }
};

/// A receiver which reads values from an asynchronous channel.
///
/// Receivers are created with the channel (single-consumer channels) or from
/// its handle (multi-consumer channels). A default-constructed or moved-from
/// `Receiver` is not connected to a channel, and behaves as though its channel
/// is closed.
///
/// Destroying a receiver disconnects it. When a channel's last receiver
/// disconnects and no handles remain, the channel closes and any values still
/// buffered in it are lost.
///
/// Tasks receive values by pending the future returned from `Receive()`:
///
/// @code{.cpp}
///   if (!future_.is_pendable()) {
///     future_ = receiver_.Receive();
///   }
///   PW_AWAIT(std::optional<int> value, future_, cx);
///   if (!value.has_value()) {
///     // The channel is closed and empty.
///   }
/// @endcode
///
/// Code that is not running in a task, such as an interrupt handler, can use
/// `TryReceive`, which never blocks. Threads can also use `BlockingReceive`.
template <typename T>
class Receiver {
 public:
  constexpr Receiver() : channel_(nullptr) {}

  Receiver(const Receiver& other) = delete;
  Receiver& operator=(const Receiver& other) = delete;

  Receiver(Receiver&& other) noexcept
      : channel_(std::exchange(other.channel_, nullptr)) {}

  Receiver& operator=(Receiver&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    if (channel_ != nullptr) {
      channel_->remove_receiver();
    }
    channel_ = std::exchange(other.channel_, nullptr);
    return *this;
  }

  ~Receiver() {
    if (channel_ != nullptr) {
      channel_->remove_receiver();
    }
  }

  /// Reads a value from the channel, blocking until it is available.
  ///
  /// @returns
  /// * @OK: A value was successfully read from the channel.
  /// * @FAILED_PRECONDITION: The channel is closed and empty.
  /// * @DEADLINE_EXCEEDED: The operation timed out.
  ///
  /// This operation blocks the running thread until it is complete. It must
  /// not be called from an async context, or it will likely deadlock.
  ///
  /// @param[in] dispatcher A dispatcher that runs on a different thread. If no
  ///     value is available, `BlockingReceive` posts a task to it to wait for
  ///     one.
  /// @param[in] timeout How long to wait for a value. The default is to wait
  ///     forever.
  std::conditional_t<std::is_void_v<T>, Status, Result<T>> BlockingReceive(
      Dispatcher& dispatcher,
      chrono::SystemClock::duration timeout =
          internal::Channel<T>::kWaitForever) const
      PW_LOCKS_EXCLUDED(*channel_) {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }

    // Return immediately if a value is available or the channel is closed.
    if constexpr (std::is_void_v<T>) {
      if (Status result = channel_->TryReceive();
          result.ok() || result.IsFailedPrecondition()) {
        return result;
      }
    } else {
      if (Result<T> result = channel_->TryReceive();
          result.ok() || result.status().IsFailedPrecondition()) {
        return result;
      }
    }

    using ReceiveType =
        std::conditional_t<std::is_void_v<T>, bool, std::optional<T>>;

    ReceiveType result;
    sync::TimedThreadNotification notification;

    CallbackTask task = CallbackTask<ReceiveFuture<T>>::Emplace(
        [&result, &notification](ReceiveType&& val) {
          result = std::move(val);
          notification.release();
        },
        channel_);
    dispatcher.Post(task);

    if (timeout == internal::Channel<T>::kWaitForever) {
      notification.acquire();
      if constexpr (std::is_void_v<T>) {
        return result ? OkStatus() : Status::FailedPrecondition();
      } else {
        if (!result.has_value()) {
          return Status::FailedPrecondition();
        }
        return Result<T>(std::move(*result));
      }
    }

    if (!notification.try_acquire_for(timeout)) {
      return Status::DeadlineExceeded();
    }

    if constexpr (std::is_void_v<T>) {
      return result ? OkStatus() : Status::FailedPrecondition();
    } else {
      if (!result.has_value()) {
        return Status::FailedPrecondition();
      }
      return Result<T>(std::move(*result));
    }
  }

  /// Returns a future that resolves to the next value from the channel, or to
  /// `std::nullopt` if the channel is closed and empty.
  ///
  /// If there are multiple receivers for a channel, each of them compete for
  /// exclusive values.
  ReceiveFuture<T> Receive() const PW_LOCKS_EXCLUDED(*channel_) {
    return ReceiveFuture<T>(channel_);
  }

  /// Reads a value from the channel if one is available.
  ///
  /// This operation is thread-safe and interrupt-safe, and may be called from
  /// outside of an async context.
  ///
  /// @returns
  /// * @OK: A value was successfully read from the channel.
  /// * @FAILED_PRECONDITION: The channel is closed and empty.
  /// * @UNAVAILABLE: The channel is empty.
  std::conditional_t<std::is_void_v<T>, Status, Result<T>> TryReceive() const {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }

    return channel_->TryReceive();
  }

  /// Removes this receiver from its channel, preventing the receiver from
  /// reading further values.
  ///
  /// The channel may remain open if other receivers exist.
  void Disconnect() {
    if (channel_ != nullptr) {
      channel_->remove_receiver();
      channel_ = nullptr;
    }
  }

  /// Returns true if the channel is open.
  [[nodiscard]] bool is_open() const {
    return channel_ != nullptr && channel_->is_open();
  }

 private:
  template <typename U>
  friend class internal::Channel;

  template <typename U>
  friend std::optional<std::tuple<MpscChannelHandle<U>, Receiver<U>>>
  CreateMpscChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<MpscChannelHandle<U>, Receiver<U>> CreateMpscChannel(
      ChannelStorage<U, kCapacity>& storage);

  template <typename U>
  friend std::optional<std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>>
  CreateSpscChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>
  CreateSpscChannel(ChannelStorage<U, kCapacity>& storage);

  explicit Receiver(internal::Channel<T>& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channel)
      : channel_(&channel) {
    channel_->add_receiver();
  }

  internal::Channel<T>* channel_;
};

/// Future returned from `Sender::Send`. Resolves to `true` when the value has
/// been added to the channel, or `false` if the channel is closed.
///
/// The future holds the value until there is space for it in the channel.
/// Destroying the future before it completes cancels the send, and the value
/// is not sent.
template <typename T>
class [[nodiscard]] SendFuture final
    : public internal::ChannelFuture<SendFuture<T>, T, bool> {
 private:
  using Base = internal::ChannelFuture<SendFuture, T, bool>;

 public:
  constexpr SendFuture() = default;

  SendFuture(SendFuture&& other) PW_LOCKS_EXCLUDED(*other.channel())
      : Base(static_cast<Base&&>(other)), value_(std::move(other.value_)) {}

  SendFuture& operator=(SendFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel()) {
    value_ = std::move(other.value_);
    // NOLINTNEXTLINE(misc-unconventional-assign-operator)
    return static_cast<SendFuture&>(this->MoveAssignFrom(other));
  }

  ~SendFuture() PW_LOCKS_EXCLUDED(*this->channel()) {
    this->RemoveFromChannel();
  }

 private:
  friend Base;
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<T>;
  /// @endcond
  friend Sender<T>;

  SendFuture(internal::Channel<T>* channel, const T& value)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel), value_(value) {}

  SendFuture(internal::Channel<T>* channel, T&& value)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel), value_(std::move(value)) {}

  Poll<bool> DoPend(Context& cx) PW_LOCKS_EXCLUDED(*this->channel()) {
    if (this->channel() == nullptr) {
      PW_DASSERT(this->is_pendable());
      return Ready(false);
    }

    this->channel()->lock();
    PW_DASSERT(this->is_pendable());
    if (!this->channel()->is_open_locked()) {
      this->Complete();
      return Ready(false);
    }

    if (this->channel()->full()) {
      this->StoreWakerForSend(cx);
      return Pending();
    }

    this->channel()->PushAndWake(std::move(*value_));
    this->Complete();
    return Ready(true);
  }

  std::optional<T> value_;
};

/// Future returned from `Sender::Send` for a notification channel. Resolves to
/// `true` when the notification has been added to the channel, or `false` if
/// the channel is closed.
template <>
class [[nodiscard]] SendFuture<void> final
    : public internal::ChannelFuture<SendFuture<void>, void, bool> {
 private:
  using Base = internal::ChannelFuture<SendFuture, void, bool>;

 public:
  constexpr SendFuture() = default;

  SendFuture(SendFuture&& other) PW_LOCKS_EXCLUDED(*other.channel())
      : Base(static_cast<Base&&>(other)) {}

  SendFuture& operator=(SendFuture&& other)
      PW_LOCKS_EXCLUDED(*this->channel(), *other.channel()) {
    // NOLINTNEXTLINE(misc-unconventional-assign-operator)
    return static_cast<SendFuture&>(this->MoveAssignFrom(other));
  }

  ~SendFuture() PW_LOCKS_EXCLUDED(*this->channel()) {
    this->RemoveFromChannel();
  }

 private:
  friend Base;
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<void>;
  /// @endcond
  friend Sender<void>;

  explicit SendFuture(internal::Channel<void>* channel)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel) {}

  Poll<bool> DoPend(Context& cx) PW_LOCKS_EXCLUDED(*this->channel()) {
    if (this->channel() == nullptr) {
      PW_DASSERT(this->is_pendable());
      return Ready(false);
    }

    this->channel()->lock();
    PW_DASSERT(this->is_pendable());
    if (!this->channel()->is_open_locked()) {
      this->Complete();
      return Ready(false);
    }

    if (this->channel()->full()) {
      this->StoreWakerForSend(cx);
      return Pending();
    }

    this->channel()->PushAndWake();
    this->Complete();
    return Ready(true);
  }
};

/// A reservation for sending values to a channel, returned from a
/// `ReserveSendFuture` once space is available in the channel, or from
/// `Sender::TryReserveSend`.
///
/// The `SendReservation` must be used immediately once its future resolves.
/// If the reservation object is dropped, its reservation is released and the
/// space is made available for other senders.
///
/// A reservation can be committed or cancelled from any context, including
/// an interrupt handler.
template <typename T>
class SendReservation {
 public:
  SendReservation(const SendReservation& other) = delete;
  SendReservation& operator=(const SendReservation& other) = delete;

  SendReservation(SendReservation&& other)
      : channel_(std::exchange(other.channel_, nullptr)) {}

  SendReservation& operator=(SendReservation&& other) {
    if (this == &other) {
      return *this;
    }
    Cancel();
    channel_ = std::exchange(other.channel_, nullptr);
    return *this;
  }

  ~SendReservation() { Cancel(); }

  /// Commits a value to a reserved slot, constructing it in place from `args`.
  /// If the channel has closed, the value is discarded.
  ///
  /// @pre The reservation must not have been committed or cancelled already.
  template <typename... Args>
  void Commit(Args&&... args) {
    PW_ASSERT(channel_ != nullptr);
    channel_->CommitReservationAndRemoveRef(std::forward<Args>(args)...);
    channel_ = nullptr;
  }

  /// Commits a notification to a reserved slot.
  void CommitNotification() {
    static_assert(std::is_void_v<T>,
                  "CommitNotification() is for notification channels only.");
    PW_ASSERT(channel_ != nullptr);
    channel_->CommitNotificationReservationAndRemoveRef();
    channel_ = nullptr;
  }

  /// Releases the reservation, making the space available for other senders.
  /// Does nothing if the reservation was already committed or cancelled.
  void Cancel() {
    if (channel_ != nullptr) {
      channel_->DropReservationAndRemoveRef();
      channel_ = nullptr;
    }
  }

 private:
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<T>;
  /// @endcond
  friend class ReserveSendFuture<T>;
  friend class Sender<T>;

  explicit SendReservation(internal::Channel<T>& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channel)
      : channel_(&channel) {
    channel_->add_ref();
  }

  internal::Channel<T>* channel_;
};

/// Future returned from `Sender::ReserveSend`. Resolves to a `SendReservation`
/// when there is space in the channel, or `std::nullopt` if the channel is
/// closed.
template <typename T>
class [[nodiscard]] ReserveSendFuture final
    : public internal::ChannelFuture<ReserveSendFuture<T>,
                                     T,
                                     std::optional<SendReservation<T>>> {
 private:
  using Base = internal::
      ChannelFuture<ReserveSendFuture, T, std::optional<SendReservation<T>>>;

 public:
  constexpr ReserveSendFuture() = default;

  ReserveSendFuture(ReserveSendFuture&& other) : Base(std::move(other)) {}

  ReserveSendFuture& operator=(ReserveSendFuture&& other) {
    // NOLINTNEXTLINE(misc-unconventional-assign-operator)
    return static_cast<ReserveSendFuture&>(this->MoveAssignFrom(other));
  }

  ~ReserveSendFuture() PW_LOCKS_EXCLUDED(*this->channel()) {
    this->RemoveFromChannel();
  }

 private:
  friend Base;
  // Suppress `no uniquely matching class member found` Doxygen error
  /// @cond
  friend internal::Channel<T>;
  /// @endcond
  friend Sender<T>;

  explicit ReserveSendFuture(internal::Channel<T>* channel)
      PW_LOCKS_EXCLUDED(*channel)
      : Base(channel) {}

  PollOptional<SendReservation<T>> DoPend(Context& cx)
      PW_LOCKS_EXCLUDED(*this->channel()) {
    if (this->channel() == nullptr) {
      PW_DASSERT(this->is_pendable());
      return Ready<std::optional<SendReservation<T>>>(std::nullopt);
    }

    this->channel()->lock();
    PW_DASSERT(this->is_pendable());
    if (!this->channel()->is_open_locked()) {
      this->Complete();
      return Ready<std::optional<SendReservation<T>>>(std::nullopt);
    }

    if (this->channel()->remaining_capacity_locked() == 0) {
      this->StoreWakerForReserveSend(cx);
      return Pending();
    }

    this->channel()->add_reservation();
    SendReservation<T> reservation(*this->channel());
    this->Complete();
    return reservation;
  }
};

/// A sender which writes values to an asynchronous channel.
///
/// Senders are created with the channel (single-producer channels) or from its
/// handle (multi-producer channels). A default-constructed or moved-from
/// `Sender` is not connected to a channel, and behaves as though its channel is
/// closed.
///
/// Destroying a sender disconnects it. When a channel's last sender
/// disconnects and no handles remain, the channel closes. Receivers can still
/// receive the values that were already sent.
///
/// Tasks send values by pending the future returned from `Send`:
///
/// @code{.cpp}
///   if (!future_.is_pendable()) {
///     future_ = sender_.Send(value);
///   }
///   PW_AWAIT(bool sent, future_, cx);
///   if (!sent) {
///     // The channel is closed.
///   }
/// @endcode
///
/// Code that is not running in a task, such as an interrupt handler, can use
/// `TrySend`, which never blocks. Threads can also use `BlockingSend`.
template <typename T>
class Sender {
 public:
  constexpr Sender() : channel_(nullptr) {}

  Sender(const Sender& other) = delete;
  Sender& operator=(const Sender& other) = delete;

  Sender(Sender&& other) noexcept
      : channel_(std::exchange(other.channel_, nullptr)) {}

  Sender& operator=(Sender&& other) noexcept {
    if (this == &other) {
      return *this;
    }
    if (channel_ != nullptr) {
      channel_->remove_sender();
    }
    channel_ = std::exchange(other.channel_, nullptr);
    return *this;
  }

  ~Sender() {
    if (channel_ != nullptr) {
      channel_->remove_sender();
    }
  }

  /// Returns a future that sends `value` when there is space in the channel.
  /// The future resolves to `true` if the value was sent, or `false` if the
  /// channel is closed.
  ///
  /// Note that a value being sent successfully does not guarantee that it
  /// will be read. If all corresponding receivers disconnect, any values
  /// still buffered in the channel are lost.
  template <typename U>
  SendFuture<T> Send(U&& value) const {
    return SendFuture<T>(channel_, std::forward<U>(value));
  }

  /// Returns a future that sends a notification when there is space in the
  /// channel.
  SendFuture<T> Send() const {
    static_assert(std::is_void_v<T>,
                  "Send() with no arguments is for notification channels only");
    return SendFuture<T>(channel_);
  }

  /// Returns a `Future<std::optional<SendReservation>>` which resolves to a
  /// `SendReservation` which can be used to write a value directly into the
  /// channel when space is available.
  ///
  /// If the channel is closed, the future resolves to `nullopt`.
  ReserveSendFuture<T> ReserveSend() const {
    return ReserveSendFuture<T>(channel_);
  }

  /// Synchronously attempts to reserve a slot in the channel.
  ///
  /// This operation is thread-safe and interrupt-safe, and may be called from
  /// outside of an async context.
  ///
  /// @returns
  /// * @OK: A `SendReservation` was successfully created.
  /// * @FAILED_PRECONDITION: The channel is closed.
  /// * @UNAVAILABLE: The channel is full.
  Result<SendReservation<T>> TryReserveSend() const {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }
    return channel_->TryReserveSend();
  }

  /// Synchronously attempts to send `value` if there is space in the channel.
  ///
  /// This operation is thread-safe and interrupt-safe, and may be called from
  /// outside of an async context.
  ///
  /// @returns
  /// * @OK: The value was successfully sent to the channel.
  /// * @FAILED_PRECONDITION: The channel is closed.
  /// * @UNAVAILABLE: The channel is full.
  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<std::is_same_v<::cpp20::remove_cvref_t<U>, T>,
                             bool> = true>
  Status TrySend(U&& value) const {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }
    return channel_->TrySend(std::forward<U>(value));
  }

  /// @copydoc Sender::TrySend
  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<!std::is_same_v<::cpp20::remove_cvref_t<U>, T> &&
                                 std::is_constructible_v<T, U>,
                             bool> = true>
  Status TrySend(U&& value) const {
    return TrySend(T(value));
  }

  /// Synchronously attempts to send a notification if there is space in the
  /// channel.
  ///
  /// This operation is thread-safe and interrupt-safe, and may be called from
  /// outside of an async context.
  ///
  /// @returns
  /// * @OK: The notification was successfully sent to the channel.
  /// * @FAILED_PRECONDITION: The channel is closed.
  /// * @UNAVAILABLE: The channel is full.
  Status TrySend() const {
    static_assert(
        std::is_void_v<T>,
        "TrySend() with no arguments is for notification channels only");
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }
    return channel_->TrySend();
  }

  /// Synchronously attempts to send `value` to the channel, blocking until
  /// space is available or the channel is closed.
  ///
  /// This operation blocks the running thread until it is complete. It must
  /// not be called from an async context, or it will likely deadlock.
  ///
  /// @param[in] dispatcher A dispatcher that runs on a different thread. If the
  ///     channel is full, `BlockingSend` posts a task to it to wait for space.
  /// @param[in] timeout How long to wait for space. The default is to wait
  ///     forever.
  ///
  /// @returns
  /// * @OK: The value was successfully sent to the channel.
  /// * @FAILED_PRECONDITION: The channel is closed.
  /// * @DEADLINE_EXCEEDED: The operation timed out.
  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<std::is_same_v<::cpp20::remove_cvref_t<U>, T>,
                             bool> = true>
  Status BlockingSend(Dispatcher& dispatcher,
                      U&& value,
                      chrono::SystemClock::duration timeout =
                          internal::Channel<T>::kWaitForever) const {
    return BlockingSendMoveOrCopy(dispatcher, std::forward<U>(value), timeout);
  }

  /// @copydoc Sender::BlockingSend
  template <typename U,
            int&... kExplicitGuard,
            std::enable_if_t<!std::is_same_v<::cpp20::remove_cvref_t<U>, T> &&
                                 std::is_constructible_v<T, U>,
                             bool> = true>
  Status BlockingSend(Dispatcher& dispatcher,
                      U&& value,
                      chrono::SystemClock::duration timeout =
                          internal::Channel<T>::kWaitForever) const {
    return BlockingSendMoveOrCopy(dispatcher, T(value), timeout);
  }

  /// Synchronously attempts to send a notification on the channel, blocking
  /// until space is available or the channel is closed.
  ///
  /// This operation blocks the running thread until it is complete. It must
  /// not be called from an async context, or it will likely deadlock.
  ///
  /// @param[in] dispatcher A dispatcher that runs on a different thread. If the
  ///     channel is full, `BlockingSend` posts a task to it to wait for space.
  /// @param[in] timeout How long to wait for space. The default is to wait
  ///     forever.
  ///
  /// @returns
  /// * @OK: The notification was successfully sent to the channel.
  /// * @FAILED_PRECONDITION: The channel is closed.
  /// * @DEADLINE_EXCEEDED: The operation timed out.
  Status BlockingSend(Dispatcher& dispatcher,
                      chrono::SystemClock::duration timeout =
                          internal::Channel<T>::kWaitForever) const {
    return BlockingSendMoveOrCopy(dispatcher, timeout);
  }

  /// Removes this sender from its channel, preventing it from writing further
  /// values.
  ///
  /// The channel may remain open if other senders and receivers exist.
  void Disconnect() {
    if (channel_ != nullptr) {
      channel_->remove_sender();
      channel_ = nullptr;
    }
  }

  /// Returns the remaining capacity of the channel.
  uint16_t remaining_capacity() const {
    return channel_ != nullptr ? channel_->remaining_capacity() : 0;
  }

  /// Returns the maximum capacity of the channel.
  uint16_t capacity() const {
    return channel_ != nullptr ? channel_->capacity() : 0;
  }

  /// Returns true if the channel is open.
  [[nodiscard]] bool is_open() const {
    return channel_ != nullptr && channel_->is_open();
  }

 private:
  template <typename U>
  friend class internal::Channel;

  template <typename U>
  friend std::optional<std::tuple<SpmcChannelHandle<U>, Sender<U>>>
  CreateSpmcChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<SpmcChannelHandle<U>, Sender<U>> CreateSpmcChannel(
      ChannelStorage<U, kCapacity>& storage);

  template <typename U>
  friend std::optional<std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>>
  CreateSpscChannel(Allocator&, uint16_t);

  template <typename U, uint16_t kCapacity>
  friend std::tuple<SpscChannelHandle<U>, Sender<U>, Receiver<U>>
  CreateSpscChannel(ChannelStorage<U, kCapacity>& storage);

  explicit Sender(internal::Channel<T>& channel)
      PW_EXCLUSIVE_LOCKS_REQUIRED(channel)
      : channel_(&channel) {
    channel_->add_sender();
  }

  template <typename U>
  Status BlockingSendMoveOrCopy(Dispatcher& dispatcher,
                                U&& value,
                                chrono::SystemClock::duration timeout) const
      PW_LOCKS_EXCLUDED(*channel_) {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }

    if (Status status = channel_->TrySend(std::forward<U>(value));
        status.ok() || status.IsFailedPrecondition()) {
      return status;
    }

    return BlockingSendFuture(
        dispatcher,  // NOLINTNEXTLINE(bugprone-use-after-move)
        SendFuture<T>(channel_, std::forward<U>(value)),
        timeout);
  }

  Status BlockingSendMoveOrCopy(Dispatcher& dispatcher,
                                chrono::SystemClock::duration timeout) const
      PW_LOCKS_EXCLUDED(*channel_) {
    if (channel_ == nullptr) {
      return Status::FailedPrecondition();
    }

    if (Status status = channel_->TrySend();
        status.ok() || status.IsFailedPrecondition()) {
      return status;
    }

    return BlockingSendFuture(dispatcher, SendFuture<T>(channel_), timeout);
  }

  Status BlockingSendFuture(Dispatcher& dispatcher,
                            SendFuture<T>&& future,
                            chrono::SystemClock::duration timeout) const
      PW_LOCKS_EXCLUDED(*channel_) {
    Status status;
    sync::TimedThreadNotification notification;

    CallbackTask task(
        [&status, &notification](bool result) {
          status = result ? OkStatus() : Status::FailedPrecondition();
          notification.release();
        },
        std::move(future));
    dispatcher.Post(task);

    if (timeout == internal::Channel<T>::kWaitForever) {
      notification.acquire();
      return status;
    }

    if (!notification.try_acquire_for(timeout)) {
      task.Deregister();
      return Status::DeadlineExceeded();
    }
    return status;
  }

  internal::Channel<T>* channel_;
};

/// Creates a dynamically allocated multi-producer, multi-consumer channel
/// with a fixed storage capacity. Specify the value type explicitly, as in
/// `CreateMpmcChannel<int>(allocator, 8)`.
///
/// Returns a handle to the channel which may be used to create senders and
/// receivers. After all desired senders and receivers are created, the handle
/// can be dropped without affecting the channel.
///
/// All allocation occurs during the creation of the channel. After this
/// function returns, usage of the channel is guaranteed not to allocate.
/// Returns `std::nullopt` if allocation fails or `capacity` is 0.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
template <typename T>
std::optional<MpmcChannelHandle<T>> CreateMpmcChannel(Allocator& alloc,
                                                      uint16_t capacity) {
  auto channel = internal::DynamicChannel<T>::Allocate(alloc, capacity);
  if (channel == nullptr) {
    return std::nullopt;
  }
  std::lock_guard lock(*channel);
  return MpmcChannelHandle<T>(*channel);
}

/// Creates a multi-producer, multi-consumer channel with provided static
/// storage.
///
/// Returns a handle to the channel which may be used to create senders and
/// receivers. After all desired senders and receivers are created, the handle
/// can be dropped without affecting the channel.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
///
/// The provided storage must outlive the channel.
///
/// @pre `storage.active()` must be `false`.
template <typename T, uint16_t kCapacity>
MpmcChannelHandle<T> CreateMpmcChannel(ChannelStorage<T, kCapacity>& storage) {
  std::lock_guard lock(static_cast<internal::Channel<T>&>(storage));
  PW_ASSERT(!storage.active_locked());
  storage.ResetLocked();
  return MpmcChannelHandle<T>(storage);
}

/// Creates a dynamically allocated multi-producer, single-consumer channel
/// with a fixed storage capacity. Specify the value type explicitly, as in
/// `CreateMpscChannel<int>(allocator, 8)`.
///
/// Returns a handle to the channel alongside the receiver. The handle may be
/// used to create senders. After all desired senders are created, the handle
/// can be dropped without affecting the channel.
///
/// All allocation occurs during the creation of the channel. After this
/// function returns, usage of the channel is guaranteed not to allocate.
/// Returns `std::nullopt` if allocation fails or `capacity` is 0.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
template <typename T>
std::optional<std::tuple<MpscChannelHandle<T>, Receiver<T>>> CreateMpscChannel(
    Allocator& alloc, uint16_t capacity) {
  auto channel = internal::DynamicChannel<T>::Allocate(alloc, capacity);
  if (channel == nullptr) {
    return std::nullopt;
  }
  std::lock_guard lock(*channel);
  return std::make_tuple(MpscChannelHandle<T>(*channel), Receiver<T>(*channel));
}

/// Creates a multi-producer, single-consumer channel with provided static
/// storage.
///
/// Returns a handle to the channel alongside the receiver. The handle may be
/// used to create senders. After all desired senders are created, the handle
/// can be dropped without affecting the channel.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
///
/// The provided storage must outlive the channel.
///
/// @pre `storage.active()` must be `false`.
template <typename T, uint16_t kCapacity>
std::tuple<MpscChannelHandle<T>, Receiver<T>> CreateMpscChannel(
    ChannelStorage<T, kCapacity>& storage) {
  std::lock_guard lock(static_cast<internal::Channel<T>&>(storage));
  PW_ASSERT(!storage.active_locked());
  storage.ResetLocked();
  return std::make_tuple(MpscChannelHandle<T>(storage), Receiver<T>(storage));
}

/// Creates a dynamically allocated single-producer, multi-consumer channel
/// with a fixed storage capacity. Specify the value type explicitly, as in
/// `CreateSpmcChannel<int>(allocator, 8)`.
///
/// Returns a handle to the channel alongside the sender. The handle may be
/// used to create receivers. After all desired receivers are created, the
/// handle can be dropped without affecting the channel.
///
/// All allocation occurs during the creation of the channel. After this
/// function returns, usage of the channel is guaranteed not to allocate.
/// Returns `std::nullopt` if allocation fails or `capacity` is 0.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
template <typename T>
std::optional<std::tuple<SpmcChannelHandle<T>, Sender<T>>> CreateSpmcChannel(
    Allocator& alloc, uint16_t capacity) {
  auto channel = internal::DynamicChannel<T>::Allocate(alloc, capacity);
  if (channel == nullptr) {
    return std::nullopt;
  }
  std::lock_guard lock(*channel);
  return std::make_tuple(SpmcChannelHandle<T>(*channel), Sender<T>(*channel));
}

/// Creates a single-producer, multi-consumer channel with provided static
/// storage.
///
/// Returns a handle to the channel alongside the sender. The handle may be
/// used to create receivers. After all desired receivers are created, the
/// handle can be dropped without affecting the channel.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
///
/// The provided storage must outlive the channel.
///
/// @pre `storage.active()` must be `false`.
template <typename T, uint16_t kCapacity>
std::tuple<SpmcChannelHandle<T>, Sender<T>> CreateSpmcChannel(
    ChannelStorage<T, kCapacity>& storage) {
  std::lock_guard lock(static_cast<internal::Channel<T>&>(storage));
  PW_ASSERT(!storage.active_locked());
  storage.ResetLocked();
  return std::make_tuple(SpmcChannelHandle<T>(storage), Sender<T>(storage));
}

/// Creates a dynamically allocated single-producer, single-consumer channel
/// with a fixed storage capacity. Specify the value type explicitly, as in
/// `CreateSpscChannel<int>(allocator, 8)`.
///
/// Returns a handle to the channel alongside the sender and receiver. The
/// handle can be used to forcefully close the channel. If that is not
/// required, it can be dropped without affecting the channel.
///
/// All allocation occurs during the creation of the channel. After this
/// function returns, usage of the channel is guaranteed not to allocate.
/// Returns `std::nullopt` if allocation fails or `capacity` is 0.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
template <typename T>
std::optional<std::tuple<SpscChannelHandle<T>, Sender<T>, Receiver<T>>>
CreateSpscChannel(Allocator& alloc, uint16_t capacity) {
  auto channel = internal::DynamicChannel<T>::Allocate(alloc, capacity);
  if (channel == nullptr) {
    return std::nullopt;
  }
  std::lock_guard lock(*channel);
  return std::make_tuple(SpscChannelHandle<T>(*channel),
                         Sender<T>(*channel),
                         Receiver<T>(*channel));
}

/// Creates a single-producer, single-consumer channel with provided static
/// storage.
///
/// Returns a handle to the channel alongside the sender and receiver. The
/// handle can be used to forcefully close the channel. If that is not
/// required, it can be dropped without affecting the channel.
///
/// The channel remains open as long as at least either a handle, or at least
/// one sender and one receiver exist.
///
/// The provided storage must outlive the channel.
///
/// @pre `storage.active()` must be `false`.
template <typename T, uint16_t kCapacity>
std::tuple<SpscChannelHandle<T>, Sender<T>, Receiver<T>> CreateSpscChannel(
    ChannelStorage<T, kCapacity>& storage) {
  std::lock_guard lock(static_cast<internal::Channel<T>&>(storage));
  PW_ASSERT(!storage.active_locked());
  storage.ResetLocked();
  return std::make_tuple(
      SpscChannelHandle<T>(storage), Sender<T>(storage), Receiver<T>(storage));
}

/// @endsubmodule

namespace internal {

inline void BaseChannelFuture::Complete() PW_UNLOCK_FUNCTION(*channel_) {
  // A queued future usually completes after the channel pops and wakes it. It
  // may also complete while still queued, if its task was woken for another
  // reason (e.g. a Select with a timeout) and claimed a slot that was freed for
  // a different future. Remove it from the list in that case.
  core_.Unlist();
  channel_->RemoveRefAndDestroyIfUnreferenced();
  channel_ = nullptr;
}

}  // namespace internal
}  // namespace pw::async2

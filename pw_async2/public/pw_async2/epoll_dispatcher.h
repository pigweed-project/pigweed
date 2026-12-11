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
#include <unordered_map>

#include "pw_assert/assert.h"
#include "pw_async2/dispatcher.h"
#include "pw_async2/runnable_dispatcher.h"
#include "pw_async2/waker.h"
#include "pw_status/status.h"

namespace pw::async2 {

/// @submodule{pw_async2,dispatchers}

/// `RunnableDispatcher` for Linux that uses `epoll` to wait for tasks to wake.
///
/// In addition to running tasks, `EpollDispatcher` can wake tasks when file
/// descriptors become readable or writable, which allows tasks to perform
/// non-blocking I/O without a helper thread. To wait for a file descriptor:
///
/// 1. Put the file descriptor in non-blocking mode (`O_NONBLOCK`) and register
///    it with `NativeRegisterFileDescriptor`.
/// 2. Attempt the `read` or `write`. If it fails with `EAGAIN` or
///    `EWOULDBLOCK`, get the file descriptor's `Waker` from
///    `NativeAddReadWakerForFileDescriptor` or
///    `NativeAddWriteWakerForFileDescriptor`, store it with
///    `PW_ASYNC_STORE_WAKER`, and return `Pending()`.
/// 3. Clear that `Waker` when the `read` or `write` succeeds, and when you
///    stop waiting for it. Otherwise, the dispatcher keeps waking your task
///    whenever the file descriptor is ready.
/// 4. Unregister the file descriptor with `NativeUnregisterFileDescriptor`
///    before you close it.
///
/// @example{pw_async2/examples/epoll_read_test.cc,pw_async2-epoll-read}
///
/// File descriptors are monitored in edge-triggered mode (`EPOLLET`), so wakers
/// are only woken when a file descriptor *becomes* ready. Always attempt the
/// I/O operation before storing a waker, and continue until it would block.
///
/// File descriptor events are only processed while the dispatcher waits for
/// tasks to wake in `RunToCompletion` or `RunForever`. They are not processed
/// by `RunUntilStalled`.
///
/// The `Native*` functions are not thread-safe. Call them from tasks running on
/// this dispatcher, or while the dispatcher is not running.
///
/// Any tasks still registered when the `EpollDispatcher` is destroyed are
/// deregistered.
class EpollDispatcher final : public RunnableDispatcher {
 public:
  /// Creates the dispatcher. Crashes if it cannot create its `epoll` instance
  /// or its wake pipe.
  EpollDispatcher() { PW_ASSERT_OK(NativeInit()); }
  ~EpollDispatcher() override { Terminate(); }

  /// Initializes the dispatcher. The constructor calls it, so do not call it
  /// again.
  Status NativeInit();

  /// The events to monitor for a file descriptor.
  enum FileDescriptorType {
    /// Wake the read waker when the file descriptor is readable, or when its
    /// peer closes the connection.
    kReadable = 1 << 0,
    /// Wake the write waker when the file descriptor is writable.
    kWritable = 1 << 1,
    /// Monitor for both reads and writes.
    kReadWrite = kReadable | kWritable,
  };

  /// Starts monitoring a non-blocking file descriptor for the events specified
  /// by `type`.
  ///
  /// @param[in] fd The non-blocking file descriptor to monitor.
  /// @param[in] type The events to monitor.
  /// @returns
  /// * @OK: The file descriptor is registered.
  /// * @INTERNAL: The file descriptor could not be added to `epoll`. This
  ///   happens if it is already registered or does not support `epoll`.
  Status NativeRegisterFileDescriptor(int fd, FileDescriptorType type);

  /// Stops monitoring a file descriptor and destroys its wakers. This
  /// invalidates the references that `NativeAddReadWakerForFileDescriptor` and
  /// `NativeAddWriteWakerForFileDescriptor` returned for `fd`.
  ///
  /// @param[in] fd The registered file descriptor to remove.
  /// @returns
  /// * @OK: The file descriptor is unregistered.
  /// * @INTERNAL: The file descriptor could not be removed from `epoll`. This
  ///   happens if it was not registered.
  Status NativeUnregisterFileDescriptor(int fd);

  /// Returns the `Waker` that the dispatcher wakes when `fd` becomes readable.
  /// Store a waker in it with `PW_ASYNC_STORE_WAKER`. Only one task may wait to
  /// read from a file descriptor at a time.
  ///
  /// @pre `fd` must be registered as `kReadable` or `kReadWrite`.
  Waker& NativeAddReadWakerForFileDescriptor(int fd) {
    return wakers_[fd].read;
  }

  /// Returns the `Waker` that the dispatcher wakes when `fd` becomes writable.
  /// Store a waker in it with `PW_ASYNC_STORE_WAKER`. Only one task may wait to
  /// write to a file descriptor at a time.
  ///
  /// @pre `fd` must be registered as `kWritable` or `kReadWrite`.
  Waker& NativeAddWriteWakerForFileDescriptor(int fd) {
    return wakers_[fd].write;
  }

 private:
  friend class ::pw::async2::Dispatcher;

  static constexpr size_t kMaxEventsToProcessAtOnce = 5;

  struct ReadWriteWaker {
    Waker read;
    Waker write;
  };

  void DoWake() override;

  void DoWaitForWake() override;

  Status NativeWaitForWake();
  void NativeFindAndWakeFileDescriptor(int fd, FileDescriptorType type);

  int epoll_fd_;
  int notify_fd_;
  int wait_fd_;

  std::unordered_map<int, ReadWriteWaker> wakers_;
};

/// @endsubmodule

}  // namespace pw::async2

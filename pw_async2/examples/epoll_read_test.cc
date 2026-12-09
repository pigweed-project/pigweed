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

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <optional>
#include <thread>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_assert/check.h"
#include "pw_async2/epoll_dispatcher.h"
#include "pw_async2/func_task.h"
#include "pw_async2/future.h"
#include "pw_async2/future_task.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_async2/waker.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

namespace {

// DOCSTAG: [pw_async2-epoll-read]
// Reads a character from a non-blocking file descriptor that is registered with
// an EpollDispatcher. The future must complete or be destroyed before the file
// descriptor is unregistered.
class CharReadFuture {
 public:
  using value_type = pw::Result<char>;

  CharReadFuture() = default;

  CharReadFuture(pw::async2::EpollDispatcher& dispatcher, int fd)
      : dispatcher_(&dispatcher),
        fd_(fd),
        state_(pw::async2::FutureState::kPending) {}

  CharReadFuture(CharReadFuture&& other) noexcept { *this = std::move(other); }

  CharReadFuture& operator=(CharReadFuture&& other) noexcept {
    if (this != &other) {
      StopWaiting();
      dispatcher_ = other.dispatcher_;
      fd_ = other.fd_;
      waiting_ = std::exchange(other.waiting_, false);
      state_ = std::move(other.state_);
    }
    return *this;
  }

  // Destroying the future while it is waiting cancels the read.
  ~CharReadFuture() { StopWaiting(); }

  bool is_pendable() const { return state_.is_pendable(); }
  bool is_complete() const { return state_.is_complete(); }

  pw::async2::Poll<pw::Result<char>> Pend(pw::async2::Context& cx) {
    PW_ASSERT(is_pendable());
    char ch;
    ssize_t bytes;
    do {  // Try again if a signal interrupts the read.
      bytes = read(fd_, &ch, 1);
    } while (bytes == -1 && errno == EINTR);
    if (bytes == 1) {
      StopWaiting();
      state_.MarkComplete();
      return ch;
    }
    if (bytes == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
      StopWaiting();
      state_.MarkComplete();
      return pw::Status::Unavailable();  // Peer closed or I/O error.
    }
    PW_ASYNC_STORE_WAKER(cx, ReadWaker(), "waiting for a character");
    waiting_ = true;
    return pw::async2::Pending();
  }

 private:
  pw::async2::Waker& ReadWaker() {
    return dispatcher_->NativeAddReadWakerForFileDescriptor(fd_);
  }

  // Pend() stores a waker with the dispatcher, where it outlives this future.
  // This future must clear that waker when it completes or is destroyed.
  // Otherwise, the dispatcher keeps waking the task that pended this future,
  // and no other task can wait to read from the file descriptor.
  void StopWaiting() {
    if (std::exchange(waiting_, false)) {
      ReadWaker().Clear();
    }
  }

  pw::async2::EpollDispatcher* dispatcher_ = nullptr;
  int fd_ = -1;
  bool waiting_ = false;  // Whether this future stored the read waker.
  pw::async2::FutureState state_;
};

static_assert(pw::async2::Future<CharReadFuture>);
// DOCSTAG: [pw_async2-epoll-read]

class NonBlockingSocketPair {
 public:
  NonBlockingSocketPair() {
    PW_CHECK_INT_EQ(socketpair(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK, 0, fds_),
                    0);
  }

  ~NonBlockingSocketPair() {
    CloseRead();
    CloseWrite();
  }

  int read_fd() const { return fds_[0]; }
  int write_fd() const { return fds_[1]; }

  void CloseRead() {
    if (fds_[0] != -1) {
      close(fds_[0]);
      fds_[0] = -1;
    }
  }

  void CloseWrite() {
    if (fds_[1] != -1) {
      close(fds_[1]);
      fds_[1] = -1;
    }
  }

 private:
  int fds_[2] = {-1, -1};
};

TEST(EpollReadExample, WakesWhenSocketBecomesReadable) {
  NonBlockingSocketPair sockets;
  pw::async2::EpollDispatcher dispatcher;
  ASSERT_EQ(dispatcher.NativeRegisterFileDescriptor(
                sockets.read_fd(), pw::async2::EpollDispatcher::kReadable),
            pw::OkStatus());

  pw::async2::FutureTask task(CharReadFuture(dispatcher, sockets.read_fd()));
  dispatcher.Post(task);

  // Socket is empty; RunUntilStalled observes EAGAIN and stores the read waker.
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  std::thread writer([fd = sockets.write_fd()] {
    const char kByte = 'z';
    PW_CHECK_INT_EQ(write(fd, &kByte, 1), 1);
  });

  dispatcher.RunToCompletion();
  writer.join();

  ASSERT_EQ(task.value().status(), pw::OkStatus());
  EXPECT_EQ(*task.value(), 'z');
  EXPECT_EQ(dispatcher.NativeUnregisterFileDescriptor(sockets.read_fd()),
            pw::OkStatus());
}

TEST(EpollReadExample, ReturnsUnavailableWhenPeerClosesConnection) {
  NonBlockingSocketPair sockets;
  pw::async2::EpollDispatcher dispatcher;
  ASSERT_EQ(dispatcher.NativeRegisterFileDescriptor(
                sockets.read_fd(), pw::async2::EpollDispatcher::kReadable),
            pw::OkStatus());

  pw::async2::FutureTask task(CharReadFuture(dispatcher, sockets.read_fd()));
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  std::thread closer([&sockets] { sockets.CloseWrite(); });
  dispatcher.RunToCompletion();
  closer.join();

  EXPECT_EQ(task.value().status(), pw::Status::Unavailable());
  EXPECT_EQ(dispatcher.NativeUnregisterFileDescriptor(sockets.read_fd()),
            pw::OkStatus());
}

// Starts with a CharReadFuture that is waiting for a character. The task that
// pends the future also waits for something else, so it stays registered after
// the future completes or is destroyed.
class WaitingCharReadFuture : public ::testing::Test {
 protected:
  void SetUp() override {
    ASSERT_EQ(dispatcher_.NativeRegisterFileDescriptor(
                  sockets_.read_fd(), pw::async2::EpollDispatcher::kReadable),
              pw::OkStatus());
    future_.emplace(dispatcher_, sockets_.read_fd());
    dispatcher_.Post(task_);
    ASSERT_TRUE(dispatcher_.RunUntilStalled());
    ASSERT_FALSE(read_waker().IsEmpty());
  }

  void TearDown() override {
    task_.Deregister();
    future_.reset();
    EXPECT_EQ(dispatcher_.NativeUnregisterFileDescriptor(sockets_.read_fd()),
              pw::OkStatus());
  }

  // The waker that the dispatcher wakes when the socket becomes readable.
  pw::async2::Waker& read_waker() {
    return dispatcher_.NativeAddReadWakerForFileDescriptor(sockets_.read_fd());
  }

  NonBlockingSocketPair sockets_;
  pw::async2::EpollDispatcher dispatcher_;
  std::optional<CharReadFuture> future_;
  pw::async2::Waker other_waker_;

 private:
  pw::async2::Poll<> PendFutureThenWait(pw::async2::Context& cx) {
    if (future_.has_value() && future_->is_pendable()) {
      future_->Pend(cx).IgnorePoll();
    }
    PW_ASYNC_STORE_WAKER(cx, other_waker_, "waiting for something else");
    return pw::async2::Pending();
  }

  pw::async2::FuncTask<> task_{
      [this](pw::async2::Context& cx) { return PendFutureThenWait(cx); }};
};

TEST_F(WaitingCharReadFuture, StopsWaitingWhenComplete) {
  const char kByte = 'z';
  ASSERT_EQ(write(sockets_.write_fd(), &kByte, 1), 1);
  other_waker_.Wake();  // Runs the task, which reads the character.
  EXPECT_TRUE(dispatcher_.RunUntilStalled());

  EXPECT_TRUE(future_->is_complete());
  EXPECT_TRUE(read_waker().IsEmpty());
}

TEST_F(WaitingCharReadFuture, StopsWaitingWhenDestroyed) {
  future_.reset();
  EXPECT_TRUE(read_waker().IsEmpty());
}

TEST_F(WaitingCharReadFuture, StopsWaitingWhenAssignedOver) {
  *future_ = CharReadFuture();
  EXPECT_TRUE(read_waker().IsEmpty());
}

TEST_F(WaitingCharReadFuture, KeepsWaitingWhenMoved) {
  CharReadFuture moved(std::move(*future_));
  future_.reset();  // Destroys the moved-from future.
  EXPECT_FALSE(read_waker().IsEmpty());
}

}  // namespace

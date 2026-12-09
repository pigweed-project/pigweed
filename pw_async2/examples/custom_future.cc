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

#include <mutex>
#include <optional>
#include <utility>

#include "pw_assert/check.h"
#include "pw_async2/basic_dispatcher.h"
#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/func_task.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_digital_io/digital_io.h"
#include "pw_sync/interrupt_spin_lock.h"
#include "pw_sync/lock_annotations.h"
#include "pw_unit_test/framework.h"

namespace {

// DOCSTAG: [pw_async2-examples-custom-future]
class ButtonReceiver;

// A future that completes when a button is pressed. Call
// ButtonReceiver::WaitForPress() to get one.
//
// A ButtonFuture refers to its ButtonReceiver until it completes or is
// destroyed, so the ButtonReceiver must outlive it.
class ButtonFuture {
 public:
  // All futures must define `value_type` as the return type from `Pend()`.
  using value_type = void;

  // Futures must be default constructible.
  constexpr ButtonFuture() = default;

  // The move operations and the destructor change the receiver's list of
  // futures, so they hold the receiver's lock.
  ButtonFuture(ButtonFuture&& other) noexcept { *this = std::move(other); }
  ButtonFuture& operator=(ButtonFuture&& other) noexcept;
  ~ButtonFuture() { StopWaiting(); }

  // Polls the future to see if the button has been pressed.
  pw::async2::Poll<> Pend(pw::async2::Context& cx);

  bool is_pendable() const { return core_.is_pendable(); }
  bool is_complete() const { return core_.is_complete(); }

 private:
  friend class ButtonReceiver;
  friend class pw::async2::FutureCore;

  // Provide a descriptive reason which can be used to debug blocked tasks.
  static constexpr const char kWaitReason[] = "Waiting for button press";

  // Private constructor used by ButtonReceiver.
  explicit ButtonFuture(ButtonReceiver& receiver)
      : receiver_(&receiver), core_(pw::async2::FutureState::kPending) {}

  // Callback invoked by FutureCore::DoPend.
  pw::async2::Poll<> DoPend(pw::async2::Context&) {
    if (core_.is_ready()) {
      return pw::async2::Ready();
    }
    return pw::async2::Pending();
  }

  // Removes this future from the receiver's list.
  void StopWaiting();

  // The receiver that this future waits on. Null if the future is empty or
  // complete.
  ButtonReceiver* receiver_ = nullptr;
  pw::async2::FutureCore core_;
};

static_assert(pw::async2::Future<ButtonFuture>);

class ButtonReceiver {
 public:
  explicit ButtonReceiver(pw::digital_io::DigitalInterrupt& line)
      : line_(line) {
    PW_CHECK_OK(line_.SetInterruptHandler(
        pw::digital_io::InterruptTrigger::kActivatingEdge,
        [this](pw::digital_io::State) { HandleInterrupt(); }));
    PW_CHECK_OK(line_.EnableInterruptHandler());
  }

  // Futures must not outlive the receiver.
  ~ButtonReceiver() {
    PW_CHECK_OK(line_.DisableInterruptHandler());
    PW_CHECK_OK(line_.ClearInterruptHandler());
    std::lock_guard lock(lock_);
    PW_CHECK(list_.empty(), "A ButtonFuture outlived its ButtonReceiver");
  }

  // Returns a future that completes when the button is pressed. Only one
  // future can wait at a time.
  ButtonFuture WaitForPress() {
    ButtonFuture future(*this);
    {
      std::lock_guard lock(lock_);
      list_.PushRequireEmpty(future);
    }
    return future;
  }

 private:
  friend class ButtonFuture;

  // Executed in interrupt context.
  void HandleInterrupt() {
    std::lock_guard lock(lock_);
    // If a future is waiting, mark it ready and wake its task. The future stays
    // in the list until it completes, so that ~ButtonReceiver can check that no
    // future still refers to the receiver.
    if (!list_.empty() && !list_.front().core_.is_ready()) {
      list_.front().core_.WakeAndMarkReady();
    }
  }

  pw::digital_io::DigitalInterrupt& line_;
  pw::sync::InterruptSpinLock lock_;
  pw::async2::FutureList<&ButtonFuture::core_> list_ PW_GUARDED_BY(lock_);
};

ButtonFuture& ButtonFuture::operator=(ButtonFuture&& other) noexcept {
  if (this != &other) {
    StopWaiting();
    if (other.receiver_ == nullptr) {
      core_ = std::move(other.core_);
    } else {
      std::lock_guard lock(other.receiver_->lock_);
      core_ = std::move(other.core_);  // Takes other's place in the list.
      receiver_ = std::exchange(other.receiver_, nullptr);
    }
  }
  return *this;
}

pw::async2::Poll<> ButtonFuture::Pend(pw::async2::Context& cx) {
  PW_CHECK(is_pendable());
  // Hold the lock while checking for a press and storing the waker. Otherwise,
  // a press between the two would not wake the task.
  std::lock_guard lock(receiver_->lock_);
  pw::async2::Poll<> poll = core_.DoPend(*this, cx);
  if (poll.IsReady()) {
    core_.Unlist();
    receiver_ = nullptr;
  }
  return poll;
}

void ButtonFuture::StopWaiting() {
  if (receiver_ != nullptr) {
    std::lock_guard lock(receiver_->lock_);
    core_.Reset();
    receiver_ = nullptr;
  }
}
// DOCSTAG: [pw_async2-examples-custom-future]

// DOCSTAG: [pw_async2-examples-future-list]
class MyFuture {
 public:
  // Future API: value_type, Pend(), is_completed()

 private:
  friend class MyFutureProvider;

  void Resolve(int) { /* ... */ }

  // The FutureCore is a member of the future.
  pw::async2::FutureCore core_;
};

class MyFutureProvider {
 public:
  MyFuture Get() {
    MyFuture future;
    std::lock_guard lock(lock_);
    futures_.Push(future);
    return future;
  }

  void ResolveOne() {
    std::lock_guard lock(lock_);
    // Pop the future from the list as a MyFuture&.
    futures_.Pop().Resolve(123);
  }

 private:
  pw::sync::InterruptSpinLock lock_;

  // FutureList is declared with a pointer to the future type's FutureCore.
  pw::async2::FutureList<&MyFuture::core_> futures_ PW_GUARDED_BY(lock_);
};
// DOCSTAG: [pw_async2-examples-future-list]

class DigitalInterruptMock : public pw::digital_io::DigitalInterrupt {
 public:
  DigitalInterruptMock() = default;

  void Trigger() {
    if (handler_) {
      handler_(pw::digital_io::State::kActive);
    }
  }

 private:
  pw::Status DoEnable(bool) override { return pw::OkStatus(); }

  pw::Status DoSetInterruptHandler(
      pw::digital_io::InterruptTrigger,
      pw::digital_io::InterruptHandler&& handler) override {
    handler_ = std::move(handler);
    return pw::OkStatus();
  }

  pw::Status DoEnableInterruptHandler(bool) override { return pw::OkStatus(); }

  pw::digital_io::InterruptHandler handler_;
};

TEST(CustomFuture, CompilesAndRuns) {
  pw::async2::BasicDispatcher dispatcher;
  DigitalInterruptMock line;

  ButtonReceiver receiver(line);
  ButtonFuture future = receiver.WaitForPress();

  pw::async2::FuncTask function_task([&future](pw::async2::Context& cx) {
    return future.Pend(cx).Readiness();
  });

  dispatcher.Post(function_task);

  dispatcher.RunUntilStalled();

  // Simulate button press.
  line.Trigger();

  dispatcher.RunToCompletion();
}

class ButtonFutureTest : public ::testing::Test {
 protected:
  pw::async2::Poll<> PendFuture(ButtonFuture& future) {
    return dispatcher_.RunInTaskUntilStalled(future);
  }

  pw::async2::DispatcherForTest dispatcher_;
  DigitalInterruptMock line_;
  std::optional<ButtonReceiver> receiver_{std::in_place, line_};
};

TEST_F(ButtonFutureTest, CompletesWhenPressed) {
  ButtonFuture future = receiver_->WaitForPress();
  EXPECT_EQ(PendFuture(future), pw::async2::Pending());

  line_.Trigger();
  EXPECT_EQ(PendFuture(future), pw::async2::Ready());
  EXPECT_TRUE(future.is_complete());
}

TEST_F(ButtonFutureTest, CompletesIfPressedBeforeFirstPend) {
  ButtonFuture future = receiver_->WaitForPress();
  line_.Trigger();
  EXPECT_EQ(PendFuture(future), pw::async2::Ready());
}

TEST_F(ButtonFutureTest, DestroyedWhilePending) {
  {
    ButtonFuture future = receiver_->WaitForPress();
    EXPECT_EQ(PendFuture(future), pw::async2::Pending());
  }

  // The receiver is free to return another future.
  ButtonFuture future = receiver_->WaitForPress();
  line_.Trigger();
  EXPECT_EQ(PendFuture(future), pw::async2::Ready());
}

TEST_F(ButtonFutureTest, AssignedOverWhilePending) {
  ButtonFuture future = receiver_->WaitForPress();
  EXPECT_EQ(PendFuture(future), pw::async2::Pending());
  future = ButtonFuture();
  EXPECT_FALSE(future.is_pendable());

  future = receiver_->WaitForPress();
  line_.Trigger();
  EXPECT_EQ(PendFuture(future), pw::async2::Ready());
}

TEST_F(ButtonFutureTest, MovedWhilePending) {
  ButtonFuture future = receiver_->WaitForPress();
  EXPECT_EQ(PendFuture(future), pw::async2::Pending());

  ButtonFuture moved(std::move(future));
  EXPECT_FALSE(future.is_pendable());  // NOLINT(bugprone-use-after-move)
  EXPECT_FALSE(future.is_complete());  // NOLINT(bugprone-use-after-move)

  line_.Trigger();
  EXPECT_EQ(PendFuture(moved), pw::async2::Ready());
}

TEST_F(ButtonFutureTest, CompleteFutureMayOutliveReceiver) {
  ButtonFuture future = receiver_->WaitForPress();
  line_.Trigger();
  EXPECT_EQ(PendFuture(future), pw::async2::Ready());

  receiver_.reset();
  EXPECT_TRUE(future.is_complete());
}

TEST(FutureList, Compiles) {
  MyFutureProvider provider;
  MyFuture future = provider.Get();
  provider.ResolveOne();
}

}  // namespace

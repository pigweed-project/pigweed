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

#include "pw_async2/oneshot.h"

#include <optional>
#include <utility>

#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/func_task.h"
#include "pw_async2/join.h"
#include "pw_async2/waker.h"
#include "pw_compilation_testing/negative_compilation.h"
#include "pw_polyfill/language_feature_macros.h"
#include "pw_status/status.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::Status;
using pw::async2::Context;
using pw::async2::CreateInlineOneshot;
using pw::async2::DispatcherForTest;
using pw::async2::FuncTask;
using pw::async2::Future;
using pw::async2::InlineOneshotReceiveFuture;
using pw::async2::InlineOneshotReceiver;
using pw::async2::InlineOneshotSender;
using pw::async2::Join;
using pw::async2::Pending;
using pw::async2::Poll;
using pw::async2::Ready;

struct MoveOnlyInt {
  explicit MoveOnlyInt(int v) : value(v) {}
  MoveOnlyInt(const MoveOnlyInt&) = delete;
  MoveOnlyInt& operator=(const MoveOnlyInt&) = delete;
  MoveOnlyInt(MoveOnlyInt&& other) noexcept
      : value(std::exchange(other.value, -1)) {}
  MoveOnlyInt& operator=(MoveOnlyInt&& other) noexcept {
    value = std::exchange(other.value, -1);
    return *this;
  }
  int value;
};

struct PairPayload {
  PairPayload(int a_in, int b_in) : a(a_in), b(b_in) {}
  int a;
  int b;
};

struct ReentrantPayload {
  int* live_count;
  InlineOneshotSender<int>* nested_sender;
  int value;
  ReentrantPayload(int* count, InlineOneshotSender<int>* nested, int v)
      : live_count(count), nested_sender(nested), value(v) {
    ++(*live_count);
  }
  ReentrantPayload(const ReentrantPayload&) = delete;
  ReentrantPayload& operator=(const ReentrantPayload&) = delete;
  ReentrantPayload(ReentrantPayload&& o) noexcept
      : live_count(std::exchange(o.live_count, nullptr)),
        nested_sender(o.nested_sender),
        value(o.value) {}
  ReentrantPayload& operator=(ReentrantPayload&&) = delete;
  ~ReentrantPayload() {
    if (live_count != nullptr) {
      --(*live_count);
      nested_sender->Send(value);
    }
  }
};

// Receiver is a channel handle, NOT a Future; Receive() returns a Future.
static_assert(!Future<InlineOneshotReceiver<int>>);
static_assert(Future<InlineOneshotReceiveFuture<int>>);
static_assert(Future<InlineOneshotReceiveFuture<MoveOnlyInt>>);

TEST(InlineOneshot, DefaultConstructedHandlesAreEmpty) {
  PW_CONSTINIT static InlineOneshotSender<int> empty_tx;
  PW_CONSTINIT static InlineOneshotReceiver<int> empty_rx;
  PW_CONSTINIT static InlineOneshotReceiveFuture<int> empty_fut;

  EXPECT_FALSE(empty_tx.is_open());
  EXPECT_FALSE(empty_tx.Send(1));
  EXPECT_FALSE(empty_rx.is_open());
  EXPECT_EQ(empty_rx.TryReceive().status(), Status::FailedPrecondition());
  EXPECT_FALSE(empty_fut.is_pendable());
  EXPECT_FALSE(empty_fut.is_complete());
}

TEST(InlineOneshot, ReceiveTransfersOwnershipAndCanOutliveReceiver) {
  DispatcherForTest dispatcher;
  InlineOneshotSender<int> tx;
  InlineOneshotReceiveFuture<int> fut;
  {
    auto pair = CreateInlineOneshot<int>();
    tx = std::move(pair.first);
    fut = pair.second.Receive();
    EXPECT_FALSE(pair.second.is_open());
    EXPECT_EQ(pair.second.TryReceive().status(), Status::FailedPrecondition());
  }
  // Receiver is now destroyed, while `fut` and `tx` remain linked.
  EXPECT_TRUE(tx.is_open());
  EXPECT_TRUE(fut.is_pendable());

  auto moved_fut = std::move(fut);
  std::optional<int> received;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = moved_fut.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  EXPECT_TRUE(tx.Send(42));
  EXPECT_FALSE(tx.Send(99));
  dispatcher.RunToCompletion();
  EXPECT_EQ(received, 42);
  EXPECT_TRUE(moved_fut.is_complete());
  EXPECT_FALSE(moved_fut.is_pendable());
}

TEST(InlineOneshot, SecondReceiveOnConsumedReceiverResolvesNullopt) {
  DispatcherForTest dispatcher;
  auto [tx, rx] = CreateInlineOneshot<int>();
  auto first_fut = rx.Receive();
  auto second_fut = rx.Receive();
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(second_fut),
            Poll<std::optional<int>>(std::nullopt));
  EXPECT_TRUE(tx.Send(7));
  EXPECT_EQ(dispatcher.RunInTaskUntilStalled(first_fut),
            Poll<std::optional<int>>(7));
}

TEST(InlineOneshot, SendBeforeReceiveDeliversValue) {
  DispatcherForTest dispatcher;
  auto [tx, rx] = CreateInlineOneshot<MoveOnlyInt>();
  EXPECT_TRUE(tx.Emplace(99));
  EXPECT_TRUE(rx.is_open());
  auto fut = rx.Receive();
  auto poll = dispatcher.RunInTaskUntilStalled(fut);
  ASSERT_TRUE(poll.IsReady());
  ASSERT_TRUE(poll->has_value());
  EXPECT_EQ((*poll)->value, 99);
}

TEST(InlineOneshot, DroppingReceiveFutureDisconnectsSender) {
  auto [tx, rx] = CreateInlineOneshot<int>();
  {
    auto fut = rx.Receive();
    EXPECT_TRUE(tx.is_open());
  }
  EXPECT_FALSE(tx.is_open());
  EXPECT_FALSE(tx.Send(1));
}

TEST(InlineOneshot, SenderCloseWakesPendingReceiveFutureWithNullopt) {
  DispatcherForTest dispatcher;
  auto [tx, rx] = CreateInlineOneshot<int>();
  auto fut = rx.Receive();
  std::optional<int> received = 123;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = fut.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  tx.Close();
  dispatcher.RunToCompletion();
  EXPECT_EQ(received, std::nullopt);
  EXPECT_TRUE(fut.is_complete());
}

TEST(InlineOneshot, SenderDropWakesPendingReceiveFutureWithNullopt) {
  DispatcherForTest dispatcher;
  InlineOneshotReceiveFuture<int> fut;
  std::optional<int> received = 123;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = fut.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  {
    auto [tx, rx] = CreateInlineOneshot<int>();
    fut = rx.Receive();
    dispatcher.Post(task);
    EXPECT_TRUE(dispatcher.RunUntilStalled());
  }
  dispatcher.RunToCompletion();
  EXPECT_EQ(received, std::nullopt);
  EXPECT_TRUE(fut.is_complete());
}

TEST(InlineOneshot, MovingActiveReceiveFuturePreservesWaker) {
  DispatcherForTest dispatcher;
  auto [tx, rx] = CreateInlineOneshot<int>();
  auto fut1 = rx.Receive();
  InlineOneshotReceiveFuture<int> fut2;
  bool use_second = false;
  std::optional<int> received;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto& active = use_second ? fut2 : fut1;
    auto poll = active.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  fut2 = std::move(fut1);
  use_second = true;
  EXPECT_FALSE(fut1.is_pendable());  // NOLINT(bugprone-use-after-move)
  EXPECT_TRUE(fut2.is_pendable());

  EXPECT_TRUE(tx.Send(55));
  dispatcher.RunToCompletion();
  EXPECT_EQ(received, 55);
}

TEST(InlineOneshot, MoveAssigningOverActiveReceiveFutureCancelsPrevious) {
  DispatcherForTest dispatcher;
  auto [tx1, rx1] = CreateInlineOneshot<int>();
  auto [tx2, rx2] = CreateInlineOneshot<int>();
  auto fut = rx1.Receive();
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = fut.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  EXPECT_TRUE(tx1.is_open());

  fut = rx2.Receive();
  EXPECT_FALSE(tx1.is_open());
  EXPECT_TRUE(tx2.is_open());

  fut = {};
  EXPECT_FALSE(tx2.is_open());
  EXPECT_FALSE(fut.is_pendable());
  EXPECT_FALSE(fut.is_complete());
  task.Deregister();
}

TEST(InlineOneshot, MoveAssigningOverOpenSenderClosesPrevious) {
  DispatcherForTest dispatcher;
  auto [tx1, rx1] = CreateInlineOneshot<int>();
  auto [tx2, rx2] = CreateInlineOneshot<int>();
  auto fut1 = rx1.Receive();
  std::optional<int> received = 1;
  FuncTask task([&](Context& cx) -> Poll<> {
    auto poll = fut1.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  tx1 = std::move(tx2);
  dispatcher.RunToCompletion();
  EXPECT_EQ(received, std::nullopt);
  EXPECT_TRUE(tx1.Send(88));
  PW_TEST_ASSERT_OK_AND_ASSIGN(int value, rx2.TryReceive());
  EXPECT_EQ(value, 88);
}

TEST(InlineOneshot, MoveAssigningOverOpenReceiverClosesPrevious) {
  auto [tx1, rx1] = CreateInlineOneshot<int>();
  auto [tx2, rx2] = CreateInlineOneshot<int>();
  rx1 = std::move(rx2);
  EXPECT_FALSE(tx1.is_open());
  EXPECT_TRUE(tx2.is_open());
  EXPECT_TRUE(tx2.Send(33));
  PW_TEST_ASSERT_OK_AND_ASSIGN(int value, rx1.TryReceive());
  EXPECT_EQ(value, 33);
}

TEST(InlineOneshot, SpuriousPollRemainsPending) {
  DispatcherForTest dispatcher;
  auto [tx, rx] = CreateInlineOneshot<int>();
  auto fut = rx.Receive();
  pw::async2::Waker spurious_waker;
  int polls = 0;
  std::optional<int> received;
  FuncTask task([&](Context& cx) -> Poll<> {
    ++polls;
    auto poll = fut.Pend(cx);
    if (poll.IsPending()) {
      if (polls == 1) {
        PW_ASYNC_STORE_WAKER(cx, spurious_waker, "SpuriousPoll");
      } else {
        spurious_waker.Clear();
      }
      return Pending();
    }
    received = *poll;
    return Ready();
  });
  dispatcher.Post(task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  EXPECT_EQ(polls, 1);

  spurious_waker.Wake();
  EXPECT_TRUE(dispatcher.RunUntilStalled());
  EXPECT_EQ(polls, 2);

  EXPECT_TRUE(tx.Send(11));
  dispatcher.RunToCompletion();
  EXPECT_EQ(polls, 3);
  EXPECT_EQ(received, 11);
}

TEST(InlineOneshot, EmplaceConstructsInPlace) {
  auto [tx, rx] = CreateInlineOneshot<PairPayload>();
  EXPECT_TRUE(tx.Emplace(3, 4));
  PW_TEST_ASSERT_OK_AND_ASSIGN(PairPayload p, rx.TryReceive());
  EXPECT_EQ(p.a, 3);
  EXPECT_EQ(p.b, 4);
}

TEST(InlineOneshot, ReentrantDestructorDoesNotDeadlock) {
  auto [nested_tx, nested_rx] = CreateInlineOneshot<int>();
  int live = 0;
  {
    auto [rtx, rrx] = CreateInlineOneshot<ReentrantPayload>();
    auto rfut = rrx.Receive();
    EXPECT_TRUE(rtx.Emplace(&live, &nested_tx, 77));
    EXPECT_EQ(live, 1);
  }
  EXPECT_EQ(live, 0);
  PW_TEST_ASSERT_OK_AND_ASSIGN(int nested_val, nested_rx.TryReceive());
  EXPECT_EQ(nested_val, 77);
}

TEST(InlineOneshot, TryReceiveStatusPayloadDistinguishesErrors) {
  auto [tx, rx] = CreateInlineOneshot<Status>();
  EXPECT_EQ(rx.TryReceive().status(), Status::Unavailable());
  EXPECT_TRUE(tx.Send(Status::DataLoss()));
  auto r = rx.TryReceive();
  PW_TEST_ASSERT_OK(r.status());
  EXPECT_EQ(*r, Status::DataLoss());
  EXPECT_EQ(rx.TryReceive().status(), Status::FailedPrecondition());
}

TEST(InlineOneshot, ReceiverCloseDisconnectsSender) {
  auto [tx, rx] = CreateInlineOneshot<int>();
  rx.Close();
  EXPECT_FALSE(rx.is_open());
  EXPECT_FALSE(tx.is_open());
  EXPECT_FALSE(tx.Send(1));
  EXPECT_EQ(rx.TryReceive().status(), Status::FailedPrecondition());
}

TEST(InlineOneshot, ReceiverCloseDestroysUnconsumedPayload) {
  auto [nested_tx, nested_rx] = CreateInlineOneshot<int>();
  int live = 0;
  auto [rtx, rrx] = CreateInlineOneshot<ReentrantPayload>();
  EXPECT_TRUE(rtx.Emplace(&live, &nested_tx, 84));
  EXPECT_EQ(live, 1);

  rrx.Close();
  EXPECT_EQ(live, 0);
  EXPECT_FALSE(rrx.is_open());
  EXPECT_EQ(rrx.TryReceive().status(), Status::FailedPrecondition());
  PW_TEST_ASSERT_OK_AND_ASSIGN(int nested_val, nested_rx.TryReceive());
  EXPECT_EQ(nested_val, 84);
}

TEST(InlineOneshot, TryReceiveAfterSenderCloseReturnsFailedPrecondition) {
  auto [tx, rx] = CreateInlineOneshot<int>();
  tx.Close();
  EXPECT_FALSE(rx.is_open());
  EXPECT_EQ(rx.TryReceive().status(), Status::FailedPrecondition());
  EXPECT_EQ(rx.TryReceive().status(), Status::FailedPrecondition());
}

TEST(InlineOneshot, JoinSuspendsAndWakes) {
  DispatcherForTest dispatcher;
  auto [t1, r1] = CreateInlineOneshot<int>();
  auto [t2, r2] = CreateInlineOneshot<int>();
  auto join = Join(r1.Receive(), r2.Receive());
  std::optional<int> v1;
  std::optional<int> v2;
  FuncTask join_task([&](Context& cx) -> Poll<> {
    auto poll = join.Pend(cx);
    if (poll.IsPending()) {
      return Pending();
    }
    v1 = std::get<0>(*poll);
    v2 = std::get<1>(*poll);
    return Ready();
  });
  dispatcher.Post(join_task);
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_TRUE(t1.Send(10));
  EXPECT_TRUE(dispatcher.RunUntilStalled());

  EXPECT_TRUE(t2.Send(20));
  dispatcher.RunToCompletion();
  EXPECT_EQ(v1, 10);
  EXPECT_EQ(v2, 20);
}

#if PW_NC_TEST(InlineOneshotRejectsReferenceType)
PW_NC_EXPECT("does not support reference types");
void ShouldRejectReferenceType() {
  [[maybe_unused]] InlineOneshotSender<int&> tx;
}
#elif PW_NC_TEST(InlineOneshotRejectsSenderHandlePayload)
PW_NC_EXPECT("cannot hold an InlineOneshot handle");
void ShouldRejectSenderHandlePayload() {
  [[maybe_unused]] InlineOneshotSender<InlineOneshotSender<int>> tx;
}
#elif PW_NC_TEST(InlineOneshotRejectsReceiverHandlePayload)
PW_NC_EXPECT("cannot hold an InlineOneshot handle");
void ShouldRejectReceiverHandlePayload() {
  [[maybe_unused]] InlineOneshotReceiver<InlineOneshotReceiver<int>> rx;
}
#elif PW_NC_TEST(InlineOneshotRejectsReceiveFuturePayload)
PW_NC_EXPECT("cannot hold an InlineOneshot handle");
void ShouldRejectReceiveFuturePayload() {
  [[maybe_unused]] InlineOneshotReceiveFuture<InlineOneshotReceiveFuture<int>>
      fut;
}
#endif  // PW_NC_TEST

}  // namespace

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

#include <atomic>
#include <optional>
#include <utility>

#include "pw_async2/dispatcher_for_test.h"
#include "pw_async2/func_task.h"
#include "pw_async2/oneshot.h"
#include "pw_thread/test_thread_context.h"
#include "pw_thread/thread.h"
#include "pw_thread/yield.h"
#include "pw_unit_test/framework.h"

namespace {

using pw::async2::Context;
using pw::async2::CreateInlineOneshot;
using pw::async2::DispatcherForTest;
using pw::async2::FuncTask;
using pw::async2::Pending;
using pw::async2::Poll;
using pw::async2::Ready;

#if PW_THREAD_JOINING_ENABLED

TEST(InlineOneshotThread, SendRacesWithReceiveHandoffMoveAndDrop) {
  constexpr int kIterations = 50;
  for (int i = 0; i < kIterations; ++i) {
    auto pair = CreateInlineOneshot<int>();
    auto& rx = pair.second;
    struct SenderState {
      pw::async2::InlineOneshotSender<int>& tx;
      int value;
      std::atomic<bool> go{false};
      std::atomic<bool> sent{false};
    } state{pair.first, i};
    pw::thread::test::TestThreadContext ctx;
    pw::Thread sender_thread(ctx.options(), [&state] {
      while (!state.go.load(std::memory_order_acquire)) {
        pw::this_thread::yield();
      }
      state.sent.store(state.tx.Send(state.value), std::memory_order_release);
    });

    state.go.store(true, std::memory_order_release);
    auto fut = rx.Receive();
    auto moved_fut = std::move(fut);
    if ((i % 2) == 0) {
      {
        auto to_drop = std::move(moved_fut);
      }
      sender_thread.join();
    } else {
      DispatcherForTest dispatcher;
      dispatcher.AllowBlocking();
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
      dispatcher.RunToCompletion();
      sender_thread.join();
      EXPECT_TRUE(state.sent.load(std::memory_order_acquire));
      EXPECT_EQ(received, i);
    }
  }
}

#endif  // PW_THREAD_JOINING_ENABLED

}  // namespace

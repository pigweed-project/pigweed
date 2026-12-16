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

#include "chre/platform/system_timer.h"

#include <atomic>
#include <optional>

#include "chre/util/time.h"
#include "pw_sync/thread_notification.h"
#include "pw_unit_test/framework.h"

namespace chre {
namespace {

// Immediate expiration delay used to exercise callback/destruction races.
constexpr Nanoseconds kZeroDelayNs(0);

// Short 1 ms delay used for basic one-shot fire tests.
constexpr Nanoseconds kShortDelayNs(1'000'000);

// Far-future 60 s delay that will not expire during test execution.
constexpr Nanoseconds kFarFutureDelayNs(60'000'000'000);

// Number of iterations to exercise callback/destruction interleavings while
// keeping runtime short under sanitizers.
constexpr int kStressIterations = 100;

// Static storage is used for SystemTimer instances and callback contexts so
// timer callbacks (which may execute from an ISR or separate timer thread)
// never access the test thread's stack on strict-MPU targets.

TEST(SystemTimerTest, UninitializedSetAndCancelFail) {
  static std::optional<SystemTimer> timer;
  timer.emplace();
  EXPECT_FALSE(timer->isActive());
  EXPECT_FALSE(timer->set([](void*) {}, nullptr, kShortDelayNs));
  EXPECT_FALSE(timer->cancel());
  EXPECT_FALSE(timer->isActive());
  timer.reset();
}

TEST(SystemTimerTest, FireOnceAndClearActive) {
  struct Context {
    pw::sync::ThreadNotification fired;
    std::atomic<int> count{0};
  };
  static std::optional<Context> ctx;
  static std::optional<SystemTimer> timer;
  ctx.emplace();
  timer.emplace();

  ASSERT_TRUE(timer->init());
  EXPECT_FALSE(timer->isActive());

  ASSERT_TRUE(timer->set(
      [](void* data) {
        auto* c = static_cast<Context*>(data);
        c->count.fetch_add(1, std::memory_order_relaxed);
        c->fired.release();
      },
      &(*ctx),
      kShortDelayNs));
  ctx->fired.acquire();
  EXPECT_EQ(ctx->count.load(std::memory_order_relaxed), 1);
  EXPECT_FALSE(timer->isActive());

  timer.reset();
  ctx.reset();
}

TEST(SystemTimerTest, CancelActiveAndInactiveTimer) {
  static std::optional<SystemTimer> timer;
  timer.emplace();
  ASSERT_TRUE(timer->init());

  ASSERT_TRUE(timer->set([](void*) {}, nullptr, kFarFutureDelayNs));
  EXPECT_TRUE(timer->isActive());
  EXPECT_TRUE(timer->cancel());
  EXPECT_FALSE(timer->isActive());
  EXPECT_FALSE(timer->cancel());
  timer.reset();
}

TEST(SystemTimerTest, ReentrantSetFromCallback) {
  struct Context {
    SystemTimer* timer = nullptr;
    pw::sync::ThreadNotification second_fired;
    std::atomic<int> fire_count{0};
    std::atomic<bool> rearm_succeeded{false};
  };
  static std::optional<Context> ctx;
  static std::optional<SystemTimer> timer;
  ctx.emplace();
  timer.emplace();
  ctx->timer = &(*timer);
  ASSERT_TRUE(timer->init());

  ASSERT_TRUE(timer->set(
      [](void* data) {
        auto* c = static_cast<Context*>(data);
        c->fire_count.fetch_add(1, std::memory_order_relaxed);
        bool ok = c->timer->set(
            [](void* inner) {
              auto* ic = static_cast<Context*>(inner);
              ic->fire_count.fetch_add(1, std::memory_order_relaxed);
              ic->second_fired.release();
            },
            c,
            kZeroDelayNs);
        c->rearm_succeeded.store(ok, std::memory_order_release);
      },
      &(*ctx),
      kZeroDelayNs));

  ctx->second_fired.acquire();
  EXPECT_TRUE(ctx->rearm_succeeded.load(std::memory_order_acquire));
  EXPECT_EQ(ctx->fire_count.load(std::memory_order_relaxed), 2);
  EXPECT_FALSE(timer->isActive());

  timer.reset();
  ctx.reset();
}

TEST(SystemTimerTest, DestroyWhileCallbackExecuting) {
  struct Context {
    pw::sync::ThreadNotification entered;
    std::atomic<bool> callback_finished{false};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> ran_after_destroy{false};
  };
  static std::optional<Context> ctx;
  static std::optional<SystemTimer> timer;

  for (int i = 0; i < kStressIterations; ++i) {
    ctx.emplace();
    timer.emplace();
    ASSERT_TRUE(timer->init());
    ASSERT_TRUE(timer->set(
        [](void* data) {
          auto* c = static_cast<Context*>(data);
          c->entered.release();
          if (c->destroyed.load(std::memory_order_acquire)) {
            c->ran_after_destroy.store(true, std::memory_order_release);
          }
          c->callback_finished.store(true, std::memory_order_release);
        },
        &(*ctx),
        kZeroDelayNs));
    ctx->entered.acquire();
    timer.reset();
    ctx->destroyed.store(true, std::memory_order_release);
    EXPECT_TRUE(ctx->callback_finished.load(std::memory_order_acquire));
    EXPECT_FALSE(ctx->ran_after_destroy.load(std::memory_order_acquire));
    ctx.reset();
  }
}

TEST(SystemTimerTest, ReentrantSetAndCancelDuringDestruction) {
  struct Context {
    SystemTimer* timer = nullptr;
    pw::sync::ThreadNotification entered;
    std::atomic<bool> callback_finished{false};
    std::atomic<bool> destroyed{false};
    std::atomic<bool> ran_after_destroy{false};
    std::atomic<bool> rearmed_fired{false};
  };
  static std::optional<Context> ctx;
  static std::optional<SystemTimer> timer;

  for (int i = 0; i < kStressIterations; ++i) {
    ctx.emplace();
    timer.emplace();
    ctx->timer = &(*timer);
    ASSERT_TRUE(timer->init());

    ASSERT_TRUE(timer->set(
        [](void* data) {
          auto* c = static_cast<Context*>(data);
          c->entered.release();
          // Attempt a non-blocking re-arm and cancel while the main thread
          // destroys the timer. Teardown must not deadlock and no callback may
          // execute after ~SystemTimer() returns.
          c->timer->set(
              [](void* inner) {
                static_cast<Context*>(inner)->rearmed_fired.store(
                    true, std::memory_order_release);
              },
              c,
              kZeroDelayNs);
          c->timer->cancel();
          if (c->destroyed.load(std::memory_order_acquire)) {
            c->ran_after_destroy.store(true, std::memory_order_release);
          }
          c->callback_finished.store(true, std::memory_order_release);
        },
        &(*ctx),
        kZeroDelayNs));
    ctx->entered.acquire();
    timer.reset();
    ctx->destroyed.store(true, std::memory_order_release);
    EXPECT_TRUE(ctx->callback_finished.load(std::memory_order_acquire));
    EXPECT_FALSE(ctx->ran_after_destroy.load(std::memory_order_acquire));
    EXPECT_FALSE(ctx->rearmed_fired.load(std::memory_order_acquire));
    ctx.reset();
  }
}

}  // namespace
}  // namespace chre

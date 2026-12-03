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

#include "pw_bluetooth_sapphire/internal/host/common/smart_task.h"

#include <pw_async/fake_dispatcher.h>
#include <pw_async/fake_dispatcher_fixture.h>
#include <pw_status/status.h>

#include <chrono>
#include <optional>

#include "pw_unit_test/framework.h"

namespace bt {
namespace {

using SmartTaskTest = pw::async::test::FakeDispatcherFixture;
using RecurringTaskTest = pw::async::test::FakeDispatcherFixture;

TEST_F(SmartTaskTest, InitialState) {
  SmartTask default_task(dispatcher());
  EXPECT_FALSE(default_task.is_valid());
  EXPECT_FALSE(default_task.is_pending());
  EXPECT_EQ(&default_task.dispatcher(), &dispatcher());

  SmartTask callback_task(
      dispatcher(), [](pw::async::Context& /*ctx*/, pw::Status /*status*/) {});
  EXPECT_TRUE(callback_task.is_valid());
  EXPECT_FALSE(callback_task.is_pending());
}

TEST_F(SmartTaskTest, Post) {
  int call_count = 0;
  pw::Status last_status = pw::Status::Unknown();
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   ++call_count;
                   last_status = status;
                   EXPECT_FALSE(task.is_pending());
                 });

  task.Post();
  EXPECT_TRUE(task.is_pending());

  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 1);
  PW_TEST_EXPECT_OK(last_status);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, PostAfter) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   PW_TEST_EXPECT_OK(status);
                   ++call_count;
                 });

  task.PostAfter(std::chrono::seconds(5));
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(4));
  EXPECT_EQ(call_count, 0);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(1));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, PostAt) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   PW_TEST_EXPECT_OK(status);
                   ++call_count;
                 });

  const auto deadline = now() + std::chrono::seconds(10);
  task.PostAt(deadline);
  EXPECT_TRUE(task.is_pending());

  RunUntil(deadline - std::chrono::seconds(1));
  EXPECT_EQ(call_count, 0);
  EXPECT_TRUE(task.is_pending());

  RunUntil(deadline);
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, RescheduleWhilePending) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   PW_TEST_EXPECT_OK(status);
                   ++call_count;
                 });

  task.PostAfter(std::chrono::seconds(5));
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(2));
  task.PostAfter(std::chrono::seconds(10));
  EXPECT_TRUE(task.is_pending());

  // Does not fire at the original deadline (t=5s) or before the new one
  // (t=12s).
  RunFor(std::chrono::seconds(9));
  EXPECT_EQ(call_count, 0);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(1));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, SetFunctionAndReplaceCallback) {
  SmartTask task(dispatcher());
  EXPECT_FALSE(task.is_valid());

  int first_count = 0;
  int second_count = 0;
  task.set_function([&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
    ++first_count;
  });
  EXPECT_TRUE(task.is_valid());

  task.Post();
  RunUntilIdle();
  EXPECT_EQ(first_count, 1);
  EXPECT_EQ(second_count, 0);

  task.set_function([&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
    ++second_count;
  });
  task.Post();
  RunUntilIdle();
  EXPECT_EQ(first_count, 1);
  EXPECT_EQ(second_count, 1);

  task.set_function(nullptr);
  EXPECT_FALSE(task.is_valid());
  task.Post();
  EXPECT_TRUE(task.is_pending());
  RunUntilIdle();
  EXPECT_FALSE(task.is_pending());
  EXPECT_EQ(first_count, 1);
  EXPECT_EQ(second_count, 1);
}

TEST_F(SmartTaskTest, Cancel) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
                   ++call_count;
                 });

  EXPECT_FALSE(task.Cancel());
  EXPECT_FALSE(task.is_pending());

  task.PostAfter(std::chrono::seconds(5));
  EXPECT_TRUE(task.is_pending());
  EXPECT_TRUE(task.Cancel());
  EXPECT_FALSE(task.is_pending());
  EXPECT_FALSE(task.Cancel());

  RunFor(std::chrono::seconds(10));
  EXPECT_EQ(call_count, 0);

  task.Post();
  RunUntilIdle();
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.Cancel());
}

TEST_F(SmartTaskTest, CancelOnDestruction) {
  int call_count = 0;
  {
    SmartTask task(dispatcher(),
                   [&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
                     ++call_count;
                   });
    task.PostAfter(std::chrono::seconds(5));
    EXPECT_TRUE(task.is_pending());
  }

  RunFor(std::chrono::seconds(10));
  EXPECT_EQ(call_count, 0);
}

TEST_F(SmartTaskTest, RepostAfterCompletionAndCancellation) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
                   ++call_count;
                 });

  task.Post();
  RunUntilIdle();
  EXPECT_EQ(call_count, 1);

  task.PostAfter(std::chrono::seconds(1));
  EXPECT_TRUE(task.Cancel());

  task.PostAfter(std::chrono::seconds(2));
  EXPECT_TRUE(task.is_pending());
  RunFor(std::chrono::seconds(2));
  EXPECT_EQ(call_count, 2);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, RepostInsideCallback) {
  int call_count = 0;
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   PW_TEST_EXPECT_OK(status);
                   ++call_count;
                   if (call_count == 1) {
                     task.PostAfter(std::chrono::seconds(5));
                     EXPECT_TRUE(task.is_pending());
                   }
                 });

  task.Post();
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 1);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 2);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(SmartTaskTest, SelfDestructInCallback) {
  int call_count = 0;
  std::optional<SmartTask> task;
  task.emplace(dispatcher(),
               [&](pw::async::Context& /*ctx*/, pw::Status /*status*/) {
                 ++call_count;
                 task.reset();
               });

  task->Post();
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.has_value());
}

TEST_F(SmartTaskTest, DispatcherShutdownCancelsPendingTask) {
  int call_count = 0;
  pw::Status last_status = pw::OkStatus();
  SmartTask task(dispatcher(),
                 [&](pw::async::Context& /*ctx*/, pw::Status status) {
                   ++call_count;
                   last_status = status;
                 });

  task.PostAfter(std::chrono::seconds(10));
  EXPECT_TRUE(task.is_pending());

  dispatcher().RequestStop();
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 1);
  EXPECT_EQ(last_status, pw::Status::Cancelled());
  EXPECT_FALSE(task.is_pending());
}

TEST(SmartTaskStandaloneTest, SurvivesImplicitDispatcherDestruction) {
  int call_count = 0;
  pw::Status last_status = pw::OkStatus();
  std::optional<pw::async::test::FakeDispatcher> local_dispatcher;
  local_dispatcher.emplace();
  std::optional<SmartTask> task;
  task.emplace(*local_dispatcher,
               [&](pw::async::Context& /*ctx*/, pw::Status status) {
                 ++call_count;
                 last_status = status;
               });

  task->PostAfter(std::chrono::seconds(10));
  EXPECT_TRUE(task->is_pending());

  // ~FakeDispatcher() calls RequestStop() and DrainTaskQueue(). Clearing
  // is_pending() guarantees ~SmartTask() does not call Cancel() on the
  // already-destroyed dispatcher.
  local_dispatcher.reset();
  EXPECT_EQ(call_count, 1);
  EXPECT_EQ(last_status, pw::Status::Cancelled());
  EXPECT_FALSE(task->is_pending());
  task.reset();
}

TEST_F(RecurringTaskTest, ConstructWithAndWithoutCallback) {
  int with_cb_count = 0;
  RecurringTask with_cb(dispatcher(), std::chrono::seconds(1), [&] {
    ++with_cb_count;
    return RecurringDisposition::kFinish;
  });
  EXPECT_TRUE(with_cb.is_valid());
  EXPECT_FALSE(with_cb.is_pending());
  with_cb.Start();
  EXPECT_TRUE(with_cb.is_pending());

  int without_cb_count = 0;
  RecurringTask without_cb(dispatcher(), std::chrono::seconds(1));
  EXPECT_FALSE(without_cb.is_valid());
  EXPECT_FALSE(without_cb.is_pending());
  without_cb.set_function([&] {
    ++without_cb_count;
    return RecurringDisposition::kFinish;
  });
  EXPECT_TRUE(without_cb.is_valid());
  without_cb.Start();
  EXPECT_TRUE(without_cb.is_pending());

  RunFor(std::chrono::seconds(1));
  EXPECT_EQ(with_cb_count, 1);
  EXPECT_EQ(without_cb_count, 1);
  EXPECT_FALSE(with_cb.is_pending());
  EXPECT_FALSE(without_cb.is_pending());
}

TEST_F(RecurringTaskTest, SetFunctionNullClearsValid) {
  RecurringTask task(dispatcher(), std::chrono::seconds(5), [] {
    return RecurringDisposition::kFinish;
  });
  EXPECT_TRUE(task.is_valid());

  task.set_function(nullptr);
  EXPECT_FALSE(task.is_valid());
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, RecursUntilFinished) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(5), [&] {
    ++call_count;
    return call_count < 3 ? RecurringDisposition::kRecur
                          : RecurringDisposition::kFinish;
  });

  task.Start();
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 1);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 2);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 3);
  EXPECT_FALSE(task.is_pending());

  RunFor(std::chrono::seconds(20));
  EXPECT_EQ(call_count, 3);
}

TEST_F(RecurringTaskTest, ResetTimeoutPushesDeadlineForward) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(10), [&] {
    ++call_count;
    return RecurringDisposition::kFinish;
  });

  task.Start();
  RunFor(std::chrono::seconds(6));
  EXPECT_EQ(call_count, 0);

  // Push the deadline from t=10s to t=16s.
  task.ResetTimeout();
  EXPECT_TRUE(task.is_pending());

  // At the old deadline (t=10s), the callback must be skipped and rescheduled.
  RunFor(std::chrono::seconds(4));
  EXPECT_EQ(call_count, 0);
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 0);
  EXPECT_TRUE(task.is_pending());

  // Fires once at the pushed deadline (t=16s).
  RunFor(std::chrono::seconds(1));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, ResetTimeoutRearmsAfterFinishAndCancel) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(5), [&] {
    ++call_count;
    return RecurringDisposition::kFinish;
  });

  task.Start();
  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());

  // Re-arm after kFinish.
  task.ResetTimeout();
  EXPECT_TRUE(task.is_pending());
  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 2);
  EXPECT_FALSE(task.is_pending());

  // Re-arm after Cancel().
  task.ResetTimeout();
  EXPECT_TRUE(task.Cancel());
  EXPECT_FALSE(task.is_pending());

  task.ResetTimeout();
  EXPECT_TRUE(task.is_pending());
  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 3);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, ReenableRestartsDisarmedAndPreservesPendingDeadline) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(10), [&] {
    ++call_count;
    return RecurringDisposition::kFinish;
  });

  task.Start();
  RunFor(std::chrono::seconds(6));
  // Already pending: Reenable() must not push the deadline forward.
  task.Reenable();
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(4));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.is_pending());

  // Disarmed after kFinish: Reenable() restarts the timer.
  task.Reenable();
  EXPECT_TRUE(task.is_pending());

  RunFor(std::chrono::seconds(9));
  EXPECT_EQ(call_count, 1);

  RunFor(std::chrono::seconds(1));
  EXPECT_EQ(call_count, 2);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, SelfDestructInCallbackReturningFinish) {
  int call_count = 0;
  std::optional<RecurringTask> task;
  task.emplace(dispatcher(), std::chrono::seconds(5), [&] {
    ++call_count;
    task.reset();
    return RecurringDisposition::kFinish;
  });

  task->Start();
  RunFor(std::chrono::seconds(5));
  EXPECT_EQ(call_count, 1);
  EXPECT_FALSE(task.has_value());
}

TEST_F(RecurringTaskTest, Cancel) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(5), [&] {
    ++call_count;
    return RecurringDisposition::kRecur;
  });

  EXPECT_FALSE(task.Cancel());
  task.Start();
  EXPECT_TRUE(task.is_pending());
  EXPECT_TRUE(task.Cancel());
  EXPECT_FALSE(task.is_pending());
  EXPECT_FALSE(task.Cancel());

  RunFor(std::chrono::seconds(10));
  EXPECT_EQ(call_count, 0);
}

TEST_F(RecurringTaskTest, CancelOnDestruction) {
  int call_count = 0;
  {
    RecurringTask task(dispatcher(), std::chrono::seconds(5), [&] {
      ++call_count;
      return RecurringDisposition::kRecur;
    });
    task.Start();
    EXPECT_TRUE(task.is_pending());
  }

  RunFor(std::chrono::seconds(10));
  EXPECT_EQ(call_count, 0);
}

TEST_F(RecurringTaskTest, DispatcherShutdownBeforeDeadlineDoesNotLoop) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(10), [&] {
    ++call_count;
    return RecurringDisposition::kRecur;
  });
  task.Start();
  EXPECT_TRUE(task.is_pending());

  dispatcher().RequestStop();
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 0);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, DispatcherShutdownAtDeadlineDoesNotLoop) {
  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(0), [&] {
    ++call_count;
    return RecurringDisposition::kRecur;
  });
  task.Start();
  EXPECT_TRUE(task.is_pending());

  dispatcher().RequestStop();
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(call_count, 0);
  EXPECT_FALSE(task.is_pending());
}

TEST_F(RecurringTaskTest, DispatcherShutdownWhileDueDuringRunDoesNotLoop) {
  SmartTask stop_task(dispatcher(),
                      [this](pw::async::Context& /*ctx*/, pw::Status status) {
                        if (status.ok()) {
                          dispatcher().RequestStop();
                        }
                      });
  stop_task.PostAfter(std::chrono::seconds(10));

  int call_count = 0;
  RecurringTask task(dispatcher(), std::chrono::seconds(10), [&] {
    ++call_count;
    return RecurringDisposition::kRecur;
  });
  task.Start();

  EXPECT_TRUE(RunFor(std::chrono::seconds(10)));
  EXPECT_EQ(call_count, 0);
  EXPECT_FALSE(task.is_pending());
}

}  // namespace
}  // namespace bt

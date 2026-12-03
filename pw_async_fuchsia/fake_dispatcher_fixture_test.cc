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

#include "pw_async/fake_dispatcher_fixture.h"

#include "pw_async_fuchsia/dispatcher.h"
#include "pw_unit_test/framework.h"

#define ASSERT_CANCELLED(status) ASSERT_EQ(Status::Cancelled(), status)

using namespace std::chrono_literals;

namespace pw::async_fuchsia {
namespace {

using FakeDispatcherFuchsiaFixture = async::test::FakeDispatcherFixture;

TEST_F(FakeDispatcherFuchsiaFixture, PostTasks) {
  int c = 0;
  auto inc_count = [&c](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
  };

  async::Task task(inc_count);
  dispatcher().Post(task);

  ASSERT_EQ(c, 0);
  RunUntilIdle();
  ASSERT_EQ(c, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, DelayedTasks) {
  int c = 0;
  async::Task first([&c](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    c = c * 10 + 1;
  });
  async::Task second([&c](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    c = c * 10 + 2;
  });
  async::Task third([&c](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    c = c * 10 + 3;
  });

  dispatcher().PostAfter(third, 20ms);
  dispatcher().PostAfter(first, 5ms);
  dispatcher().PostAfter(second, 10ms);

  RunFor(25ms);
  EXPECT_EQ(c, 123);
}

TEST_F(FakeDispatcherFuchsiaFixture, CancelTask) {
  async::Task task([](async::Context& ctx, Status status) { FAIL(); });
  dispatcher().Post(task);
  EXPECT_TRUE(dispatcher().Cancel(task));

  RunUntilIdle();
}

TEST_F(FakeDispatcherFuchsiaFixture, HeapAllocatedTasks) {
  int c = 0;
  for (int i = 0; i < 3; i++) {
    Post(&dispatcher(), [&c](async::Context& ctx, Status status) {
      PW_TEST_ASSERT_OK(status);
      c++;
    });
  }

  RunUntilIdle();
  EXPECT_EQ(c, 3);
}

TEST_F(FakeDispatcherFuchsiaFixture, ChainedTasks) {
  int c = 0;

  Post(&dispatcher(), [&c](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    c++;
    Post(ctx.dispatcher, [&c](async::Context& ctx, Status status) {
      PW_TEST_ASSERT_OK(status);
      c++;
      Post(ctx.dispatcher, [&c](async::Context& ctx, Status status) {
        PW_TEST_ASSERT_OK(status);
        c++;
      });
    });
  });

  RunUntilIdle();
  EXPECT_EQ(c, 3);
}

TEST_F(FakeDispatcherFuchsiaFixture, DestroyLoopInsideTask) {
  int c = 0;
  auto inc_count = [&c](async::Context& ctx, Status status) {
    ASSERT_CANCELLED(status);
    ++c;
  };

  // These tasks are never executed and cleaned up in DestroyLoop().
  async::Task task0(inc_count), task1(inc_count);
  dispatcher().PostAfter(task0, 20ms);
  dispatcher().PostAfter(task1, 21ms);

  async::Task stop_task([&c](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
    static_cast<async::test::FakeDispatcher*>(ctx.dispatcher)->RequestStop();
    // Stop has been requested; now drive the Dispatcher so it destroys the
    // loop.
    static_cast<async::test::FakeDispatcher*>(ctx.dispatcher)->RunUntilIdle();
  });
  dispatcher().Post(stop_task);

  RunUntilIdle();
  EXPECT_EQ(c, 3);
}

TEST_F(FakeDispatcherFuchsiaFixture, RepostAfterWithLaterTime) {
  int c = 0;
  async::Task task([&c](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
  });

  dispatcher().PostAfter(task, 5ms);
  RunFor(2ms);
  dispatcher().PostAfter(task, 10ms);

  RunFor(9ms);
  EXPECT_EQ(c, 0);
  RunFor(1ms);
  EXPECT_EQ(c, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, RepostAfterWithEarlierTime) {
  int c = 0;
  async::Task task([&c](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
  });

  dispatcher().PostAfter(task, 20ms);
  dispatcher().PostAfter(task, 5ms);

  RunFor(4ms);
  EXPECT_EQ(c, 0);
  RunFor(1ms);
  EXPECT_EQ(c, 1);
  RunFor(20ms);
  EXPECT_EQ(c, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, RepostImmediateTaskToLaterTime) {
  int c = 0;
  async::Task task([&c](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
  });

  dispatcher().Post(task);
  dispatcher().PostAfter(task, 10ms);

  EXPECT_FALSE(RunUntilIdle());
  EXPECT_EQ(c, 0);
  EXPECT_TRUE(RunFor(10ms));
  EXPECT_EQ(c, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, RepostDueTaskDuringDispatch) {
  int resched_count = 0;
  async::Task task_b([&resched_count](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++resched_count;
  });
  async::Task task_a([&task_b](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    ctx.dispatcher->PostAfter(task_b, 10ms);
  });

  dispatcher().PostAfter(task_a, 5ms);
  dispatcher().PostAfter(task_b, 5ms);

  EXPECT_TRUE(RunFor(5ms));
  EXPECT_EQ(resched_count, 0);
  EXPECT_FALSE(RunFor(9ms));
  EXPECT_EQ(resched_count, 0);
  EXPECT_TRUE(RunFor(1ms));
  EXPECT_EQ(resched_count, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, RequestStopInsideTaskCancelsDueTasks) {
  int ok_count = 0;
  int cancelled_count = 0;
  auto expect_cancelled = [&cancelled_count](async::Context& /*ctx*/,
                                             Status status) {
    ASSERT_CANCELLED(status);
    ++cancelled_count;
  };

  async::Task stop_task([&ok_count](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++ok_count;
    static_cast<async::test::FakeDispatcher*>(ctx.dispatcher)->RequestStop();
  });
  async::Task same_time_task(expect_cancelled);
  async::Task future_task(expect_cancelled);

  dispatcher().PostAfter(stop_task, 10ms);
  dispatcher().PostAfter(same_time_task, 10ms);
  dispatcher().PostAfter(future_task, 20ms);

  const auto start = dispatcher().now();
  EXPECT_TRUE(RunFor(30ms));
  EXPECT_EQ(dispatcher().now(), start + 10ms);
  EXPECT_EQ(ok_count, 1);
  EXPECT_EQ(cancelled_count, 2);
  EXPECT_FALSE(RunUntilIdle());
}

TEST_F(FakeDispatcherFuchsiaFixture,
       RequestStopInsideTaskCancelsSameTimeImmediateTask) {
  int ok_count = 0;
  int cancelled_count = 0;

  async::Task stop_task([&ok_count](async::Context& ctx, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++ok_count;
    static_cast<async::test::FakeDispatcher*>(ctx.dispatcher)->RequestStop();
  });
  async::Task other_task(
      [&cancelled_count](async::Context& /*ctx*/, Status status) {
        ASSERT_CANCELLED(status);
        ++cancelled_count;
      });

  dispatcher().Post(stop_task);
  dispatcher().Post(other_task);

  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(ok_count, 1);
  EXPECT_EQ(cancelled_count, 1);
  EXPECT_FALSE(RunUntilIdle());
}

TEST_F(FakeDispatcherFuchsiaFixture,
       RequestStopQueuesNewlyPostedTaskAndAllowsCancel) {
  int cancelled_count = 0;
  async::Task queued_task(
      [&cancelled_count](async::Context& /*ctx*/, Status status) {
        ASSERT_CANCELLED(status);
        ++cancelled_count;
      });
  async::Task canceled_task(
      [](async::Context& /*ctx*/, Status /*status*/) { FAIL(); });

  dispatcher().RequestStop();
  dispatcher().Post(queued_task);
  dispatcher().Post(canceled_task);
  EXPECT_EQ(cancelled_count, 0);

  EXPECT_TRUE(dispatcher().Cancel(canceled_task));
  EXPECT_FALSE(dispatcher().Cancel(canceled_task));

  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(cancelled_count, 1);
  EXPECT_FALSE(RunUntilIdle());
}

TEST_F(FakeDispatcherFuchsiaFixture, CancelTaskDuringShutdown) {
  int cancelled_count = 0;
  async::Task second_task(
      [](async::Context& /*ctx*/, Status /*status*/) { FAIL(); });
  async::Task first_task(
      [&cancelled_count, &second_task](async::Context& ctx, Status status) {
        ASSERT_CANCELLED(status);
        ++cancelled_count;
        EXPECT_TRUE(ctx.dispatcher->Cancel(second_task));
      });

  dispatcher().PostAfter(first_task, 10ms);
  dispatcher().PostAfter(second_task, 20ms);
  dispatcher().RequestStop();

  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(cancelled_count, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture, CancelOnDifferentDispatcherReturnsFalse) {
  async::test::FakeDispatcher other_dispatcher;
  int c = 0;
  async::Task task([&c](async::Context& /*ctx*/, Status status) {
    PW_TEST_ASSERT_OK(status);
    ++c;
  });

  dispatcher().Post(task);
  EXPECT_FALSE(other_dispatcher.Cancel(task));
  EXPECT_TRUE(RunUntilIdle());
  EXPECT_EQ(c, 1);
}

TEST_F(FakeDispatcherFuchsiaFixture,
       PostImmediateToDifferentDispatcherCrashes) {
  async::test::FakeDispatcher other_dispatcher;
  async::Task task([](async::Context& /*ctx*/, Status /*status*/) {});

  dispatcher().Post(task);

  EXPECT_DEATH_IF_SUPPORTED(
      other_dispatcher.Post(task),
      "Attempted to post a task that is already posted to a different "
      "Dispatcher.");

  EXPECT_TRUE(dispatcher().Cancel(task));
}

TEST_F(FakeDispatcherFuchsiaFixture, PostAtToDifferentDispatcherCrashes) {
  async::test::FakeDispatcher other_dispatcher;
  async::Task task([](async::Context& /*ctx*/, Status /*status*/) {});

  dispatcher().Post(task);

  EXPECT_DEATH_IF_SUPPORTED(
      other_dispatcher.PostAt(task, other_dispatcher.now() + 1h),
      "Attempted to post a task that is already posted to a different "
      "Dispatcher.");

  EXPECT_TRUE(dispatcher().Cancel(task));
}

}  // namespace
}  // namespace pw::async_fuchsia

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

#include <atomic>
#include <cstdint>
#include <mutex>
#include <type_traits>
#include <utility>

#include "pw_allocator/allocator.h"
#include "pw_allocator/shared_ptr.h"
#include "pw_assert/assert.h"
#include "pw_async2/func_task.h"
#include "pw_async2/future_task.h"
#include "pw_async2/internal/lock.h"
#include "pw_async2/task.h"
#include "pw_async2/waker.h"
#include "pw_containers/intrusive_list.h"
#include "pw_sync/lock_annotations.h"

// Coroutines are supported if the build target depends on //pw_async2:coro.
#if defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")
#include "pw_async2/coro.h"
#endif  // defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")

namespace pw::async2 {

#if defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")
namespace internal {

template <typename>
struct MemberPointerClass;

template <typename Member, typename Class>
struct MemberPointerClass<Member Class::*> {
  using type = Class;
};

template <typename Class, typename Receiver>
constexpr decltype(auto) DereferenceIfNeeded(Receiver&& receiver) {
  using DecayedReceiver = std::remove_cv_t<std::remove_reference_t<Receiver>>;
  if constexpr (std::is_base_of_v<Class, DecayedReceiver>) {
    return std::forward<Receiver>(receiver);
  } else {
    return *std::forward<Receiver>(receiver);
  }
}

}  // namespace internal
#endif  // defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")

/// @submodule{pw_async2,dispatchers}

/// A single-threaded cooperatively scheduled runtime for async tasks.
///
/// A `Dispatcher` keeps track of a set of `Task` objects and runs them to
/// completion. Tasks posted to a dispatcher run one at a time, on the thread
/// that runs the dispatcher.
///
/// `Dispatcher` is the interface for posting tasks. To run tasks, use a
/// dispatcher implementation such as `BasicDispatcher`, or implement your own.
///
/// @code{.cpp}
///   MyTask task;
///   pw::async2::BasicDispatcher dispatcher;
///   dispatcher.Post(task);
///   dispatcher.RunToCompletion();
/// @endcode
///
/// The base `Dispatcher` performs no allocations internally. `Dispatcher`
/// offers `Post` overloads that allocate a task with the provided allocator,
/// but their use is optional. C++20 coroutines can be posted to a `Dispatcher`
/// with `Post` if C++20 is supported and the build target depends on
/// `//pw_async2:coro`.
///
/// # Implementing a dispatcher
/// A product can implement its own dispatcher by deriving from `Dispatcher`,
/// for example to run tasks on a thread that it shares with other work.
///
/// Dispatcher implementations must pop and run tasks with one of the following:
///
/// - `PopAndRunAllReadyTasks()` – Runs tasks until no progress can be made.
///   The dispatcher will be woken when a task is ready to run.
/// - `PopTaskToRun()` and `RunTask()` – Run tasks individually. Dispatcher
///   implementations MUST pop and run tasks until `PopTaskToRun()` returns
///   `nullptr`. The dispatcher will not be woken when a task becomes ready
///   unless `PopTaskToRun()` has returned `nullptr`.
/// - `PopSingleTaskForThisWake()` and `RunTask()` – Run tasks individually.
///   `PopSingleTaskForThisWake` is intended for use when only a single task (or
///   one final task) should be executed. It is not necessary to call
///   `PopSingleTaskForThisWake()` until it returns `nullptr`. Each call can
///   result in one potentially redundant `DoWake()` call, so `PopTaskToRun`
///   should be used when multiple tasks are executed.
///
/// # Destruction
/// There cannot be any tasks registered when the `Dispatcher` goes out of
/// scope. Call `Terminate()` to ensure this. The base destructor can't call
/// `Terminate()` because the class is already partially destroyed at that
/// point, and registered tasks might call `DoWake()` on it. Call `Terminate()`
/// in the derived destructor if there is a desire to support destructors
/// going out of scope with registered tasks.
class Dispatcher {
 public:
  Dispatcher(const Dispatcher&) = delete;
  Dispatcher& operator=(const Dispatcher&) = delete;

  Dispatcher(Dispatcher&&) = delete;
  Dispatcher& operator=(Dispatcher&&) = delete;

  virtual ~Dispatcher() PW_LOCKS_EXCLUDED(internal::lock());

  /// Removes references to this `Dispatcher` from all linked `Task`s and
  /// `Waker`s. Call before destroying the `Dispatcher` to ensure no tasks are
  /// referencing it.
  ///
  /// @warning Calling `Terminate()` indicates that the dispatcher is about to
  /// be destroyed. It is illegal to post tasks to or otherwise access the
  /// dispatcher after `Terminate()` has been called, just as it would be to
  /// access a dispatcher after its destructor has been called.
  ///
  /// `Terminate()` blocks until any `DoWake()` call that is in progress
  /// returns. Call it after the dispatcher has stopped running tasks, because
  /// it does not deregister a task that is running.
  void Terminate() PW_LOCKS_EXCLUDED(internal::lock());

  /// Tells the `Dispatcher` to run `task` to completion. This method does not
  /// block.
  ///
  /// `Post` does not run the task. It queues the task and wakes the dispatcher.
  /// The dispatcher then calls the task's `DoPend` on the thread that runs the
  /// dispatcher. If the task does not complete, the dispatcher waits until the
  /// task is woken, then calls `DoPend` again. This repeats until the task
  /// completes.
  ///
  /// The dispatcher refers to `task` and does not own it. `task` must remain
  /// valid until it completes or is deregistered.
  ///
  /// This method is thread-safe. It is interrupt-safe if the dispatcher's
  /// `DoWake()` is.
  ///
  /// @pre `task` must not be registered with a `Dispatcher`. A task that has
  /// completed or been deregistered may be posted again.
  void Post(Task& task) PW_LOCKS_EXCLUDED(internal::lock());

  /// Posts a dynamically allocated task to the dispatcher. Functions the same
  /// as `Post`, except the dispatcher takes a shared reference to the task,
  /// which it releases when the task completes or is deregistered.
  ///
  /// @pre `task` must NOT be `nullptr`, and must not be registered with a
  /// `Dispatcher`.
  template <typename T>
  void PostShared(const SharedPtr<T>& task)
      PW_LOCKS_EXCLUDED(internal::lock()) {
    PW_ASSERT(PostAllocatedTask(task));
  }

  /// Allocates a `TaskType` using `allocator` and posts it to this execution
  /// context as with `PostShared`.
  ///
  /// @returns A `SharedPtr` to the posted task if allocation succeeded, or
  ///     a null `SharedPtr` if allocation failed.
  template <typename TaskType,
            typename... Args,
            typename = std::enable_if_t<std::is_base_of_v<Task, TaskType>>>
  [[nodiscard]] SharedPtr<TaskType> Post(Allocator& allocator, Args&&... args) {
    auto task = allocator.MakeShared<TaskType>(std::forward<Args>(args)...);
    if (!PostAllocatedTask(task)) {
      return nullptr;
    }
    return task;
  }

  /// Allocates a `FuncTask` defined by the provided function and posts it as
  /// with `PostShared`. The function must take a `pw::async2::Context&` as its
  /// only argument and return a `Poll<>`.
  ///
  /// This function supports both explicitly and implicitly specified function
  /// types. If `Func` is explicitly specified, it is used as-is. If `Func` is
  /// not specified, it is deduced as `std::decay_t<Arg>`.
  ///
  /// @returns A `SharedPtr` to the posted task if allocation succeeded, or a
  ///     null `SharedPtr` if allocation failed.
  template <
      typename Func = void,
      int&... kExplicitGuard,
      typename Arg,
      typename ActualFunc =
          std::conditional_t<std::is_void_v<Func>, std::decay_t<Arg>, Func>,
      typename = std::enable_if_t<!std::is_base_of_v<Task, ActualFunc>>>
  [[nodiscard]] SharedPtr<FuncTask<ActualFunc>> Post(Allocator& allocator,
                                                     Arg&& func) {
    return Post<FuncTask<ActualFunc>>(allocator, std::forward<Arg>(func));
  }

  /// Runs a function object once on the `Dispatcher`. Allocates the wrapper
  /// task with `allocator`. The `Dispatcher` frees it when it completes.
  ///
  /// Use `RunOnceTask` to declare a task that runs a function once without
  /// dynamic allocation.
  ///
  /// @warning `RunOnce` should be used rarely, such as in tests, truly one-off
  /// cases, or as a last resort for sync-async interop. `pw_async2` should not
  /// be used as a work queue. Overuse of `RunOnceTask` forfeits the benefits of
  /// `pw_async2`, scattering logic across a mess of callbacks instead of
  /// organizing it linearly in a task.
  ///
  /// @returns A `SharedPtr` to the posted task if allocation succeeded, or a
  ///     null `SharedPtr` if allocation failed.
  template <typename Func>
  [[nodiscard]] SharedPtr<RunOnceTask<Func>> RunOnce(Allocator& allocator,
                                                     Func&& func) {
    return Post<RunOnceTask<Func>>(allocator, std::forward<Func>(func));
  }

  /// Allocates and posts a `FutureTask` that runs a future to completion.
  ///
  /// Use `FutureTask` to declare a task that runs a future without dynamic
  /// allocation.
  ///
  /// @warning `PostFuture` is intended for test and occasional production use.
  /// A `FutureTask` does not contain logic, and relying too much on
  /// `FutureTasks` could push logic out of async tasks, which nullifies the
  /// benefits of `pw_async2`. Creating a task for each future is also less
  /// efficient than having one task work with multiple futures.
  ///
  /// @returns A `SharedPtr` to the posted task if allocation succeeded, or a
  ///     null `SharedPtr` if allocation failed.
  template <typename Fut>
  [[nodiscard]] SharedPtr<FutureTask<Fut>> PostFuture(Allocator& allocator,
                                                      Fut&& future) {
    return Post<FutureTask<Fut>>(allocator, std::forward<Fut>(future));
  }

#if defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")
  /// Allocates and posts a `FutureTask` that runs the provided coroutine to
  /// completion.
  ///
  /// Returns `nullptr` if the coroutine is empty, or if the coroutine or
  /// `FutureTask` failed to allocate. Crashes if subsequent coroutine
  /// allocations fail. To handle those failures instead, use
  /// `Coro::MakeFallible`.
  ///
  /// @returns A `SharedPtr` to the posted task, or a null `SharedPtr` if the
  ///     task was not posted.
  template <typename T>
  [[nodiscard]] SharedPtr<FutureTask<Coro<T>>> Post(Allocator& allocator,
                                                    Coro<T>&& coro) {
    if (!coro.is_pendable()) {
      return nullptr;
    }
    return Post<FutureTask<Coro<T>>>(allocator, std::move(coro));
  }

  /// Allocates and posts a `FutureTask` that runs the provided fallible
  /// coroutine to completion.
  ///
  /// Returns `nullptr` if the coroutine is empty or complete, or if the
  /// `FutureTask` failed to allocate. If coroutine allocation fails, the error
  /// handler of the `FallibleCoro` is invoked when the task runs.
  ///
  /// @returns A `SharedPtr` to the posted task, or a null `SharedPtr` if the
  ///     task was not posted.
  template <typename T, typename Handler>
  [[nodiscard]] SharedPtr<FutureTask<FallibleCoro<T, Handler>>> Post(
      Allocator& allocator, FallibleCoro<T, Handler>&& coro) {
    if (!coro.is_pendable()) {
      return nullptr;
    }
    return Post<FutureTask<FallibleCoro<T, Handler>>>(allocator,
                                                      std::move(coro));
  }

  /// Allocates and posts a `FutureTask` for the provided coroutine function.
  ///
  /// The coroutine function is invoked with the provided arguments. The
  /// allocator from the `CoroContext` (the first argument) is used to allocate
  /// the task. For a member function, pass the object as the first argument
  /// after the `CoroContext`, by reference or by pointer.
  ///
  /// Returns `nullptr` if the coroutine or `FutureTask` failed to allocate.
  /// Crashes if subsequent coroutine allocations fail.
  ///
  /// @returns A `SharedPtr` to the posted task if allocation succeeded, or a
  ///     null `SharedPtr` if allocation failed.
  template <auto kCoroFunc, typename... Args>
  [[nodiscard]] auto Post(CoroContext coro_cx, Args&&... args) {
    if constexpr (std::is_member_function_pointer_v<decltype(kCoroFunc)>) {
      return PostSharedMemberCoro<kCoroFunc>(coro_cx,
                                             std::forward<Args>(args)...);
    } else {
      return Post(coro_cx.allocator(),
                  kCoroFunc(coro_cx, std::forward<Args>(args)...));
    }
  }
#endif  // defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")

  /// Outputs log statements about the tasks currently registered with this
  /// dispatcher. The logs include each waker's wait reason if
  /// `PW_ASYNC2_DEBUG_WAIT_REASON` is enabled.
  void LogRegisteredTasks() PW_LOCKS_EXCLUDED(internal::lock());

 protected:
  constexpr Dispatcher() = default;

  /// Pops and runs tasks until there are no tasks ready to run.
  ///
  /// This function may be called by dispatcher implementations to run tasks.
  /// This is a high-level function that runs all ready tasks without logging or
  /// metrics. For more control, use `PopTaskToRun` and `RunTask`.
  ///
  /// @retval true The dispatcher has posted tasks, but they are sleeping.
  /// @retval false The dispatcher has no posted tasks.
  bool PopAndRunAllReadyTasks() PW_LOCKS_EXCLUDED(internal::lock());

  /// Pops a task and marks it as running. The task must be passed to `RunTask`.
  ///
  /// `PopTaskToRun` MUST be called repeatedly until it returns `nullptr`. After
  /// that, the dispatcher calls `DoWake()` the next time a task becomes ready.
  Task* PopTaskToRun() PW_LOCKS_EXCLUDED(internal::lock()) {
    std::lock_guard lock(internal::lock());
    return PopTaskToRunLocked();
  }

  /// `PopTaskToRun` overload that optionally reports whether the
  /// `Dispatcher` has registered tasks. This allows callers to distinguish
  /// between there being no woken tasks and no posted tasks at all.
  ///
  /// Like the no-argument overload, `PopTaskToRun` MUST be called repeatedly
  /// until it returns `nullptr`.
  ///
  /// @param[out] has_posted_tasks Set to `true` if the dispatcher has at least
  ///     one task posted, potentially including the task that was popped. Set
  ///     to `false` if the dispatcher has no posted tasks.
  /// @returns A pointer to a task that is ready to run, or `nullptr` if there
  ///     are no ready tasks.
  Task* PopTaskToRun(bool& has_posted_tasks)
      PW_LOCKS_EXCLUDED(internal::lock()) {
    std::lock_guard lock(internal::lock());
    Task* task = PopTaskToRunLocked();
    has_posted_tasks = task != nullptr || !sleeping_.empty();
    return task;
  }

  /// Pop a single task to run. Each call to `PopSingleTaskForThisWake` can
  /// result in up to one `DoWake()` call, so use `PopTaskToRun` or
  /// `PopAndRunAllReadyTasks` to run multiple tasks.
  Task* PopSingleTaskForThisWake() PW_LOCKS_EXCLUDED(internal::lock()) {
    std::lock_guard lock(internal::lock());
    wants_wake_ = true;
    return PopTaskToRunLocked();
  }

  /// Runs a task that was returned from `PopTaskToRun` or
  /// `PopSingleTaskForThisWake`.
  ///
  /// @warning Do NOT access the `Task` object after `RunTask` returns! The task
  /// could have been destroyed, either by the dispatcher or another thread,
  /// even if `RunTask` returns `kActive`. It is only safe to access a popped
  /// task before calling `RunTask`, since it is marked as running and will not
  /// be destroyed until after it runs.
  RunTaskResult RunTask(Task& task) PW_LOCKS_EXCLUDED(internal::lock()) {
    return task.RunInDispatcher();
  }

 private:
  friend class Task;
  friend class Waker;

  // Allow DispatcherForTestFacade to wrap another dispatcher (call Do*).
  template <typename>
  friend class DispatcherForTestFacade;

  /// Sends a wakeup signal to this `Dispatcher`.
  ///
  /// This method's implementation must ensure that the `Dispatcher` runs at
  /// some point in the future.
  ///
  /// `DoWake()` will only be called once until one of the following occurs:
  ///
  /// - `PopAndRunAllReadyTasks()` is called,
  /// - `PopTaskToRun()` returns `nullptr`, or
  /// - `PopSingleTaskForThisWake()` is called.
  ///
  /// `DoWake()` is called from whichever thread posts or wakes a task, so it
  /// must be thread-safe. It must also be interrupt-safe if tasks are posted or
  /// woken from interrupt handlers.
  ///
  /// @note `internal::lock()` is not held when `DoWake` is called.
  virtual void DoWake() PW_LOCKS_EXCLUDED(internal::lock()) = 0;

  void Wake(Task* task_to_release = nullptr)
      PW_UNLOCK_FUNCTION(internal::lock());

  // Removes a task, waking the dispatcher if it is the last task.
  void DeregisterTask(Task& task) PW_UNLOCK_FUNCTION(internal::lock()) {
    if (has_tasks()) {
      task.UnpostAndReleaseRef();
    } else {
      Wake(&task);
    }
  }

  Task* PopTaskToRunLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  static void UnpostTaskList(containers::future::IntrusiveList<Task>& list)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  void RemoveWokenTaskLocked(Task& task)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    task.unlist();
  }
  void RemoveSleepingTaskLocked(Task& task)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    task.unlist();
  }
  void AddSleepingTaskLocked(Task& task)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    sleeping_.push_front(task);
  }
  void AddWokenTaskLocked(Task& task)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    woken_.push_back(task);
  }

  // True if any tasks are registered with the dispatcher.
  bool has_tasks() const PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    return !woken_.empty() || !sleeping_.empty();
  }

  void LogTaskWakers(const Task& task)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  // Checks if `task` contains a value and posts it to the dispatcher as an
  // allocated task. Returns true if the task posted successfully.
  template <typename T>
  bool PostAllocatedTask(const SharedPtr<T>& task)
      PW_LOCKS_EXCLUDED(internal::lock()) {
    return PostAllocatedTask(
        task.get(),
        task.GetControlBlock(
            allocator::internal::ControlBlockHandle::GetInstance_DO_NOT_USE()));
  }

  bool PostAllocatedTask(Task* task,
                         allocator::internal::ControlBlock* control_block)
      PW_LOCKS_EXCLUDED(internal::lock());

#if defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")
  // Invokes a member coroutine without `std::invoke`, since standard library
  // `std::invoke` lacks `PW_ATTRIBUTE_CORO_WRAPPER` and triggers `-Wdangling`
  // when returning `Coro<T>`.
  template <auto kCoroMemberFunc, typename Receiver, typename... Args>
  [[nodiscard]] auto PostSharedMemberCoro(CoroContext coro_cx,
                                          Receiver&& receiver,
                                          Args&&... args)
      PW_LOCKS_EXCLUDED(internal::lock()) {
    using Class =
        typename internal::MemberPointerClass<decltype(kCoroMemberFunc)>::type;
    return Post(coro_cx.allocator(),
                (internal::DereferenceIfNeeded<Class>(
                     std::forward<Receiver>(receiver)).*
                 kCoroMemberFunc)(coro_cx, std::forward<Args>(args)...));
  }
#endif  // defined(__cpp_impl_coroutine) && __has_include("pw_async2/coro.h")

  // Tasks are stored in doubly-linked lists so that they can be removed in
  // constant time from any position, e.g. when a sleeping task is woken. Each
  // task is in at most one of these lists at a time.
  containers::future::IntrusiveList<Task> woken_
      PW_GUARDED_BY(internal::lock());
  containers::future::IntrusiveList<Task> sleeping_
      PW_GUARDED_BY(internal::lock());

  // Counts pending DoWake() calls (really should only ever be 1). This is
  // necessary to prevent the Dispatcher from being destroyed while DoWake() is
  // running, since the lock is not held at that time.
  std::atomic<uint8_t> wakes_pending_ = 0;

  // Indicates that this Dispatcher should be woken when Wake() is called. This
  // prevents unnecessary wakes when, for example, multiple wakers wake the same
  // task or multiple tasks are posted before the dipsatcher runs.
  bool wants_wake_ PW_GUARDED_BY(internal::lock()) = false;
  bool terminated_ PW_GUARDED_BY(internal::lock()) = false;
};

/// @endsubmodule

}  // namespace pw::async2

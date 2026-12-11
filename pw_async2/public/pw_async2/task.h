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

#include "pw_allocator/internal/control_block.h"
#include "pw_allocator/shared_ptr.h"
#include "pw_assert/assert.h"
#include "pw_async2/internal/lock.h"
#include "pw_async2/poll.h"
#include "pw_async2/waker.h"
#include "pw_containers/intrusive_forward_list.h"
#include "pw_containers/intrusive_list.h"
#include "pw_log/tokenized_args.h"
#include "pw_sync/lock_annotations.h"

namespace pw::async2 {

/// @submodule{pw_async2,tasks}

/// Generates a token for use as a task name.
#define PW_ASYNC_TASK_NAME(name) PW_LOG_TOKEN_EXPR("pw_async2", name)

class Dispatcher;
class Task;

/// Whether to store or discard a task's return value in task wrappers such as
/// `FutureTask` or `RunOnceTask`.
enum class ReturnValuePolicy : bool { kKeep, kDiscard };

/// @endsubmodule

/// @submodule{pw_async2,context}

/// Asynchronous context for functions running on a `Dispatcher`.
///
/// `Context` objects are provided when a task is run by a `Dispatcher`. The
/// `Context&` is passed to `Task::Pend`, and can be passed to futures, other
/// tasks, or other async operations. The primary purpose of a `Context` is to
/// allow async code to store wakers with `PW_ASYNC_STORE_WAKER`.
class Context {
 public:
  Context(const Context&) = delete;
  Context(Context&&) = delete;

  Context& operator=(const Context&) = delete;
  Context& operator=(Context&&) = delete;

  /// Queues the current `Task::Pend` to run again in the future, possibly after
  /// other work is performed. Return `Pending()` after calling it.
  ///
  /// This may be used by `Task` implementations that wish to provide additional
  /// fairness by yielding to the dispatch loop rather than perform too much
  /// work in a single iteration.
  ///
  /// This is semantically equivalent to calling:
  ///
  /// @code{.cpp}
  ///   Waker waker;
  ///   PW_ASYNC_STORE_WAKER(cx, waker, ...);
  ///   waker.Wake();
  /// @endcode
  void ReEnqueue() PW_LOCKS_EXCLUDED(internal::lock());

  /// Indicates that the task has not completed, but that it also does not need
  /// to register a waker and go to sleep. This results in the task being
  /// removed from the dispatcher, requiring it to be manually re-posted with
  /// `Dispatcher::Post` to run again. Use it as `return cx.Unschedule();`.
  PendingType Unschedule();

  /// Returns whether the provided dispatcher is the dispatcher running the
  /// task.
  ///
  /// This is helpful for subsystems that require their components to run on a
  /// single dispatcher. Futures can verify that they are only being pended by
  /// the correct dispatcher.
  [[nodiscard]] bool IsSameDispatcher(const Dispatcher& dispatcher) const;

  /// Returns whether `task` is registered on the dispatcher running the current
  /// task.
  [[nodiscard]] bool IsSameDispatcher(const Task& task) const;

 private:
  friend class Task;

  constexpr Context() = default;
};

/// @endsubmodule

/// @submodule{pw_async2,tasks}

/// Result from `Dispatcher::RunTask`. Reports the state of the task when it
/// finished running.
enum class RunTaskResult {
  /// The task is still posted to the dispatcher.
  kActive,

  /// The task was removed from the dispatcher by another thread.
  kDeregistered,

  /// The task finished running.
  kCompleted,
};

/// A task which may complete one or more asynchronous operations.
///
/// The `Task` interface is commonly implemented by users wishing to schedule
/// work on an  asynchronous `Dispatcher`. To do this, users may subclass
/// `Task`, providing an implementation of the `DoPend` method which advances
/// the state of the `Task` as far as possible before yielding back to the
/// `Dispatcher`.
///
/// This process works similarly to cooperatively-scheduled green threads or
/// coroutines, with a `Task` representing a single logical "thread" of
/// execution. Unlike some green thread or coroutine implementations, `Task`
/// does not imply a separately-allocated stack: `Task` state is most commonly
/// stored in fields of the `Task` subclass.
///
/// Tasks are the top level of an async system. A task is posted directly to a
/// `Dispatcher`, and it is heavier than a future because it holds lists and
/// other dispatcher metadata.
///
/// Once defined by a user, `Task`s may be run by passing them to a `Dispatcher`
/// via `Dispatcher::Post`. The `Dispatcher` will then `Pend` the `Task` every
/// time that the `Task` indicates it is able to make progress.
///
/// A task usually stores its futures as members, because they must persist
/// between calls to `DoPend`. Create each future inside `DoPend`, when
/// `is_pendable()` returns `false`, and not in the constructor.
///
/// @example{pw_async2/examples/channel.cc,pw_async2-task-receive-and-print}
///
/// # Lifetime
/// A `Task` must not be destroyed while it is registered with a `Dispatcher`.
/// A task is registered from when it is posted until it completes or is
/// deregistered. To make sure that a task is not registered when it is
/// destroyed, do one of the following:
///
/// - Wait for the task to complete. From another thread, call `BlockingJoin`.
/// - Call `Deregister` before the task is destroyed, typically in the
///   destructor of a `final` subclass. Never call `Deregister` from inside the
///   task's own `DoPend`, or while holding a lock that `DoPend` acquires.
/// - Make sure that the task outlives its `Dispatcher`.
/// - Use dynamic task lifetimes. Allocate and post a task with the
///   @ref Dispatcher::Post "Dispatcher::Post(allocator, ...)" overloads, or
///   post a `SharedPtr<Task>` with `Dispatcher::PostShared`.
class Task : public containers::future::IntrusiveList<Task>::Item,
             private Context {
 public:
  /// Creates a task with the specified name. To generate a name token, use the
  /// `PW_ASYNC_TASK_NAME` macro, e.g.
  ///
  /// @code{.cpp}
  /// class MyTask : public pw::async2::Task {
  ///  public:
  ///   MyTask() : pw::async2::Task(PW_ASYNC_TASK_NAME("MyTask")) {}
  /// };
  /// @endcode
  explicit constexpr Task(log::Token name = kDefaultName) : name_(name) {}

  Task(const Task&) = delete;
  Task(Task&&) = delete;
  Task& operator=(const Task&) = delete;
  Task& operator=(Task&&) = delete;

  /// The task must not be registered with a `Dispatcher` upon destruction.
  /// Tasks are deregistered automatically upon completion or when
  /// `Dispatcher::Terminate()` is called. The dispatchers that `pw_async2`
  /// provides call it in their destructors. This is necessary to ensure that
  /// neither the `Dispatcher` nor `Waker` reference the `Task` object after
  /// destruction.
  ///
  /// Destroying a registered task fails an assertion in debug builds.
  ///
  /// The `Task` destructor cannot perform this deregistration. Other threads
  /// may be polling the task, and since the subclass destructor runs first,
  /// subclass state accessed by `Pend` would be invalidated before the base
  /// destructor could deregister the task.
  virtual ~Task();

  /// A public interface for `DoPend`.
  ///
  /// `DoPend` is normally invoked by a `Dispatcher` after a `Task` has been
  /// `Post`ed.
  ///
  /// This wrapper should only be called by `Task`s delegating to other
  /// `Task`s. For example, a `class MainTask` might have separate fields for
  /// `TaskA` and `TaskB`, and could invoke `Pend` on these types within its own
  /// `DoPend` implementation. Prefer to compose futures instead.
  Poll<> Pend(Context& cx) { return DoPend(cx); }

  /// Whether or not the `Task` is registered with a `Dispatcher`.
  ///
  /// Returns `true` after this `Task` is passed to `Dispatcher::Post` until one
  /// of the following occurs:
  ///
  /// - This `Task` returns `Ready` from its `Pend` method.
  /// - This `Task` returns `Context::Unschedule()` from `DoPend`.
  /// - `Task::Deregister` is called.
  /// - The associated `Dispatcher` is terminated or destroyed.
  bool IsRegistered() const;

  /// Deregisters this `Task` from the linked `Dispatcher` and any associated
  /// `Waker` values. Does nothing if the task is not registered.
  ///
  /// This must not be invoked from inside this task's `DoPend` function, or
  /// while holding a lock that `DoPend` acquires, as this will result in a
  /// deadlock.
  ///
  /// Deregister will *not* destroy the underlying `Task`. The task can be
  /// posted again.
  ///
  /// @note If this task's `Pend` method is currently being run on the
  /// dispatcher, this method will block until `Pend` completes.
  ///
  /// @warning This method cannot guard against the dispatcher itself being
  /// destroyed, so this method must not be called concurrently with destruction
  /// of the dispatcher associated with this `Task`.
  void Deregister() PW_LOCKS_EXCLUDED(internal::lock());

  /// Blocks this thread until the task finishes running or is deregistered.
  /// Returns immediately if the task is not registered.
  ///
  /// @pre The task must be posted to a `Dispatcher` that runs in a different
  /// thread. Calling `BlockingJoin` from the thread that runs the dispatcher
  /// deadlocks.
  void BlockingJoin() PW_LOCKS_EXCLUDED(internal::lock());

 protected:
  /// Alias Context here so subclasses don't try to look up the private base.
  /// Do NOT use this alias directly (`Task::Context`); instead, use
  /// `pw::async2::Context`.
  using Context = ::pw::async2::Context;

 private:
  friend class Dispatcher;
  friend class Waker;
  friend Context;

  static constexpr log::Token kDefaultName =
      PW_LOG_TOKEN("pw_async2", "(anonymous)");

  /// Attempts to deregister this task.
  ///
  /// If the task is currently running, this will return false and the task
  /// will not be deregistered.
  bool TryDeregister() PW_LOCKS_EXCLUDED(internal::lock());

  /// Attempts to advance this `Task` to completion.
  ///
  /// This method should not perform synchronous waiting, as doing so may block
  /// the main `Dispatcher` loop and prevent other `Task`s from
  /// progressing. Because of this, `Task`s should not invoke blocking
  /// `Dispatcher` methods such as `RunToCompletion`.
  ///
  /// `Task`s should also avoid invoking `RunUntilStalled` on their own
  /// `Dispatcher`.
  ///
  /// Returns `Ready` if complete, or `Pending` if the `Task` was not yet
  /// able to complete.
  ///
  /// If `Pending` is returned, the `Task` must ensure it is woken up when
  /// it is able to make progress. To do this, `Task::Pend` must arrange for
  /// `Waker::Wake` to be called, either by storing a copy of the `Waker`
  /// away to be awoken by another system (such as an interrupt handler).
  ///
  /// The dispatcher crashes if `DoPend` returns `Pending` and the task has no
  /// stored waker. A common cause is creating a future and returning `Pending`
  /// without pending it. To return without a waker, use `Context::ReEnqueue`
  /// or `Context::Unschedule`.
  virtual Poll<> DoPend(Context&) = 0;

  // Sets this task to use the provided dispatcher.
  void PostTo(Dispatcher& dispatcher)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    PW_DASSERT(state_ == State::kUnposted);
    PW_DASSERT(dispatcher_ == nullptr);
    state_ = State::kWoken;
    dispatcher_ = &dispatcher;
  }

  // Removes the task from the dispatcher. Returns the ControlBlock* if the
  // dispatcher has a shared reference to this task.
  allocator::internal::ControlBlock* Unpost()
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  // Unposts and releases the dispatcher's shared reference to the task, if any.
  // Unconditionally releases the lock since it cannot be held while a task
  // destructor is called.
  void UnpostAndReleaseRef() PW_UNLOCK_FUNCTION(internal::lock());

  // Unposts and releases the dispatcher's shared reference to the task, if any.
  // If the dispatcher has a shared reference to the task, the lock is
  // released to destroy the task, then reacquired. This should ONLY be called
  // from the Dispatcher's destructor, since no tasks should be posted or run
  // while the Dispatcher is being destroyed.
  void UnpostAndReleaseRefFromDispatcherDestructor()
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  void MarkRunning() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    state_ = State::kRunning;
  }

  // Called by the dispatcher to run this task. The task has already been marked
  // as running.
  RunTaskResult RunInDispatcher() PW_LOCKS_EXCLUDED(internal::lock());

  // Called by a waker or by Context::ReEnqueue() to wake this task.
  void Wake() PW_UNLOCK_FUNCTION(internal::lock());

  // Unlinks all `Waker` objects associated with this `Task.`
  void RemoveAllWakersLocked() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());

  // Adds a `Waker` to the linked list of `Waker`s tracked by this `Task`.
  void AddWakerLocked(Waker& waker)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    waker.unlist();
    pending_wakers_.push_front(waker);
  }

  // Adds a waker to `woken_wakers_`.
  //
  // If a task is woken concurrently while Pend() is executing, its waker is
  // pushed to the `woken_wakers_` list for the next execution. If `DoPend`
  // returns `Ready` during this execution, then the waker will be removed from
  // `woken_wakers_` through the `Waker::Clear()` method.
  void AddWokenWakerLocked(Waker& waker)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    waker.unlist();
    woken_wakers_.push_front(waker);
  }

  // Removes a `Waker` from the linked list of `Waker`s tracked by this `Task`.
  //
  // Precondition: the provided waker *must* be in the list of `Waker`s tracked
  // by this `Task`.
  void RemoveWakerLocked(Waker& waker)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    waker.unlist();
  }

  void ReleaseSharedRef(allocator::internal::ControlBlock* control_block)
      PW_LOCKS_EXCLUDED(internal::lock()) {
    // Create a SharedPtr to decrement the ref count and possibly delete this.
    SharedPtr<Task> temp(this, control_block);
  }

  // Sets the control block for an allocated BEFORE the task is posted. Since
  // the task hasn't been posted yet, it's not necessary to hold the lock.
  void SetControlBlockBeforePosted(
      allocator::internal::ControlBlock& control_block)
      PW_NO_LOCK_SAFETY_ANALYSIS {
    control_block_ = &control_block;
  }

  enum class State : unsigned char {
    kUnposted,
    kSleeping,
    kRunning,
    kDeregisteredButRunning,
    kWokenWhileRunning,
    kWoken,
  };

  // The current state of the task.
  State state_ PW_GUARDED_BY(internal::lock()) = State::kUnposted;

  // Indicates whether this task needs a waker if it is Pending.
  enum : bool {
    kWakerNeeded,
    kNoWakerNeeded
  } waker_requirement_ = kWakerNeeded;

  // Optional user-facing name for the task. If set, it will be included in
  // debug logs.
  log::Token name_;

  // A pointer to the dispatcher this task is associated with.
  //
  // This will be non-null when `state_` is anything other than `kUnposted`.
  //
  // This value must be cleared by the dispatcher upon destruction in order to
  // prevent null access.
  Dispatcher* dispatcher_ PW_GUARDED_BY(internal::lock()) = nullptr;

  // The memory block that contains this task, if it was dynamically allocated.
  allocator::internal::ControlBlock* control_block_
      PW_GUARDED_BY(internal::lock()) = nullptr;

  // Linked list of `Waker`s that may awaken this `Task`.
  IntrusiveForwardList<Waker> pending_wakers_ PW_GUARDED_BY(internal::lock());
  // Linked list of `Waker`s that have awakened this `Task` but are not yet
  // handled.
  IntrusiveForwardList<Waker> woken_wakers_ PW_GUARDED_BY(internal::lock());
};

/// @endsubmodule

/// @submodule{pw_async2,context}

inline PendingType Context::Unschedule() {
  static_cast<Task&>(*this).waker_requirement_ = Task::kNoWakerNeeded;
  return Pending();
}

inline void Context::ReEnqueue() PW_LOCKS_EXCLUDED(internal::lock()) {
  internal::lock().lock();
  static_cast<Task&>(*this).Wake();  // Releases the lock.
}

inline bool Context::IsSameDispatcher(const Dispatcher& dispatcher) const
    PW_NO_LOCK_SAFETY_ANALYSIS {
  return static_cast<const Task&>(*this).dispatcher_ == &dispatcher;
}

inline bool Context::IsSameDispatcher(const Task& task) const
    PW_NO_LOCK_SAFETY_ANALYSIS {
  return static_cast<const Task&>(*this).dispatcher_ == task.dispatcher_;
}

/// @endsubmodule

}  // namespace pw::async2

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

#include <mutex>
#include <utility>

#include "pw_assert/assert.h"
#include "pw_async2/internal/config.h"
#include "pw_async2/internal/lock.h"
#include "pw_containers/intrusive_forward_list.h"
#include "pw_log/tokenized_args.h"
#include "pw_sync/lock_annotations.h"

namespace pw::async2 {

class Context;
class Task;
class Waker;

namespace internal {

template <typename Callable>
[[nodiscard]] constexpr auto InvokeWithNodiscard(Callable&& callable) {
  return callable();
}

[[nodiscard]] bool CloneWaker(Waker& waker_in,
                              Waker& waker_out,
                              log::Token wait_reason)
    PW_LOCKS_EXCLUDED(internal::lock());

[[nodiscard]] bool StoreWaker(Context& context,
                              Waker& waker_out,
                              log::Token wait_reason)
    PW_LOCKS_EXCLUDED(internal::lock());

}  // namespace internal

/// @submodule{pw_async2,wakers}

/// Attempts to store a waker associated with the current context into
/// `waker_out`. Crashes if the waker cannot be stored into `waker_out` due to
/// the target waker already referencing a different task. Storing a waker for
/// the same task again replaces the previous one.
///
/// When the stored waker is later awoken with `pw::async2::Waker::Wake`, the
/// `pw::async2::Task` will be awoken and its `DoPend` method will be invoked
/// again.
///
/// @param[in] context The `Context&` of the task that is running.
/// @param[out] waker_out The `Waker` to store into.
/// @param[in] wait_reason_string A human-readable description of why the task
///     is blocked. It must be a string literal. If the module configuration
///     option `PW_ASYNC2_DEBUG_WAIT_REASON` is set, this string will be stored
///     with the waker and reported by `Dispatcher::LogRegisteredTasks` when
///     its associated task is blocked.
#define PW_ASYNC_STORE_WAKER(context, waker_out, wait_reason_string)      \
  do {                                                                    \
    bool waker_had_space =                                                \
        PW_ASYNC_TRY_STORE_WAKER(context, waker_out, wait_reason_string); \
    PW_ASSERT(waker_had_space);                                           \
  } while (0)

/// Attempts to store a waker associated with the current context into
/// `waker_out`. If the waker cannot be stored into `waker_out` due to the
/// target waker already referencing a different task, returns `false` and
/// does not modify it.
///
/// When the stored waker is later awoken with `pw::async2::Waker::Wake`, the
/// `pw::async2::Task` will be awoken and its `DoPend` method will be invoked
/// again.
///
/// @param[in] context The `Context&` of the task that is running.
/// @param[out] waker_out The `Waker` to store into.
/// @param[in] wait_reason_string A human-readable description of why the task
///     is blocked. It must be a string literal. If the module configuration
///     option `PW_ASYNC2_DEBUG_WAIT_REASON` is set, this string will be stored
///     with the waker and reported by `Dispatcher::LogRegisteredTasks` when
///     its associated task is blocked.
#define PW_ASYNC_TRY_STORE_WAKER(context, waker_out, wait_reason_string) \
  _PW_ASYNC_TRY_GET_WAKER(::pw::async2::internal::StoreWaker,            \
                          context,                                       \
                          waker_out,                                     \
                          wait_reason_string)

/// Attempts to store a waker associated with `waker_in` into `waker_out`.
/// Crashes if the waker cannot be stored into `waker_out` due to the target
/// waker already referencing a different task. This includes the case where
/// `waker_in` is empty and `waker_out` is not.
///
/// When the stored waker is later awoken with `pw::async2::Waker::Wake`, the
/// `pw::async2::Task` will be awoken and its `DoPend` method will be invoked
/// again.
///
/// @param[in] waker_in The `Waker` to copy the task from.
/// @param[out] waker_out The `Waker` to store into.
/// @param[in] wait_reason_string A human-readable description of why the task
///     is blocked. It must be a string literal. If the module configuration
///     option `PW_ASYNC2_DEBUG_WAIT_REASON` is set, this string will be stored
///     with the waker and reported by `Dispatcher::LogRegisteredTasks` when
///     its associated task is blocked.
#define PW_ASYNC_CLONE_WAKER(waker_in, waker_out, wait_reason_string)      \
  do {                                                                     \
    bool waker_had_space =                                                 \
        PW_ASYNC_TRY_CLONE_WAKER(waker_in, waker_out, wait_reason_string); \
    PW_ASSERT(waker_had_space);                                            \
  } while (0)

/// Attempts to store a waker associated with `waker_in` into `waker_out`. If
/// the waker cannot be stored into `waker_out` due to the target waker already
/// referencing a different task, returns `false` and does not modify it. This
/// includes the case where `waker_in` is empty and `waker_out` is not.
///
/// When the stored waker is later awoken with `pw::async2::Waker::Wake`, the
/// `pw::async2::Task` will be awoken and its `DoPend` method will be invoked
/// again.
///
/// @param[in] waker_in The `Waker` to copy the task from.
/// @param[out] waker_out The `Waker` to store into.
/// @param[in] wait_reason_string A human-readable description of why the task
///     is blocked. It must be a string literal. If the module configuration
///     option `PW_ASYNC2_DEBUG_WAIT_REASON` is set, this string will be stored
///     with the waker and reported by `Dispatcher::LogRegisteredTasks` when
///     its associated task is blocked.
#define PW_ASYNC_TRY_CLONE_WAKER(waker_in, waker_out, wait_reason_string) \
  _PW_ASYNC_TRY_GET_WAKER(::pw::async2::internal::CloneWaker,             \
                          waker_in,                                       \
                          waker_out,                                      \
                          wait_reason_string)

/// @endsubmodule

// Base implementation of the TRY_{STORE,CLONE}_WAKER macros.
#define _PW_ASYNC_TRY_GET_WAKER(func, source, waker_out, wait_reason_string) \
  ::pw::async2::internal::InvokeWithNodiscard(                               \
      [&]() PW_NO_LOCK_SAFETY_ANALYSIS {                                     \
        [[maybe_unused]] constexpr const char*                               \
            pw_async2_wait_reason_must_be_string = wait_reason_string;       \
        constexpr ::pw::log::Token pw_async2_wait_reason =                   \
            PW_LOG_TOKEN("pw_async2", wait_reason_string);                   \
        return func(source, waker_out, pw_async2_wait_reason);               \
      })

/// @submodule{pw_async2,wakers}

/// A `Waker` is a handle used to notify the dispatcher that a blocked `Task`
/// may continue to make progress.
///
/// `Waker` is a low-level primitive, and most async code should not use one
/// directly. Tasks run async operations through `Future` objects, which
/// internally store and manage wakers when they return `Pending()`, and are
/// woken by future providers once they can proceed. Use a `Waker` (or
/// preferably, `FutureCore`, which manages one) if you are implementing a
/// custom leaf future, or in a manual low-level async API.
///
/// To make a task wait, store a `Waker` for it with `PW_ASYNC_STORE_WAKER` and
/// return `Pending()`. When the task can proceed, call `Wake()` on the `Waker`
/// to schedule the task to run again. Before the task next returns
/// `Pending()`, store the `Waker` again or clear it. Otherwise, the task
/// crashes.
///
/// A `Waker` may outlive its `Task` and `Dispatcher`. A task clears all of its
/// wakers when it completes or is deregistered, including when its dispatcher
/// is terminated.
///
/// All `Waker` operations are thread-safe. `Wake()` is also interrupt-safe if
/// `DoWake()` of the associated `Dispatcher` is interrupt-safe, as it is for
/// `BasicDispatcher` and `NotifiedDispatcher`.
class Waker : public pw::IntrusiveForwardList<Waker>::Item {
 public:
  constexpr Waker() = default;

  Waker(Waker&& other) noexcept PW_LOCKS_EXCLUDED(internal::lock()) {
    *this = std::move(other);
  }

  /// Replaces this `Waker` with `other`, leaving `other` empty.
  Waker& operator=(Waker&& other) noexcept PW_LOCKS_EXCLUDED(internal::lock());

  ~Waker() noexcept { Clear(); }

  /// Schedules the associated `Task` (if any) to run again.
  ///
  /// Does nothing if empty, and repeated calls before the task runs are
  /// idempotent.
  void Wake() PW_LOCKS_EXCLUDED(internal::lock());

  /// Returns `true` if this `Waker` does not reference a `Task`.
  ///
  /// A `Waker` is empty when default-constructed, moved from, cleared with
  /// `Clear()`, or after its `Task` completes, is deregistered, or its
  /// `Dispatcher` is terminated.
  [[nodiscard]] bool IsEmpty() const PW_LOCKS_EXCLUDED(internal::lock());

  /// Clears this `Waker` without waking its `Task`, making `IsEmpty()` `true`.
  void Clear() PW_LOCKS_EXCLUDED(internal::lock());

 private:
  friend class Task;
  friend class Dispatcher;

  friend bool internal::CloneWaker(Waker& waker_in,
                                   Waker& waker_out,
                                   log::Token wait_reason);

  friend bool internal::StoreWaker(Context& context,
                                   Waker& waker_out,
                                   log::Token wait_reason);

  void set_wait_reason([[maybe_unused]] log::Token wait_reason)
      PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
#if PW_ASYNC2_DEBUG_WAIT_REASON
    wait_reason_ = wait_reason;
#endif  // PW_ASYNC2_DEBUG_WAIT_REASON
  }

  bool TrySetTask(Context& context, log::Token wait_reason)
      PW_LOCKS_EXCLUDED(internal::lock());

  // Creates a second `Waker` from this `Waker`.
  //
  // `Clone` is made explicit in order to allow for easier tracking of the
  // different `Waker`s that may wake up a `Task`.
  //
  // This operation is guaranteed to be thread-safe.
  bool CloneInto(Waker& waker_out, log::Token wait_reason)
      PW_LOCKS_EXCLUDED(internal::lock());

  void RemoveTask() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock());
  void RemoveTaskIfSet() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    if (task_ != nullptr) {
      RemoveTask();
    }
  }

  void ClearTask() PW_EXCLUSIVE_LOCKS_REQUIRED(internal::lock()) {
    task_ = nullptr;
  }

  // The `Task` to poll when awoken.
  Task* task_ PW_GUARDED_BY(internal::lock()) = nullptr;

#if PW_ASYNC2_DEBUG_WAIT_REASON
  log::Token wait_reason_ PW_GUARDED_BY(internal::lock()) = log::kDefaultToken;
#endif  // PW_ASYNC2_DEBUG_WAIT_REASON
};

/// @endsubmodule

namespace internal {

inline bool CloneWaker(Waker& waker_in,
                       Waker& waker_out,
                       log::Token wait_reason) {
  return waker_in.CloneInto(waker_out, wait_reason);
}

inline bool StoreWaker(Context& context,
                       Waker& waker_out,
                       log::Token wait_reason) {
  return waker_out.TrySetTask(context, wait_reason);
}

}  // namespace internal
}  // namespace pw::async2

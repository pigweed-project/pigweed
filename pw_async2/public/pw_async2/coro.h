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
#pragma once

#include <concepts>
#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

#include "pw_allocator/allocator.h"
#include "pw_allocator/deallocator.h"
#include "pw_assert/assert.h"
#include "pw_async2/future.h"
#include "pw_async2/poll.h"
#include "pw_async2/task.h"
#include "pw_function/function.h"
#include "pw_preprocessor/compiler.h"
#include "pw_result/result.h"
#include "pw_status/status.h"
namespace pw::async2 {
namespace internal {

[[noreturn]] void CrashDueToCoroutineAllocationFailure();

struct NoOpAllocFailureHandler {
  void operator()() const noexcept {}
};

class CoroPromiseBase;

}  // namespace internal

// Forward-declare coroutine types so that they can be referenced by the
// promise type APIs.
template <typename T>
class PW_ATTRIBUTE_CORO_RETURN_TYPE PW_ATTRIBUTE_CORO_LIFETIME_BOUND Coro;

class Dispatcher;

template <typename T>
class [[nodiscard]] PW_ATTRIBUTE_CORO_RETURN_TYPE
    PW_ATTRIBUTE_CORO_LIFETIME_BOUND Generator;

template <typename T, typename Handler>
class FallibleCoro;

/// For projects using C++20, `pw_async2` supports coroutines through `Coro`.
/// A coroutine expresses asynchronous logic in a sequential style, so there is
/// no explicit state machine to write. The `co_await` keyword suspends the
/// coroutine until an asynchronous operation is ready.
///
/// A coroutine always dynamically allocates its frame. It uses the allocator
/// in the `CoroContext` that it takes as its first parameter.
///
/// @submodule{pw_async2,coroutines}

/// Context required for creating and executing coroutines.
class CoroContext {
 public:
  /// Creates a `CoroContext`, which uses the provided allocator to allocate
  /// coroutine state. A `CoroContext` may be used to invoke other coroutines.
  ///
  /// Supports implicit conversion to simplify creating coroutines.
  ///
  /// The allocator must outlive every coroutine created with the `CoroContext`.
  constexpr CoroContext(Allocator& allocator) : allocator_(&allocator) {}

  constexpr CoroContext(const CoroContext&) = default;
  constexpr CoroContext& operator=(const CoroContext&) = default;

 private:
  friend class Dispatcher;
  friend class internal::CoroPromiseBase;

  constexpr Allocator& allocator() const { return *allocator_; }

  Allocator* allocator_;
};

/// @endsubmodule

// The internal coroutine API implementation details enabling `Coro<T>`.
//
// Users of `Coro<T>` need not concern themselves with these details, unless
// they think it sounds like fun ;)
namespace internal {

/// A wrapper for `std::coroutine_handle` that assumes unique ownership of the
/// underlying `PromiseType`. This is an internal type and not part of the
/// public `pw_async2` API.
///
/// This type will `destroy()` the underlying promise in its destructor, or
/// when `Release()` is called.
template <typename PromiseType>
class OwningCoroutineHandle final {
 public:
  // Construct a null (`!IsValid()`) handle.
  constexpr OwningCoroutineHandle(std::nullptr_t) : promise_handle_(nullptr) {}

  static constexpr OwningCoroutineHandle AllocationFailed() {
    return OwningCoroutineHandle(State::kAllocationFailed);
  }

  /// Take ownership of `promise_handle`.
  OwningCoroutineHandle(std::coroutine_handle<PromiseType>&& promise_handle)
      : promise_handle_(std::move(promise_handle)),
        state_(promise_handle_ != nullptr ? State::kValid : State::kEmpty) {}

  // Empty out `other` and transfers ownership of its `promise_handle`
  // to `this`.
  OwningCoroutineHandle(OwningCoroutineHandle&& other) noexcept
      : promise_handle_(std::exchange(other.promise_handle_, nullptr)),
        state_(std::exchange(other.state_, State::kEmpty)) {}

  // Empty out `other` and transfers ownership of its `promise_handle`
  // to `this`.
  OwningCoroutineHandle& operator=(OwningCoroutineHandle&& other) noexcept {
    if (this != &other) {
      Release();
      promise_handle_ = std::exchange(other.promise_handle_, nullptr);
      state_ = std::exchange(other.state_, State::kEmpty);
    }
    return *this;
  }

  // `destroy()`s the underlying `promise_handle` if valid.
  ~OwningCoroutineHandle() { Release(); }

  // Return whether or not this value contains a `promise_handle`.
  //
  // This will return `false` if this `OwningCoroutineHandle` was
  // `nullptr`-initialized, moved from, or if `Release` or `MarkComplete` was
  // invoked.
  [[nodiscard]] bool IsValid() const { return state_ == State::kValid; }

  // Return whether the underlying coroutine has completed.
  [[nodiscard]] bool is_complete() const { return state_ == State::kCompleted; }

  // Return whether initial coroutine frame allocation failed.
  [[nodiscard]] bool allocation_failed() const {
    return state_ == State::kAllocationFailed;
  }

  // Return a reference to the underlying `PromiseType`.
  //
  // Precondition: `IsValid()` must be `true`.
  [[nodiscard]] PromiseType& promise() const {
    return promise_handle_.promise();
  }

  // Whether or not the underlying coroutine has completed.
  //
  // Precondition: `IsValid()` must be `true`.
  [[nodiscard]] bool done() const { return promise_handle_.done(); }

  // Resume the underlying coroutine.
  //
  // Precondition: `IsValid()` must be `true`, and `done()` must be
  // `false`.
  void resume() { promise_handle_.resume(); }

  // Invokes `destroy()` on the underlying promise.
  void Release() {
    // DOCSTAG: [pw_async2-coro-release]
    if (IsValid()) {
      promise_handle_.destroy();
    }
    promise_handle_ = nullptr;
    state_ = State::kEmpty;
    // DOCSTAG: [pw_async2-coro-release]
  }

  // Destroys the coroutine and marks this handle as completed.
  void MarkComplete() {
    Release();
    state_ = State::kCompleted;
  }

 private:
  enum class State : uint8_t {
    kEmpty,
    kValid,
    kAllocationFailed,
    kCompleted,
  };

  constexpr explicit OwningCoroutineHandle(State state)
      : promise_handle_(nullptr), state_(state) {}

  std::coroutine_handle<PromiseType> promise_handle_;
  State state_ = State::kEmpty;
};

// Forward-declare the wrapper type for values passed to `co_await`.
template <typename CoroOrFuture, typename PromiseType>
class Awaitable;

template <typename T>
struct is_coro : std::false_type {};

template <typename T>
struct is_coro<Coro<T>> : std::true_type {};

template <typename T>
concept IsCoro = is_coro<T>::value;

template <typename T>
struct is_fallible_coro : std::false_type {};

template <typename T, typename Handler>
struct is_fallible_coro<FallibleCoro<T, Handler>> : std::true_type {};

template <typename T>
concept IsFallibleCoro = is_fallible_coro<T>::value;

enum class CoroState : uint8_t {
  kPending,
  kAborted,
  kReady,
};

using CoroPollStatus =
    ::pw::StatusOf<CoroState::kReady, ::pw::StatusMessages::kDisabled>;

template <typename T>
using CoroPoll = ::pw::Result<T, CoroPollStatus>;

template <typename T>
class ReturnValueHandler {
 public:
  constexpr ReturnValueHandler() : value_() {}

  template <typename U>
    requires(!std::is_same_v<std::remove_cvref_t<U>, ReturnValueHandler> &&
             std::constructible_from<T, U>)
  constexpr explicit ReturnValueHandler(U&& value)
      : value_(std::forward<U>(value)) {}

  constexpr T operator()() { return std::move(value_); }

 private:
  T value_;
};

template <typename Handler, typename T>
concept AllocFailureHandler =
    std::invocable<Handler> &&
    (std::is_void_v<std::invoke_result_t<Handler>> ||
     (!std::is_void_v<T> &&
      std::convertible_to<std::invoke_result_t<Handler>, T>));

template <typename T, typename Handler>
struct AllocFailureFutureValueType {
  using HandlerResult = std::invoke_result_t<Handler>;
  using type = std::conditional_t<
      !std::is_void_v<T> && std::is_convertible_v<HandlerResult, T>,
      T,
      std::conditional_t<std::is_void_v<T>, void, std::optional<T>>>;
};

/// The `promise_type` of `Coro<T>`. This is an internal implementation detail,
/// and not part of the public `pw_async2` API.
///
/// To understand this type, reference C++20 coroutine API documentation.
class CoroPromiseBase {
  static constexpr std::align_val_t kDefaultAlign =
      static_cast<std::align_val_t>(alignof(std::max_align_t));

 public:
  // Do not begin executing the `Coro<T>` until `resume()` has been invoked
  // for the first time.
  std::suspend_always initial_suspend() { return {}; }

  // Unconditionally suspend to prevent `destroy()` being invoked.
  //
  // The caller of `resume()` needs to first observe `done()` before the
  // state can be destroyed.
  //
  // Setting this to suspend means that the caller is responsible for invoking
  // `destroy()`.
  std::suspend_always final_suspend() noexcept { return {}; }

  // Ignore exceptions in coroutines.
  //
  // Pigweed is not designed to be used with exceptions: `Result` or a
  // similar type should be used to propagate errors.
  void unhandled_exception() { PW_ASSERT(false); }

  // Allocate the space for both this `CoroPromise<T>` and the coroutine state.
  //
  // This override does not accept alignment.
  template <typename... Args>
  static void* operator new(std::size_t size,
                            CoroContext coro_cx,
                            const Args&...) noexcept {
    return SharedNew(coro_cx, size, kDefaultAlign);
  }

  // Allocate the space for both this `CoroPromise<T>` and the coroutine state.
  //
  // This override accepts alignment.
  template <typename... Args>
  static void* operator new(std::size_t size,
                            std::align_val_t align,
                            CoroContext coro_cx,
                            const Args&...) noexcept {
    return SharedNew(coro_cx, size, align);
  }

  // Method-receiver form.
  //
  // This override does not accept alignment.
  template <typename MethodReceiver, typename... Args>
  static void* operator new(std::size_t size,
                            const MethodReceiver&,
                            CoroContext coro_cx,
                            const Args&...) noexcept {
    return SharedNew(coro_cx, size, kDefaultAlign);
  }

  // Method-receiver form.
  //
  // This accepts alignment.
  template <typename MethodReceiver, typename... Args>
  static void* operator new(std::size_t size,
                            std::align_val_t align,
                            const MethodReceiver&,
                            CoroContext coro_cx,
                            const Args&...) noexcept {
    return SharedNew(coro_cx, size, align);
  }

  // Deallocate the space for both this `CoroPromise<T>` and the coroutine
  // state.
  static void operator delete(void* ptr, std::size_t size) noexcept {
    SharedDelete(ptr, size, kDefaultAlign);
  }

  static void operator delete(void* ptr,
                              std::size_t size,
                              std::align_val_t align) noexcept {
    SharedDelete(ptr, size, align);
  }

  CoroPollStatus AdvanceAwaitable(Context& cx) {
    if (pending_awaitable_ == nullptr) {
      return CoroPollStatus();
    }
    const CoroPollStatus status =
        pending_awaitable_func_(pending_awaitable_, cx);
    if (status.ok()) {
      pending_awaitable_ = nullptr;
    }
    return status;
  }

  Deallocator& deallocator() const { return dealloc_; }

  template <typename AwaitableType>
  void SuspendAwaitable(AwaitableType& awaitable) {
    pending_awaitable_ = &awaitable;
    pending_awaitable_func_ = [](void* obj, Context& lambda_cx) {
      return static_cast<AwaitableType*>(obj)->Advance(lambda_cx);
    };
  }

 protected:
  CoroPromiseBase(CoroContext cx)
      : dealloc_(cx.allocator()), pending_awaitable_(nullptr) {}

 private:
  static void* SharedNew(CoroContext coro_cx,
                         std::size_t size,
                         std::align_val_t align) noexcept;

  static void SharedDelete(void* ptr,
                           std::size_t size,
                           std::align_val_t align) noexcept;

  Deallocator& dealloc_;

  // Attempt to complete the current awaitable value passed to `co_await`,
  // storing its return value inside the `Awaitable` object so that it can
  // be retrieved by the coroutine.
  //
  // Each `co_await` statement creates an `Awaitable` object whose `Pend`
  // method must be completed before the coroutine's `resume()` function can
  // be invoked.
  void* pending_awaitable_;
  CoroPollStatus (*pending_awaitable_func_)(void*, Context&);
};

template <typename T, typename Derived>
class TypedCoroPromise : public CoroPromiseBase {
 public:
  using value_type = T;

  // Get the `Coro<T>` after successfully allocating the coroutine space
  // and constructing `this`.
  Coro<T> get_return_object();

  // Create an invalid (nullptr) `Coro<T>` if `operator new` fails.
  static Coro<T> get_return_object_on_allocation_failure();

  // Indicate that allocation failed for a nested coroutine.
  void MarkNestedCoroutineAllocationFailure() {
    output_->reset(CoroPollStatus(CoroState::kAborted));
  }

  // Returns a reference to the `Context` passed in.
  Context& cx() { return *context_; }

  // Sets the `Context` to use when advancing the awaitable and the pointer
  // where to store return values.
  void SetContextAndOutput(Context& cx, internal::CoroPoll<T>& output) {
    context_ = &cx;
    this->output_ = &output;
  }

  // Coroutine API functions

  // Handle a `co_await` call by accepting either a future or a coroutine and
  // returning an `Awaitable` wrapper that yields a `value_type` once complete.
  template <typename CoroOrFuture>
    requires(!std::is_reference_v<CoroOrFuture>)
  Awaitable<CoroOrFuture, Derived> await_transform(
      CoroOrFuture&& coro_or_future) {
    return std::forward<CoroOrFuture>(coro_or_future);
  }

  template <typename CoroOrFuture>
  Awaitable<CoroOrFuture*, Derived> await_transform(
      CoroOrFuture& coro_or_future) {
    return &coro_or_future;
  }

 protected:
  using CoroPromiseBase::CoroPromiseBase;

  internal::CoroPoll<T>& output() const { return *output_; }

 private:
  Context* context_;
  internal::CoroPoll<T>* output_;
};

template <typename T>
class CoroPromise final : public TypedCoroPromise<T, CoroPromise<T>> {
 public:
  // Construct the `CoroPromise` using the arguments passed to a function
  // returning `Coro<T>`.
  //
  // The first argument *must* be a `CoroContext`. The other arguments are
  // unused, but must be accepted in order for this to compile.
  template <typename... Args>
  CoroPromise(CoroContext cx, const Args&...)
      : TypedCoroPromise<T, CoroPromise>(cx) {}

  // Method-receiver version.
  template <typename MethodReceiver, typename... Args>
  CoroPromise(const MethodReceiver&, CoroContext cx, const Args&...)
      : TypedCoroPromise<T, CoroPromise>(cx) {}

  // Store the `co_return` arg in the memory provided by the `Pend` wrapper.
  template <std::convertible_to<T> From>
  void return_value(From&& value) {
    this->output() = std::forward<From>(value);
  }
};

// Handle void-returning coroutines.
//
// C++ does not allow a promise type to declare both return_value() and
// return_void(), so use a specialization.
template <>
class CoroPromise<void> final
    : public TypedCoroPromise<void, CoroPromise<void>> {
 public:
  template <typename... Args>
  CoroPromise(CoroContext cx, const Args&...)
      : TypedCoroPromise<void, CoroPromise>(cx) {}

  template <typename MethodReceiver, typename... Args>
  CoroPromise(const MethodReceiver&, CoroContext cx, const Args&...)
      : TypedCoroPromise<void, CoroPromise>(cx) {}

  // Mark the output as ready.
  void return_void() { this->output().emplace(); }
};

template <typename T>
class GeneratorPromise final : public CoroPromiseBase {
 public:
  using value_type = T;

  template <typename... Args>
  GeneratorPromise(CoroContext cx, const Args&...)
      : CoroPromiseBase(cx), allocation_failed_(false) {}

  template <typename MethodReceiver, typename... Args>
  GeneratorPromise(const MethodReceiver&, CoroContext cx, const Args&...)
      : CoroPromiseBase(cx), allocation_failed_(false) {}

  Generator<T> get_return_object();

  static Generator<T> get_return_object_on_allocation_failure();

  std::suspend_always yield_value(T value) {
    current_value_ = std::move(value);
    return {};
  }

  void return_void() { current_value_.reset(); }

  bool has_value() const { return current_value_.has_value(); }

  std::optional<T> take_value() {
    std::optional<T> val = std::move(current_value_);
    current_value_.reset();
    return val;
  }

  Context& cx() { return *context_; }

  void SetContext(Context& cx) { context_ = &cx; }

  void MarkNestedCoroutineAllocationFailure() { allocation_failed_ = true; }

  bool allocation_failed() const { return allocation_failed_; }

  template <typename CoroOrFuture>
    requires(!std::is_reference_v<CoroOrFuture>)
  Awaitable<CoroOrFuture, GeneratorPromise> await_transform(
      CoroOrFuture&& coro_or_future) {
    return std::forward<CoroOrFuture>(coro_or_future);
  }

  template <typename CoroOrFuture>
  Awaitable<CoroOrFuture*, GeneratorPromise> await_transform(
      CoroOrFuture& coro_or_future) {
    return &coro_or_future;
  }

 private:
  std::optional<T> current_value_;
  Context* context_ = nullptr;
  bool allocation_failed_;
};

// The object created by invoking `co_await` in a `Coro<T>` function.
//
// This wraps a `Coro` or future and implements the awaitable interface expected
// by the standard coroutine API.
template <typename CoroOrFuture, typename PromiseType>
class Awaitable final {
 public:
  // The concrete type this Awaitable wraps.
  using await_type = std::remove_pointer_t<CoroOrFuture>;
  // The type produced by this awaitable.
  using value_type = typename await_type::value_type;

  Awaitable(CoroOrFuture&& coro_or_future)
      : state_(std::move(coro_or_future)), is_ready_(false) {}

  ~Awaitable() {
    if (is_ready_) {
      state_.result.~Value();
    } else {
      state_.coro_or_future.~CoroOrFuture();
    }
  }

  // Confirms that `await_suspend` must be invoked.
  bool await_ready() { return false; }

  // Returns whether or not the current coroutine should be suspended.
  //
  // This is invoked once as part of every `co_await` call after
  // `await_ready` returns `false`.
  //
  // In the process, this method attempts to complete the inner `await_type`
  // before suspending this coroutine.
  bool await_suspend(std::coroutine_handle<PromiseType> promise)
    requires(Future<await_type> && !IsCoro<await_type>)
  {
    Context& cx = promise.promise().cx();
    if (Advance(cx) == CoroState::kPending) {
      promise.promise().SuspendAwaitable(*this);
      return true;
    }
    return false;
  }

  bool await_suspend(const std::coroutine_handle<PromiseType>& promise)
    requires IsCoro<await_type>
  {
    Context& cx = promise.promise().cx();
    CoroPollStatus status = Advance(cx);
    if (status == CoroState::kPending) {
      promise.promise().SuspendAwaitable(*this);
      return true;
    }
    if (status == CoroState::kAborted) {
      promise.promise().MarkNestedCoroutineAllocationFailure();
      return true;
    }
    return false;
  }

  // Returns `return_value`.
  //
  // This is automatically invoked by the language runtime when the promise's
  // `resume()` method is called.
  std::add_rvalue_reference_t<value_type> await_resume()
    requires(!std::is_void_v<value_type>)
  {
    // await_resume() is never called after allocation failure because the
    // coroutine is destroyed instead of being resumed again.
    return std::move(state_.result);
  }

  void await_resume()
    requires(std::is_void_v<value_type>)
  {}

  // Attempts to complete the `CoroOrFuture` value, storing its return value
  // upon completion.
  //
  // This method must return `kReady` before the coroutine can be safely
  // resumed, as otherwise the return value will not be available when
  // `await_resume` is called to produce the result of `co_await`.
  CoroPollStatus Advance(Context& cx)
    requires(Future<await_type> && !IsCoro<await_type>)
  {
    Poll<value_type> poll_res(get().Pend(cx));
    if (poll_res.IsPending()) {
      return CoroPollStatus(CoroState::kPending);
    }
    state_.coro_or_future.~CoroOrFuture();
    new (&state_.result) Value(std::move(*poll_res));
    is_ready_ = true;
    return CoroPollStatus();
  }

  CoroPollStatus Advance(Context& cx)
    requires IsCoro<await_type>
  {
    if (!get().is_pendable()) {
      return CoroPollStatus(CoroState::kAborted);
    }
    auto result = get().PendCoro(cx);
    if (result.ok()) {
      state_.coro_or_future.~CoroOrFuture();
      if constexpr (std::is_void_v<value_type>) {
        new (&state_.result) Value();
      } else {
        new (&state_.result) Value(std::move(*result));
      }
      is_ready_ = true;
    }
    return result.status();
  }

 private:
  using Value =  // Use ReadyType instead of void
      std::conditional_t<std::is_void_v<value_type>, ReadyType, value_type>;

  await_type& get() {
    if constexpr (std::is_pointer_v<CoroOrFuture>) {
      return *state_.coro_or_future;
    } else {
      return state_.coro_or_future;
    }
  }

  union State {
    State(CoroOrFuture&& c_or_f) : coro_or_future(std::move(c_or_f)) {}
    ~State() {}

    CoroOrFuture coro_or_future;
    Value result;
  } state_;
  bool is_ready_;  // Tracks whether state_ contains a coro/future or its value
};

}  // namespace internal

/// @submodule{pw_async2,coroutines}

/// An asynchronous coroutine which implements the C++20 coroutine API.
///
/// # Why coroutines?
/// Coroutines allow a series of asynchronous operations to be written as
/// straight line code. Rather than manually writing a state machine, users can
/// `co_await` any `pw_async2` @ref pw::async2::Future "future" or another
/// coroutine.
///
/// # Allocation
/// Pigweed's `Coro<T>` API supports checked, fallible allocations with
/// `pw::Allocator`. The first argument to any coroutine function must be a
/// `CoroContext` passed by value (`CoroContext` is implicitly constructible
/// from `pw::Allocator&`). This allows the coroutine to allocate space for
/// asynchronously-held stack variables using the allocator of the
/// `CoroContext`.
///
/// If initial coroutine frame allocation fails, the returned `Coro<T>` is
/// invalid (`!coro.is_pendable()`). If a nested coroutine invoked via
/// `co_await` fails to allocate while the coroutine is running, the coroutine
/// aborts and unwinds its active coroutine frames.
///
/// Pending a `Coro<T>` directly when initial or nested allocation fails will
/// crash with `PW_CRASH` (note that `Dispatcher::Post` checks `is_pendable()`
/// for the initial allocation and returns `nullptr` on failure).
///
/// Use `coro.MakeFallible(...)` to wrap a `Coro<T>` in a
/// `FallibleCoroFuture` that handles initial and nested allocation failures
/// gracefully instead of crashing:
/// - `coro.MakeFallible()`: yields `std::optional<T>` (`std::nullopt` on
///   allocation failure) or `void` (if `T` is `void`).
/// - `coro.MakeFallible(fallback_value)`: yields `T`, returning
///   `fallback_value` on allocation failure.
/// - `coro.MakeFallible(handler)`: invokes `handler()` on allocation
///   failure, yielding `T` if `handler()` returns a value convertible to `T`,
///   or `std::optional<T>` / `void` if `handler()` returns `void`.
///
/// # Creating a coroutine function
/// To create a coroutine, a function must:
/// - Have an annotated return type of `Coro<T>`, where `T` is the type that
///   will be returned from within the coroutine. `T` may be `void`.
/// - Use `co_return <value>` rather than `return <value>` for any
///   `return` statements. For `pw::Status` or `pw::Result`, use `PW_CO_TRY` and
///   `PW_CO_TRY_ASSIGN` from `pw_status/try.h` rather than `PW_TRY` and
///   `PW_TRY_ASSIGN`.
/// - Accept a `CoroContext` by value as its first argument. For a member
///   function, it is the first explicit parameter. The allocator of the
///   `CoroContext` is used to allocate storage for coroutine stack variables
///   held across a `co_await` point.
///
/// # Using co_await
/// Inside a coroutine function, `co_await <expr>` can be used for pw_async2
/// futures or other coroutines, as rvalues or lvalues. The result is the
/// value that the future or coroutine produces. To wait for the first of
/// several futures, use `PW_CO_SELECT`.
///
/// # Argument lifetimes
/// A coroutine suspends before it runs its body, so it stores reference
/// arguments as references in its frame. This includes `*this` for a member
/// function. The objects they refer to must outlive the `Coro`.
///
/// @example{pw_async2/examples/channel.cc,pw_async2-coro-read-and-send}
template <typename T>
class PW_ATTRIBUTE_CORO_RETURN_TYPE PW_ATTRIBUTE_CORO_LIFETIME_BOUND
    Coro final {
 public:
  /// The type this coroutine returns from a `co_return` expression.
  using value_type = T;

  /// Creates an empty, invalid coroutine object.
  constexpr Coro() : promise_handle_(nullptr) {}

  Coro(const Coro&) = delete;
  Coro& operator=(const Coro&) = delete;

  Coro(Coro&& other) noexcept = default;
  Coro& operator=(Coro&& other) noexcept = default;

  ~Coro() = default;

  /// Returns whether `Pend()` can be called.
  ///
  /// A default-constructed coroutine, an unallocated coroutine, or a completed
  /// coroutine is not pendable.
  [[nodiscard]] bool is_pendable() const { return promise_handle_.IsValid(); }

  /// Returns whether the coroutine has completed.
  [[nodiscard]] bool is_complete() const {
    return promise_handle_.is_complete();
  }

  /// Attempt to complete this coroutine, returning the result if complete.
  ///
  /// Crashes if `is_pendable()` is false (which occurs when coroutine state
  /// allocation fails, if the coroutine was uninitialized, or if `Pend`
  /// previously returned `Ready`) or if a nested coroutine fails to allocate.
  Poll<T> Pend(Context& cx) {
    internal::CoroPoll<T> return_value = PendCoro(cx);
    if (return_value.ok()) {
      if constexpr (std::is_void_v<T>) {
        return Ready();
      } else {
        return Ready(std::move(*return_value));
      }
    }
    if (return_value.status() == internal::CoroState::kPending) {
      return Pending();
    }
    internal::CrashDueToCoroutineAllocationFailure();
  }

  /// Returns a `FallibleCoro` that runs this coroutine and handles
  /// allocation failures using `handler`.
  ///
  /// If coroutine frame allocation fails (either for this coroutine or for a
  /// nested coroutine invoked with `co_await`), the returned future executes
  /// `handler` instead of crashing.
  ///
  /// If `handler` returns a value convertible to `T`, the future's `value_type`
  /// is `T`. If `handler` returns `void`, the future's `value_type` is `void`
  /// (if `T` is `void`) or `std::optional<T>` (yielding `std::nullopt` on
  /// failure).
  template <typename Handler = void,
            int&... kExplicitGuard,
            typename Arg = internal::NoOpAllocFailureHandler,
            typename ActualHandler = std::conditional_t<std::is_void_v<Handler>,
                                                        std::decay_t<Arg>,
                                                        Handler>>
    requires internal::AllocFailureHandler<ActualHandler, T>
  [[nodiscard]] FallibleCoro<T, ActualHandler> MakeFallible(
      Arg&& handler = {}) {
    return FallibleCoro<T, ActualHandler>(std::move(*this),
                                          std::forward<Arg>(handler));
  }

  /// Returns a `FallibleCoro` that runs this coroutine and yields
  /// `fallback_value` if coroutine allocation fails.
  template <std::convertible_to<T> Value>
    requires(!std::invocable<Value>)
  [[nodiscard]] FallibleCoro<T,
                             internal::ReturnValueHandler<std::decay_t<Value>>>
  MakeFallible(Value&& fallback_value) {
    return MakeFallible(internal::ReturnValueHandler<std::decay_t<Value>>(
        std::forward<Value>(fallback_value)));
  }

 private:
  using promise_type = ::pw::async2::internal::CoroPromise<T>;

  // Allow get_return_object() and get_return_object_on_allocation_failure() to
  // use the private constructor below.
  friend internal::TypedCoroPromise<T, promise_type>;

  // Allow Awaitable and FallibleCoro to call PendCoro to handle
  // allocation failures.
  template <typename, typename>
  friend class internal::Awaitable;
  template <typename, typename>
  friend class FallibleCoro;

  internal::CoroPoll<T> PendCoro(Context& cx) {
    using enum internal::CoroState;

    if (!is_pendable()) {
      internal::CrashDueToCoroutineAllocationFailure();
    }

    // DOCSTAG: [pw_async2-coro-resume]
    internal::CoroPoll<T> return_value(kPending);

    // Stash the Context& argument for the coroutine.
    // Reserve space for the return value and point the promise to it.
    promise_handle_.promise().SetContextAndOutput(cx, return_value);

    // If an `Awaitable` value is currently being processed, it must be
    // allowed to complete and store its return value before we can resume
    // the coroutine.
    const internal::CoroPollStatus status =
        promise_handle_.promise().AdvanceAwaitable(cx);
    if (status.ok()) {
      // Resume the coroutine, triggering `Awaitable::await_resume()` and the
      // returning of the resulting value from `co_await`. The promise's
      // `return_value()` function stores the result in the `return_value`
      // variable at this point.
      promise_handle_.resume();

      // `return_value` now reflects the results of the operation. Unless it's
      // still pending, free the coroutine's memory and mark it complete.
      if (return_value.status() != kPending) {
        promise_handle_.MarkComplete();
      }
    } else if (status == kAborted) {
      return_value.reset(status);
      promise_handle_.MarkComplete();
    }

    return return_value;
    // DOCSTAG: [pw_async2-coro-resume]
  }

  /// Create a new `Coro<T>` using a (possibly null) handle.
  explicit Coro(internal::OwningCoroutineHandle<promise_type>&& promise_handle)
      : promise_handle_(std::move(promise_handle)) {}

  internal::OwningCoroutineHandle<promise_type> promise_handle_;
};

template <typename Promise>
Coro(internal::OwningCoroutineHandle<Promise>&&)
    -> Coro<typename Promise::value_type>;

static_assert(Future<Coro<void>>);
static_assert(Future<Coro<int>>);

/// A `Future` that runs a coroutine and handles allocation failure gracefully.
///
/// Created by calling `coro.MakeFallible(...)`.
template <typename T, typename Handler = Function<void()>>
class [[nodiscard]] FallibleCoro final {
 public:
  using value_type =
      typename internal::AllocFailureFutureValueType<T, Handler>::type;

  // Not `= default` so specializations with non-default-constructible handlers
  // (such as capturing lambdas) still satisfy `std::default_initializable` in
  // the `Future` concept.
  constexpr FallibleCoro() {}

  /// Creates an empty `FallibleCoro` (`is_pendable()` is `false`) configured
  /// with an allocation failure handler.
  ///
  /// A `Coro<T>` must be assigned before `Pend()` is called, or `Pend()` will
  /// crash.
  template <typename H = Handler>
    requires(!internal::IsFallibleCoro<std::remove_cvref_t<H>> &&
             !internal::IsCoro<std::remove_cvref_t<H>> &&
             internal::AllocFailureHandler<Handler, T> &&
             std::constructible_from<Handler, H>)
  constexpr explicit FallibleCoro(H&& handler)
      : coro_(), handler_(std::forward<H>(handler)) {}

  template <typename H = Handler>
    requires internal::AllocFailureHandler<Handler, T> &&
                 std::constructible_from<Handler, H>
  constexpr explicit FallibleCoro(Coro<T>&& coro, H&& handler = {})
      : coro_(std::move(coro)), handler_(std::forward<H>(handler)) {}

  FallibleCoro(const FallibleCoro&) = delete;
  FallibleCoro& operator=(const FallibleCoro&) = delete;

  constexpr FallibleCoro(FallibleCoro&& other) noexcept
      : coro_(std::move(other.coro_)),
        handler_(std::forward<Handler>(other.handler_)) {}

  template <typename OtherHandler>
    requires(!std::is_same_v<Handler, OtherHandler> &&
             internal::AllocFailureHandler<Handler, T> &&
             std::constructible_from<Handler, OtherHandler>)
  constexpr FallibleCoro(FallibleCoro<T, OtherHandler>&& other) noexcept
      : coro_(std::move(other.coro_)),
        handler_(std::forward<OtherHandler>(other.handler_)) {}

  constexpr FallibleCoro& operator=(FallibleCoro&& other) noexcept {
    if (this != &other) {
      coro_ = std::move(other.coro_);
      handler_ = std::move(other.handler_);
    }
    return *this;
  }

  template <typename OtherHandler>
    requires(!std::is_same_v<Handler, OtherHandler> &&
             !std::is_reference_v<Handler> &&
             internal::AllocFailureHandler<Handler, T> &&
             std::assignable_from<Handler&, OtherHandler>)
  constexpr FallibleCoro& operator=(
      FallibleCoro<T, OtherHandler>&& other) noexcept {
    coro_ = std::move(other.coro_);
    handler_ = std::forward<OtherHandler>(other.handler_);
    return *this;
  }

  /// Replaces the inner coroutine while preserving the configured allocation
  /// failure handler.
  constexpr FallibleCoro& operator=(Coro<T>&& coro) noexcept {
    coro_ = std::move(coro);
    return *this;
  }

  ~FallibleCoro() = default;

  /// Returns `true` if `Pend()` may be called. This is the case even if the
  /// initial frame allocation failed, because `Pend()` then runs the failure
  /// handler.
  [[nodiscard]] bool is_pendable() const {
    return coro_.is_pendable() || coro_.promise_handle_.allocation_failed();
  }
  [[nodiscard]] bool is_complete() const { return coro_.is_complete(); }

  Poll<value_type> Pend(Context& cx) {
    if (coro_.promise_handle_.allocation_failed()) {
      coro_.promise_handle_.MarkComplete();
      return CompleteWithFailure();
    }
    internal::CoroPoll<T> result = coro_.PendCoro(cx);
    if (result.ok()) {
      if constexpr (std::is_void_v<value_type>) {
        return Ready();
      } else {
        return std::move(*result);
      }
    }
    if (result.status() == internal::CoroState::kPending) {
      return Pending();
    }
    return CompleteWithFailure();
  }

 private:
  template <typename, typename>
  friend class FallibleCoro;

  Poll<value_type> CompleteWithFailure() {
    if constexpr (!std::is_void_v<T> &&
                  std::is_convertible_v<std::invoke_result_t<Handler>, T>) {
      return handler_();
    } else if constexpr (std::is_void_v<value_type>) {
      InvokeVoidHandler();
      return Ready();
    } else {
      InvokeVoidHandler();
      return std::nullopt;
    }
  }

  void InvokeVoidHandler() {
    if constexpr (std::is_constructible_v<bool, const Handler&>) {
      if (handler_) {
        handler_();
      }
    } else {
      handler_();
    }
  }

  Coro<T> coro_;
  Handler handler_;
};

template <typename T, typename Handler = internal::NoOpAllocFailureHandler>
FallibleCoro(Coro<T>&&, Handler&& = {})
    -> FallibleCoro<T, std::decay_t<Handler>>;

static_assert(Future<FallibleCoro<void>>);
static_assert(Future<FallibleCoro<int>>);
static_assert(Future<FallibleCoro<int, int (*)()>>);
static_assert(Future<FallibleCoro<int, internal::ReturnValueHandler<int>>>);

/// An asynchronous generator that yields values of type `T`.
///
/// Generators are coroutines that use `co_yield` to produce a stream of values.
/// They implement a `Next()` method that returns a future, allowing them to be
/// consumed in a `while` loop with `co_await`.
///
/// Like a `Coro` function, a generator function must accept a `CoroContext` by
/// value as its first argument.
///
/// @example{pw_async2/examples/futures.cc,pw_async2-coro-generator}
template <typename T>
class
    [[nodiscard]] PW_ATTRIBUTE_CORO_RETURN_TYPE PW_ATTRIBUTE_CORO_LIFETIME_BOUND
    Generator final {
 public:
  using promise_type = internal::GeneratorPromise<T>;
  using handle_type = internal::OwningCoroutineHandle<promise_type>;

  /// Returns an empty `Generator`. Its `ok()` returns `false`, and its `Pend()`
  /// returns `std::nullopt`.
  PW_ATTRIBUTE_CORO_WRAPPER static Generator Empty() {
    return Generator(handle_type{nullptr});
  }

  Generator(handle_type&& handle) : handle_(std::move(handle)) {}
  ~Generator() = default;

  Generator(const Generator&) = delete;
  Generator& operator=(const Generator&) = delete;

  Generator(Generator&& other) noexcept = default;
  Generator& operator=(Generator&& other) noexcept = default;

  /// Returns `false` if the generator is empty or `Pend()` has returned
  /// `std::nullopt`.
  bool ok() const { return handle_.IsValid(); }

  /// Resumes the generator. Returns the next value that it yields, or
  /// `std::nullopt` if it finishes or an allocation fails.
  PollOptional<T> Pend(Context& cx) {
    if (!ok()) {
      return PollOptional<T>(std::nullopt);
    }

    if (handle_.promise().allocation_failed()) {
      handle_.Release();
      return PollOptional<T>(std::nullopt);
    }

    handle_.promise().SetContext(cx);

    const internal::CoroPollStatus status =
        handle_.promise().AdvanceAwaitable(cx);
    if (status == internal::CoroState::kPending) {
      return Pending();
    }
    if (status == internal::CoroState::kAborted) {
      handle_.Release();
      return PollOptional<T>(std::nullopt);
    }
    handle_.resume();

    if (handle_.done()) {
      handle_.Release();
      return PollOptional<T>(std::nullopt);
    }

    if (handle_.promise().has_value()) {
      return Ready(handle_.promise().take_value());
    }

    return Pending();
  }

  /// Returns a future for the next value. The future completes with
  /// `std::nullopt` when the generator finishes. The `Generator` must outlive
  /// the future and must not be moved while the future exists.
  auto Next() PW_ATTRIBUTE_LIFETIME_BOUND {
    struct NextFuture {
      using value_type = std::optional<T>;
      Generator* gen_ = nullptr;

      NextFuture() = default;
      NextFuture(Generator& gen) : gen_(&gen) {}

      bool is_pendable() const { return gen_ != nullptr && gen_->ok(); }
      bool is_complete() const {
        return gen_ == nullptr || !gen_->ok() || gen_->handle_.done();
      }

      Poll<value_type> Pend(Context& cx) {
        if (gen_ == nullptr)
          return Poll<value_type>(std::nullopt);
        return gen_->Pend(cx);
      }
    };
    static_assert(Future<NextFuture>);
    return NextFuture{*this};
  }

 private:
  handle_type handle_;
};

/// @endsubmodule

// Implement the remaining internal pieces that require a definition of
// `Coro<T>`.
namespace internal {

template <typename T, typename Derived>
Coro<T> TypedCoroPromise<T, Derived>::get_return_object() {
  return Coro<T>(internal::OwningCoroutineHandle<Derived>(
      std::coroutine_handle<CoroPromise<T>>::from_promise(
          static_cast<Derived&>(*this))));
}

template <typename T, typename Derived>
Coro<T>
TypedCoroPromise<T, Derived>::get_return_object_on_allocation_failure() {
  return Coro<T>(internal::OwningCoroutineHandle<Derived>::AllocationFailed());
}

template <typename T>
Generator<T> GeneratorPromise<T>::get_return_object() {
  return Generator<T>(internal::OwningCoroutineHandle<GeneratorPromise<T>>(
      std::coroutine_handle<GeneratorPromise<T>>::from_promise(*this)));
}

template <typename T>
Generator<T> GeneratorPromise<T>::get_return_object_on_allocation_failure() {
  return Generator<T>(
      internal::OwningCoroutineHandle<GeneratorPromise<T>>(nullptr));
}

// Checks that the first argument is a by-value CoroContext.
template <typename... Args>
struct CoroContextIsPassedByValue : std::false_type {};

// If there is only a single argument, it must be a CoroContext value.
template <typename First>
struct CoroContextIsPassedByValue<First> : std::is_same<First, CoroContext> {};

// If there are multiple arguments, the first argument to a free function must
// be CoroContext. For member functions, the first argument is a reference to
// the object and the second must be CoroContext. Note that this trait cannot
// distinguish between a member function and a free function with a reference to
// an object as its first argument.
template <typename First, typename Second, typename... Others>
struct CoroContextIsPassedByValue<First, Second, Others...>
    : std::disjunction<
          std::is_same<First, CoroContext>,
          std::conjunction<std::is_same<Second, CoroContext>,
                           std::is_reference<First>,
                           std::is_class<std::remove_reference_t<First>>>> {};

}  // namespace internal
}  // namespace pw::async2

// Specialize `std::coroutine_traits` to enforce `CoroContext` semantics.
namespace std {

template <typename T, typename... Args>
struct coroutine_traits<pw::async2::Coro<T>, Args...> {
  using promise_type = ::pw::async2::internal::CoroPromise<T>;

  static_assert(
      pw::async2::internal::CoroContextIsPassedByValue<Args...>::value,
      "CoroContext must be passed by value as the first argument to a "
      "pw_async2 coroutine");

  static_assert(
      (static_cast<int>(
           std::is_same_v<std::remove_cvref_t<Args>, pw::async2::CoroContext>) +
       ...) == 1,
      "pw_async2 coroutines must have exactly one CoroContext argument");
};

}  // namespace std

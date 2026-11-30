---
name: pw_async2
description: >-
  Use when writing, reviewing, refactoring, or testing pw_async2 code —
  covering behavioral contracts, composite and leaf futures, providers,
  channels, tasks, dispatchers, polling, wakers, and coroutines. Do not use for
  legacy pw_async or unrelated synchronous C++ code.
---

# pw_async2 development instructions and skill guide

Use this skill when writing, reviewing, refactoring, or testing code that uses
Pigweed's pw_async2 cooperative asynchronous framework.

---

## Contracts

The normative behavioral contract for `pw_async2` futures, providers, wakers,
tasks, and dispatchers is defined in
[pw_async2/contract.rst](../../../pw_async2/contract.rst). Read it before
adding or modifying `pw_async2` futures, providers, tasks, or dispatchers.

Condensed rules:

1. **Futures are lazy.** Creating or dropping a future before its first `Pend()`
   has no observable effect on any underlying resource (no I/O started, no timer
   armed, no buffered item consumed). Parameters (e.g. request arguments or
   relative timer deadlines) are fixed at creation; for unbuffered event
   sources, whether the observation window opens at creation or on the first
   `Pend()` is documented per API. Internal provider bookkeeping at creation is
   permitted as long as no work starts.
2. **Dropping a future cancels it.** Destroying or move-assigning over a future
   (e.g. `future = {}`) cancels any active operation synchronously before
   returning: no provider, ISR, background thread, or DMA transfer may still
   touch the future or any borrowed caller memory afterward. If hardware cannot
   be quiesced synchronously, take owned or reference-counted buffers instead of
   borrowing. Late completions from a cancelled operation must never be
   delivered to a different future.
3. **A provider never strands its futures.** Choose and document one contract
   for running futures — either *provider outlives its futures* (asserted in
   `~Provider()`) or *provider/resource may go away* (wakes running futures to
   return `Ready` with an error/closed outcome, using a fallible `value_type`) —
   and document whether unstarted futures may outlive the provider.
4. **A future is inert once it returns `Ready`.** Before returning `Ready`,
   transition to complete (`!is_pendable() && is_complete()`) and release all
   provider associations and stored wakers. The returned value must not
   reference internal storage of the future, and the future must be safe to
   destroy immediately or after its provider is gone. Calling `Pend()` on an
   empty or complete future is invalid (assert via `PW_ASSERT`/`PW_DASSERT`).
5. **Composites cancel unfinished children on `Ready`.** When a composite future
   returns `Ready`, immediately destroy (cancel) every child future that has not
   returned `Ready`.
6. **Conservation of pends and wakers.**
   - *Composites and tasks driving futures*: Pend every child you are waiting on
     before returning `Pending`; re-pend or drop every previously pended child
     that is still pendable (`PW_SELECT`/`PW_CO_SELECT` poll every pendable
     branch); check `Poll` results rather than assuming readiness.
   - *Leaf futures*: Store a waker whenever returning `Pending` (with no race
     window against readiness checks) such that the provider or event source is
     guaranteed to call `Wake()` when progress can be made; clear the waker on
     `Ready` and drop; handle spurious polls idempotently; do not poll an active
     leaf future from a different task without clearing or cancelling first.
   - *Bare tasks* (direct `Waker` use): Never return `Pending` without a
     registered waker (unless calling `Context::Unschedule()`), and re-store,
     clear, or destroy every fired waker before returning `Pending` (enforced by
     crashing when `PW_ASYNC2_CONFIG_ASSERT_LEAKED_WAKES` is enabled).
   - *Dispatcher subclasses*: Drain ready tasks (`PopAndRunAllReadyTasks()` or
     `PopTaskToRun()` to `nullptr`) before sleeping for the next `DoWake()`.
7. **Futures and dispatchers are single-threaded.** A `Dispatcher` runs on one
   thread, and a future is only ever pended from a single dispatcher thread.
   Off-dispatcher create, move, or destroy is permitted only when it cannot race
   with pending the future or the dispatcher thread accessing an unsynchronized
   provider (for example, before the dispatcher starts, after it stops, or after
   the task is deregistered if the provider is thread-safe). Provider APIs are
   single-dispatcher by default unless documented thread-safe or ISR-safe; cross
   thread/dispatcher boundaries through synchronized primitives (channels,
   `Notification`, `Waker`), not by sharing futures.
8. **Tasks are deregistered and dispatchers are terminated before destruction.**
   Complete or deregister (`Task::Deregister()` / `Task::BlockingJoin()`) every
   posted task before destroying it (never call `Deregister()` from inside the
   task's own `DoPend()` or while holding a lock `DoPend()` acquires). Ensure
   all tasks are removed (`Dispatcher::Terminate()`) before destroying a
   `Dispatcher`, and always destroy tasks before providers whose futures cannot
   outlive them (declare providers, then tasks, then a self-terminating
   dispatcher last, or complete/deregister tasks explicitly).

### Self-review requirement

Before finalizing any change that adds or modifies `pw_async2` futures,
providers, tasks, or dispatchers, verify the code against every applicable
contract rule above — *laziness*, *cancellation on drop*, *provider lifetime*,
*inert on `Ready`*, *composite cancellation*, *waker conservation*,
*single-threaded confinement*, and *teardown order* (read
[pw_async2/contract.rst](../../../pw_async2/contract.rst) for edge cases and
known exceptions, and [references/leaf_futures.md](./references/leaf_futures.md)
for custom leaf futures or providers). Fix any violations before finishing, and
briefly state the audit result (including any documented exceptions or
unresolved issues) in your final response.

---

## 1. System topology and the 3-tier execution graph

Structure pw_async2 systems using a strict 3-tier execution graph:

1. **Top level: Tasks (posted to dispatcher)**
   - Inherits from `pw::async2::Task` or uses `FutureTask`/`FuncTask`.
   - Registered with `Dispatcher`; holds task lifecycle state.
2. **Middle level: Composite futures and async helper functions**
   - Pure C++ value objects returned directly on the stack.
   - NO `FutureCore`, NO `Waker`s, NO providers, NO dynamic allocation.
   - Composes subfutures inline, transitively passing `Context&`.
3. **Leaf level: Primitive wakeable futures**
   - Channel `SendFuture` / `ReceiveFuture`, `TimeFuture<Clock>`,
     `Notification`, or custom driver futures.
   - Holds a `Waker` directly (optionally via `FutureCore`) and interacts with
     providers, ISRs, or timers.

### Directives

- **Top-level tasks**: Use `pw::async2::Task` **only** for top-level entry
  points (background worker loops, main event loops). Do NOT make mid-level
  operations `Task`s.
- **Mid-level logic**: Implement mid-level logic as **composite futures**
  returned by **factory functions**. Store child futures inline as member
  variables.
- **Leaf futures**: Write leaf futures (or use built-in primitives like
  channels, `Notification`, or `TimeFuture`) **only** when interfacing directly
  with hardware, timers, queues, or external event providers.

### Top-down design and the coroutine mental model

Design asynchronous code **top-down** from the caller's perspective rather than
**bottom-up** from low-level wakers or hardware polling.

The recommended mental model for writing a composite future is:

1. **Draft the sequential API as a coroutine** (mental or prototype) using
   `co_await`, loops, and early returns.
2. **Derive the factory function and manual state machine**:
   - Coroutine signature & validation -> Public factory function returning the Future by value.
   - Variables surviving across `co_await` -> class member fields.
   - `co_await` suspension points -> state enum and child subfuture members.
   - Non-overlapping transient state / futures -> group into `std::variant` to optimize memory layout.
   - Sequential control flow -> `while (true) switch (state_)` loop in `Pend()`.
   - `PW_CO_TRY` and return values -> `Ready()` returns.

> [!TIP]
> For a detailed guide on top-down design, the step-by-step transformation
> workflow, and bottom-up pitfalls to avoid, view
> [references/top_down_design.md](./references/top_down_design.md).

---

## 2. What is a future? (Concept and invariants)

A `Future` is a stack-allocated state machine representing an asynchronous
operation that produces a `value_type` upon completion.

### The `Future` C++ concept

Futures do **NOT** derive from a common polymorphic base class. Instead, they
satisfy the `pw::async2::Future` concept defined in `pw_async2/future.h`. Any
concrete type `F` is a `Future` if it exposes:

- `typename F::value_type`: Result type (e.g. `pw::Result<int>`, `pw::Status`,
  `void`).
- `Poll<value_type> Pend(Context& cx)`: Advances the operation. Returns
  `Ready(T)` when complete or `Pending()` when blocked.
- `bool is_pendable() const`: Returns `true` if active/pollable (`false` when
  default-constructed, moved-from, or completed).
- `bool is_complete() const`: Returns `true` if completed.
- Special member functions: Default-constructible (initializes to an empty,
  non-pendable state), destructible, movable.

> [!TIP]
>
> **ALWAYS verify custom future types with `static_assert`**: Immediately after
> defining any custom future class, add a static assertion to enforce compliance
> with `pw::async2::Future` at compile time:
>
> ```cpp
> static_assert(pw::async2::Future<MyCustomFuture>);
> ```

### Behavioral invariants

See [Contracts](#contracts) above and
[pw_async2/contract.rst](../../../pw_async2/contract.rst) for the full state
model (`empty`, `unstarted`, `running`, `ready to complete`, `complete`) and
the eight normative rules all futures must satisfy.

---

## 3. Futures vs. pendable functions

Avoid writing **pendable functions**—helper methods or standalone functions that
accept `Context& cx` and return `Poll<T>` directly:

```cpp
// AVOID: Pendable helper function
Poll<pw::Result<int>> PendReadSensor(Context& cx,
                                     Sensor& sensor,
                                     int& retries);
```

Pendable functions operate within pw_async2's informed poll model, but they
make the asynchronous contract bespoke and inscrutable:

- **Opaque state and ownership**: It is impossible to tell from the signature
  what state the function maintains, where that state is stored, or who
  currently owns it. State easily leaks across parent Task member variables or
  lambda captures, creating brittle, error-prone state management.
- **No self-describing lifecycle**: A pendable function cannot report whether it
  is pendable or complete (`is_pendable()`, `is_complete()`), forcing callers
  to maintain external flags to track execution state.
- **No RAII cancellation**: A pendable function cannot be cleanly canceled by
  dropping a value object. Destructing a task with active pendable
  sub-operations risks leaving underlying resources or timers in indeterminate
  states.
- **Incompatible with combinators and coroutines**: You cannot `co_await`,
  `PW_AWAIT`, `Select`, or `Join` an arbitrary `Poll<T>` function. All
  pw_async2 combinators, macros, and coroutines require a concrete type
  fulfilling the `Future` concept.

### Exceptions (when pendable functions are acceptable)

Pendable functions should be avoided for general application logic and
public/module APIs. They are acceptable **only** for very low-level internal
helper functions that are strictly private to a single class or file and
consumed from a single caller by design.

In all other cases, wrap mid-level async operations in a concrete `Future` type
returned by value.

---

## 4. Implementing composite and leaf futures

### A. Leaf futures (external event signals)

Leaf futures are woken directly by external events or providers (hardware
interrupts, timers, queues) and hold a `Waker`.

Prefer a channel (`Sender` / `Receiver`), `Notification`, or `TimeFuture` when
they fit. Do **not** use `ValueFuture` / `ValueProvider` for new operations
(eager factory work and multi-shot provider reuse after cancellation violate the
contract); implement a dedicated leaf future instead.

When writing a custom leaf future, view
[references/leaf_futures.md](./references/leaf_futures.md) and
[pw_async2/contract.rst](../../../pw_async2/contract.rst) for provider-lifetime
strategies, locking rules, and `FutureCore` requirements (notably, every
`FutureCore` future must unlist in its destructor, locked or unlocked).

### B. Composite futures (mid-level operations)

Composite futures encapsulate multi-step asynchronous operations without using
`FutureCore` or registering wakers:

- **Do NOT** inherit from `FutureCore` or use `Waker`s.
- Store child subfutures inline as member variables.
- Pass `Context& cx` down transitively into subfutures via `PW_AWAIT` or
  `subfuture_.Pend(cx)`.
- Loop state transitions immediately (`while (true) switch (state_)`) to pend
  newly created subfutures within the same `Pend(cx)` call. Returning
  `Pending()` before pending a new subfuture means no waker is stored for it.
  If the task has no waker stored at all, the dispatcher crashes with
  `returned Pending() without registering a waker`; otherwise the task stalls
  until an unrelated wake.

For step-by-step guidance on transforming a sequential coroutine mental model
into a manual composite future, see
[references/top_down_design.md](./references/top_down_design.md).

For full implementation patterns, see:

- Documentation:
  [pw_async2/futures.rst](../../../pw_async2/futures.rst) (Section:
  _Implementing a composite future_)
- Complete Example:
  [composite_future.cc](../../../pw_async2/examples/composite_future.cc)

---

## 5. Async API design rules

### 1. Direct return of futures

Async functions **MUST** return `Future` objects directly by value. Do **NOT**
wrap futures in `pw::Result<Future>` or `std::optional<Future>`.

**Why:**

- **Composability**: Returning a future directly allows callers to seamlessly
  pass the returned future to combinators (`Select`, `Join`), macros
  (`PW_AWAIT`), or coroutines (`co_await`). Wrapping the future in a
  `pw::Result` or `std::optional` breaks composition, forcing callers to
  perform awkward nested unwrapping before polling.
- **Fallible operations**: If an operation can fail (or fail to produce a
  value), move the `pw::Result<T>`, `pw::Status`, or `std::optional<T>`
  **inside** the future's result type (`value_type`), e.g.,
  `ReadSensorFuture::value_type` is `pw::Result<int>`.
- **Synchronous failures**: If an operation fails synchronously during factory
  argument validation, return a future that immediately resolves to that error
  state rather than failing out-of-band.
- **No implicit heap allocation**: Return concrete value futures on the stack;
  for virtual interfaces that require type erasure and have an explicit
  `pw::Allocator`, `pw::async2::BoxedFuture<T>` is valid (or prefer a named
  concrete handle future with zero per-op allocation).

```cpp
// ✅ CORRECT: Returns Future directly; fallibility lives inside value_type
// (pw::Result<int>)
ReadSensorWithRetryFuture ReadSensorWithRetry(Sensor& sensor, ...);

// ❌ WRONG: Wrapping the Future itself breaks composability and co_await
pw::Result<ReadSensorWithRetryFuture> ReadSensorWithRetry(Sensor& sensor);  // ❌
std::optional<ReadSensorWithRetryFuture> TryReadSensor(Sensor& sensor);     // ❌
```

### 2. Synchronous argument validation

Validate arguments synchronously in the factory function before future
construction. Return an immediately-resolving error future if validation
fails:

```cpp
inline ReadSensorWithRetryFuture ReadSensorWithRetry(
    MockSensor& sensor,
    SimulatedTimeProvider<SystemClock>& time_provider,
    int max_retries = 3) {
  if (max_retries <= 0) {
    return ReadSensorWithRetryFuture(pw::Status::InvalidArgument());
  }
  return ReadSensorWithRetryFuture(sensor, time_provider, max_retries);
}
```

### 3. Enforce factory construction

Make composite future constructors `private` and friend the factory function to
prevent callers from bypassing validation.

### 4. Strict naming conventions

- **Future-returning functions**: Name for the operation (`Read()`, `Write()`).
  **NEVER** use `Async` in function names (`AsyncRead()` ❌) or name after
  future types (`GetReadFuture()` ❌).
- **Non-blocking immediate operations**: Prefix with `Try` (`std::optional<T>
TryRead()`).
- **Thread-blocking operations**: Prefix with `Blocking` (`pw::Result<T>
BlockingRead()`).

---

## 6. Tasks and lifecycle management

### Creating tasks

Subclass `pw::async2::Task` and implement `DoPend(Context& cx)`:

```cpp
class SensorReaderTask : public pw::async2::Task {
 public:
  SensorReaderTask(MockSensor& sensor,
                   SimulatedTimeProvider<SystemClock>& time_provider)
      : sensor_(&sensor), time_provider_(&time_provider) {}

  pw::Result<int> result() const { return result_; }

 private:
  Poll<> DoPend(Context& cx) override {
    // Provision futures on first poll
    if (!read_retry_future_.is_pendable()) {
      read_retry_future_ = ReadSensorWithRetry(*sensor_, *time_provider_, 2);
    }
    PW_AWAIT(auto res, read_retry_future_, cx);
    result_ = res;
    return pw::async2::Ready();
  }

  MockSensor* sensor_ = nullptr;
  SimulatedTimeProvider<SystemClock>* time_provider_ = nullptr;
  ReadSensorWithRetryFuture read_retry_future_;
  pw::Result<int> result_ = pw::Status::Unknown();
};
```

Prefer provisioning subfutures inside `DoPend(Context& cx)` (when
`!subfuture_.is_pendable()`) rather than in a `Task`'s constructor: creation
still fixes parameters like relative timer deadlines and observation windows,
single-dispatcher provider APIs must not be called from another thread while
the dispatcher is running (single-threaded confinement), and some existing
primitives such as `TimeFuture` are still eager today (see
[pw_async2/contract.rst](../../../pw_async2/contract.rst)).

### Task deregistration requirement (CRITICAL)

A task **MUST NOT** be registered with a dispatcher when it is destroyed. A
task is deregistered automatically when `DoPend` returns `Ready()`. A task that
may be destroyed before it completes must be deregistered first:

```cpp
SensorReaderTask task(sensor, time_provider);
dispatcher.Post(task);

// ... run dispatcher ...

// Required if the task may not have completed. Does nothing if it has.
task.Deregister();
```

`BlockingJoin()` waits for the task to complete instead. Only call it from a
thread other than the one running the dispatcher; otherwise it deadlocks.

---

## 7. C++20 coroutines (`pw::async2::Coro`)

> [!NOTE]
> Prefer manual state machines using composite futures and `PW_AWAIT` by default.
> C++20 coroutines require dynamic allocation for coroutine frames via
> `CoroContext` / `pw::Allocator`, introducing opaque allocations whose sizes
> vary by toolchain, causing heap fragmentation risks and runtime allocation
> failure paths. Handwritten futures provide deterministic inline storage.
>
> However, **always use the coroutine mental model** to design the control flow
> before writing the manual future (see
> [references/top_down_design.md](./references/top_down_design.md)).
> Use `Coro<T>` when coroutines are explicitly requested or already established
> in the codebase.

If working with coroutines, view
[references/coroutines.md](./references/coroutines.md) for detailed patterns,
error handling with `PW_CO_TRY` / `PW_CO_TRY_ASSIGN`, and memory guidelines.

---

## 8. Channels (`pw::async2::Sender` and `Receiver`)

If working with channels for message passing or sync-to-async bridging, view
[references/channels.md](./references/channels.md) for channel creation
(SPSC/MPSC/SPMC/MPMC), `Send`/`Receive` futures, and non-blocking
`Try`/`Blocking` APIs.

---

## 9. Testing async code

If writing unit tests for pw_async2 tasks, futures, channels, or
time-dependent operations, view [references/testing.md](./references/testing.md)
for deterministic unit testing patterns with `DispatcherForTest` and
`SimulatedTimeProvider` (inject `TimeProvider<Clock>&` rather than using static
wall-clock sleeps).

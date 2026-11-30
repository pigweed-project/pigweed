# Implementing Leaf Futures in `pw_async2`

Read the normative contract and implementation guidance in
[pw_async2/contract.rst](../../../../pw_async2/contract.rst) before writing a
custom leaf future or provider.

## When to write a leaf future

Most async logic should be written as **composite futures** (storing child
futures inline and forwarding `Context&` without touching `Waker`). Write a
**leaf future** only at boundaries that are woken directly by an external event
or provider (hardware interrupts, DMA, timers, queues, or sockets).

Use existing primitives first when they fit:

- **Channels (`Sender` / `Receiver`)**: Message passing and cross-thread,
  cross-dispatcher, or ISR-to-task queues.
- **`Notification`**: Broadcasting a signal to waiting tasks.
- **`TimeFuture` / `TimeProvider`**: Timers and delays.

Do **not** use `ValueFuture` / `ValueProvider` / `ValueListProvider` to
implement new operations:

- Returning a `ValueFuture` for work started eagerly in a factory function
  violates laziness (work begins before `Pend()`) and cancellation (dropping
  the future cannot abort the operation).
- Reusing a multi-shot provider (`ValueProvider` / `ValueListProvider`) across
  a cancelled operation can deliver a late completion from the cancelled
  operation to a subsequent future.

For new operations, implement a dedicated leaf future directly.

## Choosing a lifetime and synchronization strategy

Every provider must choose and document its lifetime contract (including
whether unstarted futures may outlive the provider) and whether completions
occur only on the same dispatcher thread or from another context (ISR or
another thread):

1. **Provider outlives its futures**: Future holds a raw pointer to the
   provider and registers with it while running; `~Provider()` asserts that no
   running futures remain (optionally maintain a debug-only counter to also
   catch dangling unstarted futures). No lock is needed if completions occur
   only on the same dispatcher thread; use a per-provider lock if completed
   from an ISR or another thread.
2. **Provider-tracked detach**: On destruction, `~Provider()` walks tracked
   futures, marks each ready to complete with an error/closed outcome, clears
   its back-pointer, and wakes it. No lock is needed if both completion and
   destruction occur only on the same dispatcher thread. Across threads/ISRs,
   the lock **must outlive both** the provider and the future (a lock stored
   inside a deletable provider causes use-after-free in `~Future()`).
3. **Shared reference-counted state**: Provider handles and futures hold a
   counted reference to shared state (allocated or statically stored). Dropping
   the provider handle marks the state closed and wakes active futures; the
   state is reclaimed when the last reference drops. Handles unstarted and
   running futures uniformly. Uses a non-atomic refcount with no lock on a
   single dispatcher, or an atomic refcount with a per-object lock across
   threads/ISRs (as `pw_async2` channels and `pw_transport` sockets do).

## Using `FutureCore` and `FutureList` (optional helpers)

`FutureState`, `FutureCore`, and `FutureList` are optional boilerplate-reduction
helpers for intrusive leaf futures, not required by the contract. A
`std::variant`, a single waiter pointer, or reference-counted shared state may
fit better.

If you do use `FutureCore`:

- **Always unlist in the destructor (locked OR unlocked)**: `~FutureCore()` does
  not remove itself from a `FutureList`, and destroying a listed
  `IntrusiveForwardList::Item` crashes. Every `FutureCore`-based future must
  call `Unlist()` or `Reset()` in its destructor (and when move-assigned over).
- **Hold the provider lock across every `FutureCore` access when synchronized**:
  `FutureCore` itself is lock-free. If an ISR or another thread can traverse or
  mutate the provider's list, hold the provider lock across:
  - move construction and move assignment (do **not** use `= default` moves),
  - destruction (`Unlist()` / `Reset()`), and
  - readiness checking **and** waker storage atomically (never release the
    provider lock between checking readiness and storing the waker).
- **If delegating `Pend()` to `FutureCore::DoPend`**: Define
  `static constexpr const char kWaitReason[]`, friend `pw::async2::FutureCore`,
  and hold any provider lock *around* the `core_.DoPend(*this, cx)` call rather
  than only inside your private `DoPend()` method (otherwise `FutureCore::DoPend`
  stores the waker *after* your lock is released, creating a lost-wake race).

## Leaf-future contract obligations

- **Laziness**: Defer starting work on the underlying resource until the first
  `Pend()`. Internal bookkeeping at creation (reference counting, counter
  snapshot, or lifetime tracking) is allowed as long as no work starts.
- **Synchronous cancellation & borrowed buffers**: When dropped (destroyed or
  move-assigned over), disassociate from the provider, clear the waker, and
  abort work synchronously before returning. If hardware or another thread
  cannot be quiesced before returning, take owned or reference-counted buffers
  rather than borrowing caller spans/buffers.
- **Inert on `Ready`**: Before returning `Ready`, transition to complete
  (`!is_pendable() && is_complete()`), release all provider associations and
  stored wakers, and return no pointers/references into the future's own
  storage. Assert on invalid re-`Pend()` (`PW_ASSERT` or `PW_DASSERT`).
- **Waker registration**:
  - Whenever returning `Pending`, store a waker from `Context&` guaranteed to
    be woken when progress can be made, with no race window against readiness.
  - Clear or destroy the waker on `Ready` and on drop.
  - Handle spurious polls idempotently (re-check readiness, re-store waker,
    return `Pending` without restarting work).
  - Do not allow polling an active leaf future from a different `Task` without
    clearing/cancelling first (`PW_ASYNC_STORE_WAKER` asserts on task mismatch).
- **Virtual async interfaces**: Either define a named concrete handle future
  delegating `Pend()` and cancellation to virtual `DoPend*`/`DoCancel*` methods
  (zero per-op allocation, e.g. `pw_transport` sockets), or return
  `pw::async2::BoxedFuture<T>` when an allocator is available.

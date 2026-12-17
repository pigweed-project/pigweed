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
#![no_std]

use exit_status::ExitStatus;
use foreign_box::ForeignBox;
use kernel::scheduler::{
    self, JoinResult, StackStorage, StackStorageExt as _, Thread, ThreadHandle,
};
use kernel::sync::event::{Event, EventConfig};
use kernel::sync::mutex::Mutex;
use kernel::{Duration, Instant, Kernel, Priority};
use pw_status::{Error, Result};

// Test cases needed:
// * Thread in interruptible wait (event/sleep) returns immediately upon being terminated.
// * Thread in non-interruptible wait (mutex) does not return immediately.
// * Interuptible waits will immediately return when thread is in terminated state.
// * non-Interuptible waits will still wait when thread is in terminated state.

type ThreadPair<K> = (ForeignBox<Thread<K>>, ForeignBox<Thread<K>>);

const TEST_THREAD_STACK_SIZE: usize = 2048;
pub struct TestState<K: Kernel> {
    thread: Thread<K>,
    stack: StackStorage<TEST_THREAD_STACK_SIZE>,
    utility_thread: Thread<K>,
    utility_stack: StackStorage<TEST_THREAD_STACK_SIZE>,
    event: Event<K>,
    mutex: Mutex<K, u32>,
    thread_handle_event: Event<K>,
}

impl<K: Kernel> TestState<K> {
    pub const fn new(kernel: K) -> Self {
        Self {
            thread: Thread::new(
                "test thread",
                Priority::DEFAULT_PRIORITY,
                kernel::scheduler::Stack::new(),
            ),
            stack: StackStorage::ZEROED,
            utility_thread: Thread::new(
                "utility thread",
                Priority::DEFAULT_PRIORITY,
                kernel::scheduler::Stack::new(),
            ),
            utility_stack: StackStorage::ZEROED,
            event: Event::new(kernel, EventConfig::ManualReset),
            mutex: Mutex::new(kernel, 0),
            thread_handle_event: Event::new(kernel, EventConfig::ManualReset),
        }
    }
}

pub fn wait_for_thread_state<K: Kernel>(
    kernel: K,
    thread: &ThreadHandle<K>,
    state: scheduler::State,
) -> Result<()> {
    let deadline = kernel.now() + Duration::from_millis(500);
    while thread.get_state(kernel) != state {
        let now = kernel.now();
        if now > deadline {
            return Err(Error::DeadlineExceeded);
        }
        let _ = kernel::sleep_until(kernel, now + Duration::from_millis(10));
    }

    Ok(())
}

pub fn run_test<T, F: FnOnce() -> Result<T>>(test_name: &str, test_fn: F) -> Result<T> {
    test_logger::start(test_name);
    let res = test_fn();

    match &res {
        Ok(_) => test_logger::passed(test_name),
        Err(e) => {
            test_logger::failed(test_name);
            test_logger::error!("status code: {}", *e as u32);
        }
    }

    res
}

pub fn test_main<K: Kernel>(kernel: K, state: &'static mut TestState<K>) -> Result<()> {
    let thread = run_test("Terminate Sleep", || {
        terminate_sleep_test(kernel, &mut state.thread, &mut state.stack)
    })?;

    let thread = run_test("Signaled Termination", || {
        signaled_termination_test(kernel, thread, &state.event)
    })?;

    let thread = run_test("Mutex", || mutex_test(kernel, thread, &state.mutex))?;

    let (thread, utility_thread) = run_test("Tread Ref Drop", || {
        thread_handle_drop_test(
            kernel,
            thread,
            &mut state.utility_thread,
            &mut state.utility_stack,
            &mut state.thread_handle_event,
        )
    })?;

    let (thread, utility_thread) = run_test("Join Survives Running Handle Drop", || {
        join_survives_running_handle_drop_test(kernel, thread, utility_thread, &state.event)
    })?;

    let (thread, utility_thread) = run_test("Join Survives Exit Before Handle Drop", || {
        join_survives_exit_before_handle_drop_test(kernel, thread, utility_thread, &state.event)
    })?;

    utility_thread.consume();
    thread.consume();

    Ok(())
}

// Spawns a thread that sleeps indefinitely then terminates it.  Sleeps
// use interruptible waits so this tests:
// - Terminating a thread causes an interruptible wait to exit with `Error::Canceled`.
// - Once in the terminating state, and interruptible wait will return immediately
//   with `Error::Canceled`.
fn terminate_sleep_test<K: Kernel>(
    kernel: K,
    thread: &'static mut Thread<K>,
    stack: &'static mut StackStorage<TEST_THREAD_STACK_SIZE>,
) -> Result<ForeignBox<Thread<K>>> {
    // As the first test, this initializes the thread for the first time as
    // as opposed to taking a `ForeignBox<Thread<K>>` like the other tests.
    let thread = scheduler::init_thread_in(
        kernel,
        thread,
        stack,
        "Termination Thread",
        Priority::DEFAULT_PRIORITY,
        terminate_sleep_thread_entry,
        0,
    );
    let mut thread_handle = kernel::start_thread(kernel, thread);

    // Spin until the termination thread is in the sleep's wait queue.
    wait_for_thread_state(
        kernel,
        &thread_handle,
        scheduler::State::WaitingInterruptible,
    )?;
    test_logger::info!("Termination thread observed in waiting state, terminating");

    thread_handle.terminate(kernel, ExitStatus::TerminatedBySyscall)?;

    test_logger::info!("Joining thread");

    let (thread, status) = thread_handle.join(kernel)?;
    pw_assert::assert!(status == ExitStatus::Success(0));
    test_logger::info!("Joined");

    Ok(thread)
}

fn terminate_sleep_thread_entry<K: Kernel>(kernel: K, _arg: usize) {
    // Sleep forever.  This ensure that this thread is in a wait queue.
    test_logger::info!("Termination thread starting and sleeping");
    let res = kernel::sleep_until(kernel, Instant::MAX);
    pw_assert::assert!(res == Err(Error::Cancelled));

    // Successive sleeps should return `Error::Canceled` immediately.
    test_logger::info!("Attempting second sleep");
    let res = kernel::sleep_until(kernel, Instant::MAX);
    pw_assert::assert!(res == Err(Error::Cancelled));

    test_logger::info!("Termination thread sleep canceled, exiting");
}

// Spawns a thread that waits on an event then signals that event causing the
// thread to exit normally.  This tests:
// - Normal thread exit by returning from its entry function.
fn signaled_termination_test<K: Kernel>(
    kernel: K,
    mut thread: ForeignBox<Thread<K>>,
    event: &'static Event<K>,
) -> Result<ForeignBox<Thread<K>>> {
    test_logger::info!("Starting signaled thread");
    thread.re_initialize_kernel_thread(kernel, signaled_sleep_entry, event);
    let thread_handle = kernel::start_thread(kernel, thread);

    wait_for_thread_state(
        kernel,
        &thread_handle,
        scheduler::State::WaitingInterruptible,
    )?;

    test_logger::info!("Signaling signaled thread");
    event.get_signaler().signal_and_wake();

    test_logger::info!("Joining signaled thread");
    let (thread, status) = thread_handle.join(kernel)?;
    pw_assert::assert!(status == ExitStatus::Success(0));
    test_logger::info!("Joined");

    Ok(thread)
}

fn signaled_sleep_entry<K: Kernel>(_kernel: K, event: &'static Event<K>) {
    test_logger::info!("Signaled thread starting, waiting");
    let res = event.wait();
    pw_assert::assert!(res.is_ok());

    test_logger::info!("Signaled thread exiting");
}

fn mutex_test<K: Kernel>(
    kernel: K,
    mut thread: ForeignBox<Thread<K>>,
    mutex: &'static Mutex<K, u32>,
) -> Result<ForeignBox<Thread<K>>> {
    test_logger::info!("Acquiring mutex");
    let guard = mutex.lock();

    test_logger::info!("Starting mutex thread");
    thread.re_initialize_kernel_thread(kernel, mutex_entry, mutex);
    let mut thread_handle = kernel::start_thread(kernel, thread);

    wait_for_thread_state(
        kernel,
        &thread_handle,
        scheduler::State::WaitingNonInterruptible,
    )?;
    test_logger::info!("Observed in waiting state, terminating");

    thread_handle.terminate(kernel, ExitStatus::TerminatedByKernel)?;

    // Mutexes are non-interruptible so the thread should still be in the waiting
    // state after the termination request.
    pw_assert::assert!(
        thread_handle.get_state(kernel) == scheduler::State::WaitingNonInterruptible
    );

    test_logger::info!("Releasing mutex");
    drop(guard);

    test_logger::info!("Joining mutex thread");
    let (thread, status) = thread_handle.join(kernel)?;
    pw_assert::assert!(status == ExitStatus::Success(0));
    test_logger::info!("Joined");

    // Confirm that the mutex thread was able to acquire the mutex after the
    // termination request and change its enclosed value.
    let val = *mutex.lock();
    pw_assert::eq!(val as u32, 1 as u32);

    Ok(thread)
}

fn mutex_entry<K: Kernel>(kernel: K, mutex: &'static Mutex<K, u32>) {
    // Since this thread is started with the mutex held, this should block.
    test_logger::info!("Mutex thread attempting to lock mutex");
    let guard = mutex.lock();
    test_logger::info!("Mutex thread acquired mutex");
    drop(guard);

    // Sleeps are interruptible so this will either early exit or be interrupted
    // when the test requests the threads termination.
    test_logger::info!("Mutex thread waiting to be terminated");
    let res = kernel::sleep_until(kernel, Instant::MAX);
    pw_assert::assert!(res == Err(Error::Cancelled));

    // Mutexes are non-interruptible so the thread can still acquire it while
    // in the termination state.
    *mutex.lock() = 1;
}

struct ThreadHandleUtilityArgs<'a, K: Kernel> {
    test_thread_handle: Option<ThreadHandle<K>>,
    event: &'a mut Event<K>,
}

fn thread_handle_drop_test<K: Kernel>(
    kernel: K,
    mut test_thread: ForeignBox<Thread<K>>,
    utility_thread: &'static mut Thread<K>,
    utility_stack: &'static mut StackStorage<TEST_THREAD_STACK_SIZE>,
    event: &'static mut Event<K>,
) -> Result<ThreadPair<K>> {
    test_logger::info!("Starting signaled thread");
    test_thread.re_initialize_kernel_thread(kernel, thread_handle_drop_entry, 0);
    let test_thread_handle = kernel::start_thread(kernel, test_thread);

    let signaler = event.get_signaler();
    let mut utility_args = ThreadHandleUtilityArgs {
        test_thread_handle: Some(test_thread_handle.clone()),
        event,
    };
    let utility_thread = scheduler::init_thread_in(
        kernel,
        utility_thread,
        utility_stack,
        "Utility Thread",
        Priority::DEFAULT_PRIORITY,
        thread_handle_drop_utility_entry,
        &mut utility_args,
    );
    let utility_thread_handle = kernel::start_thread(kernel, utility_thread);

    // Wait for the test thread to exit and be in the termination queue waiting
    // to be joined.
    wait_for_thread_state(kernel, &test_thread_handle, scheduler::State::Terminated)?;

    // The thread should also be marked as terminating.
    pw_assert::assert!(test_thread_handle.is_terminating(kernel));

    // An immediate attempt to join should time out because the utility thread
    // still holds a reference to it.
    test_logger::info!("Attempting initial join of test thread");
    let test_thread_handle =
        match test_thread_handle.join_until(kernel, kernel.now() + Duration::from_millis(500)) {
            kernel::scheduler::JoinResult::Joined(_, _) => {
                pw_assert::panic!("Initial join should have timed out");
            }
            kernel::scheduler::JoinResult::Err { error, thread } => {
                pw_assert::assert!(error == Error::DeadlineExceeded);
                thread
            }
        };
    test_logger::info!("Join timed out as expected. Signaling utility thread to drop ref");
    signaler.signal_and_wake();

    test_logger::info!("Joining test thread");
    let (test_thread, status) = test_thread_handle.join(kernel)?;
    pw_assert::assert!(status == ExitStatus::Success(0));
    test_logger::info!("Joined");

    test_logger::info!("Joining utility thread");
    let (utility_thread, status) = utility_thread_handle.join(kernel)?;
    pw_assert::assert!(status == ExitStatus::Success(0));
    test_logger::info!("Joined");

    Ok((test_thread, utility_thread))
}

fn thread_handle_drop_entry<K: Kernel>(_kernel: K, _arg: usize) {
    test_logger::info!("Test thread started and exiting");
}

fn thread_handle_drop_utility_entry<K: Kernel>(kernel: K, args: &mut ThreadHandleUtilityArgs<K>) {
    test_logger::info!("Utility thread waiting for signal");
    let _ = args.event.wait();
    test_logger::info!("Got signal to drop thread ref.  Waiting for test to enter join()");
    let _ = kernel::sleep_until(kernel, kernel.now() + Duration::from_millis(500));

    test_logger::info!("Dropping thread ref");
    let _ = args.test_thread_handle.take();
    test_logger::info!("Exiting");
}

struct JoinWaiterArgs<K: Kernel> {
    handle: Option<ThreadHandle<K>>,
    joined_thread: Option<ForeignBox<Thread<K>>>,
    result: Result<ExitStatus>,
}

fn join_waiter_entry<K: Kernel>(kernel: K, args: &mut JoinWaiterArgs<K>) {
    let Some(handle) = args.handle.take() else {
        pw_assert::panic!("Join waiter missing thread handle");
    };
    match handle.join_until(kernel, Instant::MAX) {
        JoinResult::Joined(thread, status) => {
            args.joined_thread = Some(thread);
            args.result = Ok(status);
        }
        JoinResult::Err { error, thread } => {
            drop(thread);
            args.result = Err(error);
        }
    }
}

fn join_survives_running_handle_drop_test<K: Kernel>(
    kernel: K,
    mut test_thread: ForeignBox<Thread<K>>,
    mut waiter_thread: ForeignBox<Thread<K>>,
    event: &'static Event<K>,
) -> Result<ThreadPair<K>> {
    let signaler = event.get_signaler();
    signaler.unsignal();

    test_thread.re_initialize_kernel_thread(kernel, signaled_sleep_entry, event);
    let test_thread_handle = kernel::start_thread(kernel, test_thread);
    let extra_handle = test_thread_handle.clone();

    let mut waiter_args = JoinWaiterArgs {
        handle: Some(test_thread_handle),
        joined_thread: None,
        result: Err(Error::Unknown),
    };
    waiter_thread.re_initialize_kernel_thread(kernel, join_waiter_entry, &mut waiter_args);
    let waiter_handle = kernel::start_thread(kernel, waiter_thread);

    let target_waiting = wait_for_thread_state(
        kernel,
        &extra_handle,
        scheduler::State::WaitingInterruptible,
    );
    let waiter_waiting = wait_for_thread_state(
        kernel,
        &waiter_handle,
        scheduler::State::WaitingInterruptible,
    );

    // Drop the extra handle (`prev_value == 2`) while the target thread is
    // still running. `thread_signal_join` must not wake `waiter_thread` before
    // the target thread enters `State::Terminated`.
    drop(extra_handle);
    let _ = kernel::sleep_until(kernel, kernel.now() + Duration::from_millis(20));
    let waiter_still_waiting =
        waiter_handle.get_state(kernel) == scheduler::State::WaitingInterruptible;

    // Release target and join waiter before asserting so `waiter_args` stays
    // valid until `waiter_thread` has exited.
    signaler.signal_and_wake();
    let (waiter_thread, waiter_status) = waiter_handle.join(kernel)?;

    target_waiting?;
    waiter_waiting?;
    pw_assert::assert!(waiter_still_waiting);
    pw_assert::assert!(waiter_status == ExitStatus::Success(0));
    pw_assert::assert!(waiter_args.result == Ok(ExitStatus::Success(0)));

    let Some(test_thread) = waiter_args.joined_thread.take() else {
        pw_assert::panic!("Join waiter did not return joined thread");
    };
    Ok((test_thread, waiter_thread))
}

fn join_survives_exit_before_handle_drop_test<K: Kernel>(
    kernel: K,
    mut test_thread: ForeignBox<Thread<K>>,
    mut waiter_thread: ForeignBox<Thread<K>>,
    event: &'static Event<K>,
) -> Result<ThreadPair<K>> {
    let signaler = event.get_signaler();
    signaler.unsignal();

    test_thread.re_initialize_kernel_thread(kernel, signaled_sleep_entry, event);
    let test_thread_handle = kernel::start_thread(kernel, test_thread);
    let extra_handle = test_thread_handle.clone();

    let mut waiter_args = JoinWaiterArgs {
        handle: Some(test_thread_handle),
        joined_thread: None,
        result: Err(Error::Unknown),
    };
    waiter_thread.re_initialize_kernel_thread(kernel, join_waiter_entry, &mut waiter_args);
    let waiter_handle = kernel::start_thread(kernel, waiter_thread);

    let waiter_waiting = wait_for_thread_state(
        kernel,
        &waiter_handle,
        scheduler::State::WaitingInterruptible,
    );

    // Let the target thread exit while `extra_handle` keeps `ref_count == 2`.
    // `thread_exit` signals `waiter_thread`'s `join_event`, which must
    // auto-reset so `join_until` re-blocks cleanly instead of spinning into
    // `Error::AlreadyExists` and panicking in `Event::drop`.
    signaler.signal_and_wake();
    let target_terminated =
        wait_for_thread_state(kernel, &extra_handle, scheduler::State::Terminated);
    let _ = kernel::sleep_until(kernel, kernel.now() + Duration::from_millis(20));
    let waiter_still_waiting =
        waiter_handle.get_state(kernel) == scheduler::State::WaitingInterruptible;

    // Dropping `extra_handle` (`prev_value == 2`) now wakes `waiter_thread` to
    // complete the join.
    drop(extra_handle);
    let (waiter_thread, waiter_status) = waiter_handle.join(kernel)?;

    waiter_waiting?;
    target_terminated?;
    pw_assert::assert!(waiter_still_waiting);
    pw_assert::assert!(waiter_status == ExitStatus::Success(0));
    pw_assert::assert!(waiter_args.result == Ok(ExitStatus::Success(0)));

    let Some(test_thread) = waiter_args.joined_thread.take() else {
        pw_assert::panic!("Join waiter did not return joined thread");
    };
    Ok((test_thread, waiter_thread))
}

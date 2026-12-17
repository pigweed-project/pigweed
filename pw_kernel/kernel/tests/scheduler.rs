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

#[cfg(test)]
mod tests {
    use core::ptr::NonNull;

    #[cfg(feature = "arch_arm_cortex_m")]
    use arch_arm_cortex_m::Arch;
    #[cfg(feature = "arch_riscv")]
    use arch_riscv::Arch;
    use foreign_box::{ForeignBox, ForeignRcState, StaticStorage};
    use kernel::Priority;
    use kernel::object::{
        ExitStatus, KernelObject as _, NullObjectTable, ObjectTable, ProcessObject, Signals,
        SyscallBuffer,
    };
    use kernel::scheduler::{
        Process, Stack, StackStorage, StackStorageExt as _, Thread, ThreadState, add_process,
    };
    use memory_config::{MemoryRegion, MemoryRegionType};
    use pw_status::Error;
    use unittest::test;

    type ArchMemoryConfig = <<Arch as kernel::Arch>::ThreadState as ThreadState>::MemoryConfig;

    const RW_DATA_MEMORY_CONFIG: ArchMemoryConfig = ArchMemoryConfig::const_new(&[
        MemoryRegion::new(MemoryRegionType::ReadWriteData, 0x0000_0000, 0x8000_0000),
        MemoryRegion::new(MemoryRegionType::ReadWriteData, 0x8000_0000, 0xc000_0000),
    ]);

    static TEST_OBJECT_TABLE: NullObjectTable = NullObjectTable::new();

    fn null_object_table() -> ForeignBox<dyn ObjectTable<Arch>> {
        let table_ref: &dyn ObjectTable<Arch> = &TEST_OBJECT_TABLE;
        // SAFETY: `TEST_OBJECT_TABLE` is a static zero-sized immutable value.
        unsafe { ForeignBox::new(NonNull::from_ref(table_ref)) }
    }

    #[test(needs_kernel)]
    fn syscall_buffer_new_in_current_process_succeeds_without_deadlock() -> unittest::Result<()> {
        let data = [1u8, 2, 3, 4];
        let buffer = SyscallBuffer::new_in_current_process(
            Arch,
            MemoryRegionType::ReadOnlyData,
            data.as_ptr().expose_provenance(),
            4,
        );
        // Depending on the current kernel process memory config (e.g., empty or
        // ePMP-locked `KERNEL_MEMORY_REGIONS`), stack memory may not be mapped
        // for `range_has_access`, so `PermissionDenied` may be expected; either
        // outcome exercises locking the scheduler and borrowing the current
        // process handle without deadlocking.
        unittest::assert_true!(matches!(buffer, Ok(_) | Err(Error::PermissionDenied)));
        Ok(())
    }

    #[test(needs_kernel)]
    fn syscall_buffer_new_in_current_process_error_without_deadlock() -> unittest::Result<()> {
        let res = SyscallBuffer::new_in_current_process(Arch, MemoryRegionType::ReadOnlyData, 0, 4);
        unittest::assert_eq!(res.err(), Some(Error::InvalidArgument));
        Ok(())
    }

    #[test(needs_kernel)]
    fn thread_initialize_non_priv_on_terminating_process_drops_handle_locked()
    -> unittest::Result<()> {
        static PROCESS_STORAGE: StaticStorage<Process<Arch>> = StaticStorage::new();
        static KERNEL_STACK: StaticStorage<StackStorage<256>> = StaticStorage::new();
        static USER_STACK: StaticStorage<StackStorage<256>> = StaticStorage::new();

        // SAFETY: Each unit test executes at most once in the runner, so
        // `PROCESS_STORAGE` is initialized once and remains valid for `'static`
        // while owned by the scheduler's `process_list`.
        let process_ref = unsafe {
            PROCESS_STORAGE.init(Process::new(
                "terminating_test_process",
                RW_DATA_MEMORY_CONFIG,
                null_object_table(),
            ))
        };
        // SAFETY: `process_ref` points to uniquely owned `'static` storage.
        let process_box = unsafe { ForeignBox::new(NonNull::from_mut(process_ref)) };
        let process_handle = add_process(Arch, process_box);
        process_handle.terminate(Arch, ExitStatus::Success(0));

        // SAFETY: Each unit test executes at most once, so these static stacks
        // are initialized once in writable RAM.
        let kernel_stack = unsafe { KERNEL_STACK.init(StackStorage::ZEROED) };
        let user_stack = unsafe { USER_STACK.init(StackStorage::ZEROED) };
        let mut thread = Thread::new(
            "init_fail_thread",
            Priority::DEFAULT_PRIORITY,
            Stack::from_slice(&mut kernel_stack.stack),
        );
        let user_sp = Stack::from_slice(&mut user_stack.stack)
            .end()
            .expose_provenance();

        // Clones `process_handle` (`ref_count` 1 -> 2). `thread_initialize`
        // sees `ProcessState::Terminating` and must drop the handle via
        // `drop_locked` (`prev_value == 2`) without recursively locking the
        // scheduler.
        // SAFETY: `process_handle` is a valid handle and `USER_STACK` is valid
        // writable memory within `RW_DATA_MEMORY_CONFIG`.
        let res = unsafe {
            thread.initialize_non_priv_thread(Arch, process_handle.clone(), 0, user_sp, (0, 0, 0))
        };
        unittest::assert_eq!(res, Err(Error::FailedPrecondition));

        // Dropping a second clone outside the scheduler lock must also succeed
        // cleanly without underflow or deadlock.
        drop(process_handle.clone());
        Ok(())
    }

    #[cfg(feature = "arch_arm_cortex_m")]
    #[test(needs_kernel)]
    fn thread_initialize_non_priv_invalid_user_stack_drops_handle_locked() -> unittest::Result<()> {
        static PROCESS_STORAGE: StaticStorage<Process<Arch>> = StaticStorage::new();
        static KERNEL_STACK: StaticStorage<StackStorage<256>> = StaticStorage::new();
        static USER_STACK: StaticStorage<StackStorage<256>> = StaticStorage::new();

        // SAFETY: Each unit test executes at most once in the runner, so
        // `PROCESS_STORAGE` is initialized once and remains valid for `'static`
        // while owned by the scheduler's `process_list`.
        let process_ref = unsafe {
            PROCESS_STORAGE.init(Process::new(
                "empty_mem_test_process",
                ArchMemoryConfig::const_new(&[]),
                null_object_table(),
            ))
        };
        // SAFETY: `process_ref` points to uniquely owned `'static` storage.
        let process_box = unsafe { ForeignBox::new(NonNull::from_mut(process_ref)) };
        let process_handle = add_process(Arch, process_box);

        // SAFETY: Each unit test executes at most once, so these static stacks
        // are initialized once in writable RAM.
        let kernel_stack = unsafe { KERNEL_STACK.init(StackStorage::ZEROED) };
        let user_stack = unsafe { USER_STACK.init(StackStorage::ZEROED) };
        let mut thread = Thread::new(
            "bad_stack_thread",
            Priority::DEFAULT_PRIORITY,
            Stack::from_slice(&mut kernel_stack.stack),
        );
        let user_sp = Stack::from_slice(&mut user_stack.stack)
            .end()
            .expose_provenance();

        // `initialize_user_state` rejects `user_sp` against the empty
        // `MemoryConfig` and must drop the cloned handle (`prev_value == 2`)
        // via `drop_locked` without recursively locking the scheduler.
        // SAFETY: `process_handle` is a valid handle; `initialize_user_state`
        // validates `user_sp` before writing.
        let res = unsafe {
            thread.initialize_non_priv_thread(Arch, process_handle.clone(), 0, user_sp, (0, 0, 0))
        };
        unittest::assert_eq!(res, Err(Error::PermissionDenied));
        Ok(())
    }

    #[test(needs_kernel)]
    fn process_handle_drop_on_non_terminated_process_does_not_raise_joinable()
    -> unittest::Result<()> {
        static PROCESS_STORAGE: StaticStorage<Process<Arch>> = StaticStorage::new();
        static OBJECT_STORAGE: StaticStorage<
            ForeignRcState<<Arch as kernel::Arch>::AtomicUsize, ProcessObject<Arch>>,
        > = StaticStorage::new();

        // SAFETY: Each unit test executes at most once in the runner, so both
        // statics are initialized once and remain valid for `'static`.
        let process_ref = unsafe {
            PROCESS_STORAGE.init(Process::new(
                "non_terminated_signal_test_process",
                ArchMemoryConfig::const_new(&[]),
                null_object_table(),
            ))
        };
        // SAFETY: `process_ref` points to uniquely owned `'static` storage.
        let process_box = unsafe { ForeignBox::new(NonNull::from_mut(process_ref)) };
        // SAFETY: `OBJECT_STORAGE` is initialized once for `'static`.
        let object_state = unsafe {
            OBJECT_STORAGE.init(ForeignRcState::new(ProcessObject::new(process_box, None)))
        };
        // SAFETY: `create_first_ref` is called once immediately after `new`.
        let process_object = unsafe { object_state.create_first_ref() };

        unittest::assert_eq!(process_object.start(Arch), Ok(()));
        // `terminate` clones the running `ProcessHandle` (`ref_count` 1 -> 2),
        // transitions `Active -> Terminating`, and drops the clone
        // (`prev_value == 2`), exercising `ProcessHandle::drop` ->
        // `process_signal_join` while the process is not yet `Terminated`.
        unittest::assert_eq!(process_object.terminate(Arch), Ok(()));

        let signals = process_object
            .base()
            .expect("ProcessObject has an ObjectBase")
            .active_signals(Arch);
        unittest::assert_false!(signals.contains(Signals::JOINABLE));
        Ok(())
    }
}

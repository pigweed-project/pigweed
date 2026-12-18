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

use core::mem::MaybeUninit;
use core::{ptr, slice};

use console::Console;
use foreign_box::ForeignRc;
use memory_config::MemoryRegionType;
use pw_cast::CastInto as _;
use pw_log::info;
use pw_status::{Error, Result};
use pw_time_core::{Clock, Instant};
use syscall_defs::{ExitStatus, Signals, SysCallId, SysCallReturnValue, WaitReturn};

use crate::Kernel;
use crate::interrupt_controller::InterruptController;
use crate::object::{KernelObject, SyscallBuffer};
const SYSCALL_DEBUG: bool = false;
const SYSCALL_TRACE: bool = true;

/// An arch-specific collection of syscall arguments
///
/// Since architectures ABI, calling, and syscall conventions can differ, this
/// trait provides a common API for extracting syscall arguments.  The API does
/// not provide any index based methods for retrieving arguments because, on some
/// architectures, the location of an argument can depend of the size of the
/// preceding arguments.
pub trait SyscallArgs<'a> {
    /// Return the next `usize` argument.
    fn next_usize(&mut self) -> Result<usize>;

    /// Return the next `u64` argument.
    fn next_u64(&mut self) -> Result<u64>;

    /// Return the next `u32` argument.
    #[inline(always)]
    fn next_u32(&mut self) -> Result<u32> {
        u32::try_from(self.next_usize()?).map_err(|_| Error::InvalidArgument)
    }

    /// Return the next `Instant` argument.
    #[inline(always)]
    fn next_instant<C: Clock>(&mut self) -> Result<Instant<C>> {
        Ok(Instant::from_ticks(self.next_u64()?))
    }
}

pub fn lookup_handle<K: Kernel>(
    kernel: K,
    handle: u32,
) -> Result<ForeignRc<K::AtomicUsize, dyn KernelObject<K>>> {
    let Some(object) = kernel
        .get_scheduler()
        .lock(kernel)
        .current_thread()
        .get_object(kernel, handle)
    else {
        log_if::debug_if!(
            SYSCALL_DEBUG,
            "sycall: ObjectWait can't access handle {:#010x}",
            handle as u32
        );
        return Err(Error::OutOfRange);
    };

    Ok(object)
}

fn handle_object_wait<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<WaitReturn> {
    let handle = args.next_u32()?;
    let signals = args.next_u32()?;
    let deadline = args.next_instant()?;
    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling object_wait {:#010x} {:#010x} {:#018x}",
        handle as u32,
        signals as u32,
        deadline.ticks() as u64
    );

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "object_wait handle={:#010x} signals={:#010x}",
        handle as u32,
        signals as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let Some(signal_mask) = Signals::from_bits(signals) else {
        log_if::debug_if!(
            SYSCALL_DEBUG,
            "syscall: ObjectWait invalid signal mask: {:#010x}",
            signals as u32
        );

        return Err(Error::InvalidArgument);
    };

    let ret = object.object_wait(kernel, signal_mask, deadline);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: object_wait complete");

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_wait_group_add<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    let wait_group_handle = args.next_u32()?;
    let object_handle = args.next_u32()?;
    let signals = args.next_u32()?;
    let user_data = args.next_usize()?;

    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling wait_group_add {:#010x} {:#010x} {:#010x} {:#x}",
        wait_group_handle as u32,
        object_handle as u32,
        signals as u32,
        user_data as usize
    );

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "wait_group_add wait_group_handle={:#010x} object_handle={:#010x} signals={:#010x} user_data={:#x}",
        wait_group_handle as u32,
        object_handle as u32,
        signals as u32,
        user_data as usize
    );

    let wait_group = lookup_handle(kernel, wait_group_handle)?;
    let object = lookup_handle(kernel, object_handle)?;
    let Some(signal_mask) = Signals::from_bits(signals) else {
        log_if::debug_if!(
            SYSCALL_DEBUG,
            "syscall: WaitGroupAdd invalid signal mask: {:#010x}",
            signals as u32
        );

        return Err(Error::InvalidArgument);
    };

    // Safety: `wait_group` is returned from lookup_handle() as a ForeignRc.
    let ret = unsafe { wait_group.wait_group_add(kernel, &*object, signal_mask, user_data) };
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: wait_group_add complete");

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_wait_group_remove<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    let wait_group_handle = args.next_u32()?;
    let object_handle = args.next_u32()?;

    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling wait_group_remove {:#010x} {:#010x}",
        wait_group_handle as u32,
        object_handle as u32
    );

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "wait_group_remove wait_group_handle={:#010x} object_handle={:#010x}",
        wait_group_handle as u32,
        object_handle as u32,
    );

    let wait_group = lookup_handle(kernel, wait_group_handle)?;
    let object = lookup_handle(kernel, object_handle)?;
    let ret = wait_group.wait_group_remove(kernel, &*object);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: wait_group_remove complete");

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_channel_transact<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<u64> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling channel_transact");
    let handle = args.next_u32()?;
    let send_data_addr = args.next_usize()?;
    let send_data_len = args.next_usize()?;
    let recv_data_addr = args.next_usize()?;
    let recv_data_len = args.next_usize()?;
    let deadline: Instant<K::Clock> = args.next_instant()?;

    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling channel_transact({:#x}, {:#x}, {:#x}, {:#x}, {:#x}, {:#x})",
        handle as u32,
        send_data_addr as usize,
        send_data_len as usize,
        recv_data_addr as usize,
        recv_data_len as usize,
        deadline.ticks() as u64,
    );

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_transact handle={:#010x} send_data_len={:#x} recv_data_len={:#x}",
        handle as u32,
        send_data_len as usize,
        recv_data_len as usize,
    );

    let object = lookup_handle(kernel, handle)?;
    let send_buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadOnlyData,
        send_data_addr,
        send_data_len.cast_signed(),
    )?;
    let recv_buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadWriteData,
        recv_data_addr,
        recv_data_len.cast_signed(),
    )?;

    let ret = object.channel_transact(kernel, send_buffer, recv_buffer, deadline);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: channel_transact complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret.map(|v| v.cast_into())
}

fn handle_channel_async_transact<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling channel_async_transact");
    let handle = args.next_u32()?;
    let send_data_addr = args.next_usize()?;
    let send_data_len = args.next_usize()?;
    let recv_data_addr = args.next_usize()?;
    let recv_data_len = args.next_usize()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_async_transact handle={:#010x} send_data_len={:#x} recv_data_len={:#x}",
        handle as u32,
        send_data_len as usize,
        recv_data_len as usize,
    );

    let object = lookup_handle(kernel, handle)?;
    let send_buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadOnlyData,
        send_data_addr,
        send_data_len.cast_signed(),
    )?;
    let recv_buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadWriteData,
        recv_data_addr,
        recv_data_len.cast_signed(),
    )?;

    let ret = object.channel_async_transact(kernel, send_buffer, recv_buffer);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: channel_async_transact complete");

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_channel_async_transact_complete<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<u64> {
    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling channel_async_transact_complete"
    );
    let handle = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_async_transact_complete handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;

    let ret = object.channel_async_transact_complete(kernel);
    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: channel_async_transact_complete complete"
    );
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret.map(|v| v.cast_into())
}

fn handle_channel_async_cancel<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling channel_async_cancel");
    let handle = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_async_cancel handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;

    let ret = object.channel_async_cancel(kernel);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: channel_async_cancel complete");

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_channel_read<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<u64> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling channel_read");
    let handle = args.next_u32()?;
    let offset = args.next_usize()?;
    let buffer_addr = args.next_usize()?;
    let buffer_len = args.next_usize()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_read handle={:#010x} offset={:#x} buffer_len={:#x}",
        handle as u32,
        offset as usize,
        buffer_len as usize,
    );

    let object = lookup_handle(kernel, handle)?;
    let buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadWriteData,
        buffer_addr,
        buffer_len.cast_signed(),
    )?;

    let ret = object.channel_read(kernel, offset, buffer);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: channel_read complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret.map(|v| v.cast_into())
}

fn handle_channel_respond<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling channel_respond");
    let handle = args.next_u32()?;
    let buffer_addr = args.next_usize()?;
    let buffer_len = args.next_usize()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "channel_respond handle={:#010x} buffer_len={:#x}",
        handle as u32,
        buffer_len as usize,
    );

    let object = lookup_handle(kernel, handle)?;
    let buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadOnlyData,
        buffer_addr,
        buffer_len.cast_signed(),
    )?;

    let ret = object.channel_respond(kernel, buffer);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: channel_respond complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_interrupt_ack<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling interrupt_ack");
    let handle = args.next_u32()?;
    let signals = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "interrupt_ack handle={:#010x} signals={:#010x}",
        handle as u32,
        signals as u32,
    );

    let Some(signal_mask) = Signals::from_bits(signals) else {
        log_if::debug_if!(
            SYSCALL_DEBUG,
            "syscall: InterruptAck invalid signal mask: {:#010x}",
            signals as u32
        );

        return Err(Error::InvalidArgument);
    };

    let object = lookup_handle(kernel, handle)?;
    let ret = object.interrupt_ack(kernel, signal_mask);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: interrupt_ack complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_thread_start<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling thread_start");
    let handle = args.next_u32()?;
    let initial_pc = args.next_usize()?;
    let initial_sp = args.next_usize()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "thread_start handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let ret = object.thread_start(kernel, initial_pc, initial_sp);
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_task_terminate<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling task_terminate");
    let handle = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "task_terminate handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let ret = object.task_terminate(kernel);

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_task_join<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<ExitStatus> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling task_join");
    let handle = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "task_join handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let ret = object.task_join(kernel);

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_thread_exit<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> ! {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling thread_exit");
    // TODO: b/510812835 - infallible syscalls.
    let exit_code = args.next_u32().unwrap_or(0);

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "thread_exit exit_code={}",
        exit_code as u32,
    );

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    crate::scheduler::exit_thread(kernel, syscall_defs::ExitStatus::Success(exit_code));
}

fn handle_process_exit<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> ! {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling process_exit");
    // TODO: b/510812835 - infallible syscalls.
    let exit_code = args.next_u32().unwrap_or(0);

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "process_exit exit_code={}",
        exit_code as u32,
    );

    let mut sched = kernel.get_scheduler().lock(kernel);
    sched.process_terminate_current(syscall_defs::ExitStatus::Success(exit_code));

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    // Release the scheduler lock before exiting the current thread.
    drop(sched);

    // Now exit the current thread as well.
    crate::scheduler::exit_thread(kernel, syscall_defs::ExitStatus::ProcessTerminated);
}

fn handle_process_start<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling process_start");
    let handle = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "process_start handle={:#010x}",
        handle as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let ret = object.process_start(kernel);

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_set_peer_user_signal<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<()> {
    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: handling object_set_peer_user_signal"
    );
    let handle = args.next_u32()?;
    let set = args.next_u32()? != 0;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "object_set_peer_user_signal handle={:#010x} set={}",
        handle as u32,
        u32::from(set) as u32,
    );

    let object = lookup_handle(kernel, handle)?;
    let ret = object.object_set_peer_user_signal(kernel, set);
    log_if::debug_if!(
        SYSCALL_DEBUG,
        "syscall: object_set_peer_user_signal complete"
    );

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

// TODO: Remove this syscall when logging is added.
fn handle_debug_putc<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<u64> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling debug_putc");
    let arg = args.next_u32()?;

    let c = char::from_u32(arg).ok_or(Error::InvalidArgument)?;
    crate::trace_span_start_if!(kernel, SYSCALL_TRACE, "debug_putc c={}", c as char);
    let sched = kernel.get_scheduler().lock(kernel);
    info!("{}: {}", sched.current_thread().name as &str, c as char);
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: debug_putc complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    Ok(u64::from(arg))
}

// TODO: Consider adding an feature flagged PowerManager object and move this shutdown call to it.
fn handle_debug_shutdown<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<u64> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling debug_shutdown");
    let exit_code = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "debug_shutdown exit_code={}",
        exit_code as u32,
    );
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    if exit_code != 0 {
        // Allow `kernel` to be unused if `system_dump_on_failure` is not enabled.
        let _ = kernel;
        #[cfg(feature = "system_dump_on_failure")]
        {
            pw_log::info!(
                "Kernel exiting with failure code {}. Dumping system state:",
                exit_code as i32
            );

            kernel.get_scheduler().lock(kernel).dump(kernel);
        }
    }
    crate::target::shutdown(exit_code);
}

// 80 bytes (a 16-byte multiple) fits a full default-sized
// `Base64TokenizedMessageWriter` frame (74 bytes: `$` + 72 base64 + `\n`) in a
// single `Console::write_all` call so per-call-locking backends do not split it
// mid-message.
const DEBUG_LOG_STAGING_BUF_SIZE: usize = 80;

/// Copy a raw pointer buffer in [`DEBUG_LOG_STAGING_BUF_SIZE`]-byte stack
/// chunks and pass each initialized chunk to `write_chunk`.
///
/// # Safety
/// If `len > 0`, `ptr..ptr + len` must be non-null, non-wrapping, have
/// `len <= isize::MAX`, lie within a single allocated object with valid read
/// provenance, remain valid for reads of initialized bytes with no concurrent
/// writes (no data races, including from `write_chunk`) for the duration of the
/// call, and not overlap the current kernel stack.
unsafe fn write_raw_chunks(
    mut ptr: *const u8,
    mut len: usize,
    mut write_chunk: impl FnMut(&[u8]) -> Result<()>,
) -> Result<()> {
    let mut buf = MaybeUninit::<[u8; DEBUG_LOG_STAGING_BUF_SIZE]>::uninit();
    let dst = buf.as_mut_ptr().cast::<u8>();

    while len > 0 {
        let chunk_len = len.min(DEBUG_LOG_STAGING_BUF_SIZE);
        // SAFETY: `chunk_len <= len <= isize::MAX`. `ptr..ptr + chunk_len` is a
        // subrange of the caller-validated range, so it lies within a single
        // allocated object with valid read provenance, holds initialized bytes
        // with no concurrent writes, and is disjoint from the kernel stack
        // (`dst`). `dst..dst + chunk_len` is valid for writes with alignment 1.
        unsafe {
            ptr::copy_nonoverlapping(ptr, dst, chunk_len);
        }
        // SAFETY: `copy_nonoverlapping` initialized `chunk_len` bytes at `dst`,
        // which stays live and unaliased for the duration of `write_chunk`.
        let chunk = unsafe { slice::from_raw_parts(dst.cast_const(), chunk_len) };
        write_chunk(chunk)?;
        // `ptr..ptr + len` does not wrap; `wrapping_add` preserves provenance
        // without requiring an `inbounds` offset on the final iteration.
        ptr = ptr.wrapping_add(chunk_len);
        len -= chunk_len;
    }

    Ok(())
}

/// Write a raw pointer buffer to the console.
///
/// Care is taken to isolate this function's staging buffer so it does not push
/// `debug_log` past the kernel stack high-water mark of deeper paths:
/// - Marked `#[inline(never)]` so the staging buffer is not hoisted into the
///   shared syscall dispatch frame (`handle_svc` / `handle_ecall` /
///   `trap_handler`).
/// - Scoped to a single `(ptr, len)` write (rather than all of
///   `handle_debug_log`) so its frame does not overlap buffer-validation or
///   other sibling callee frames.
/// - Only reachable from `debug_log` on userspace threads' kernel stacks, where
///   this frame (including the 80-byte buffer) plus `console_backend_write_all`
///   stays well below blocking, IPC, exit/termination, and `TokenizedWriter`
///   paths (including at preemptible points on Cortex-M) for normal threads and
///   in-tree backends.
///
/// # Safety
/// If `len > 0`, `ptr..ptr + len` must be non-null, non-wrapping, have
/// `len <= isize::MAX`, lie within a single allocated object with valid read
/// provenance, remain valid for reads of initialized bytes with no concurrent
/// writes (no data races) for the duration of the call, and not overlap the
/// current kernel stack.
#[inline(never)]
unsafe fn write_raw_to_console(console: &mut Console, ptr: *const u8, len: usize) -> Result<()> {
    // SAFETY: Caller upholds the `ptr..ptr + len` validity, provenance,
    // no-concurrent-writes, and stack-disjointness preconditions;
    // `Console::write_all` only reads the staged `chunk` slice and does not
    // mutate user memory.
    unsafe { write_raw_chunks(ptr, len, |chunk| console.write_all(chunk)) }
}

fn handle_debug_log<'a, K: Kernel>(kernel: K, mut args: K::SyscallArgs<'a>) -> Result<()> {
    let buffer_addr = args.next_usize()?;
    let buffer_len = args.next_usize()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "debug_log buffer_len={:#x}",
        buffer_len as usize,
    );

    let buffer = SyscallBuffer::new_in_current_process(
        kernel,
        MemoryRegionType::ReadOnlyData,
        buffer_addr,
        buffer_len.cast_signed(),
    )?;
    let mut console = console::Console::new();
    for byteslice in buffer.as_slices() {
        // SAFETY: `byteslice` is a live `&[u8]` from `SyscallBuffer::as_slices()`
        // (non-null, non-wrapping, `len <= isize::MAX`, within one allocated
        // object with valid read provenance, initialized readable bytes). The
        // current thread keeps the owning process alive, `Buffer`'s syscall
        // contract forbids concurrent userspace writes for the call, and user
        // processes do not have access to the kernel stack.
        unsafe { write_raw_to_console(&mut console, byteslice.as_ptr(), byteslice.len()) }?;
    }

    let ret = Ok(());

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ret
}

fn handle_debug_trigger_interrupt<'a, K: Kernel>(
    kernel: K,
    mut args: K::SyscallArgs<'a>,
) -> Result<()> {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: handling debug_trigger_interrupt");

    let irq = args.next_u32()?;

    crate::trace_span_start_if!(
        kernel,
        SYSCALL_TRACE,
        "debug_trigger_interrupt irq={}",
        irq as u32,
    );

    K::InterruptController::trigger_interrupt(irq);

    log_if::debug_if!(SYSCALL_DEBUG, "syscall: debug_trigger_interrupt complete");
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    Ok(())
}

fn handle_debug_clock_now<'a, K: Kernel>(kernel: K, mut _args: K::SyscallArgs<'a>) -> u64 {
    crate::trace_span_start_if!(kernel, SYSCALL_TRACE, "debug_clock_now");

    let ticks = kernel.now().ticks();

    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    ticks
}

/// Handle a system call.
///
/// This is the architecture-independent entry point for system calls.
///
/// # Requirements
/// The architecture-specific code calling this function MUST check if the
/// current thread is terminating before returning to userspace (e.g., by
/// calling `kernel::interrupt_controller::handle_thread_termination`).
/// Since in-kernel thread termination is advisory, this ensures that
/// terminating threads actually exit instead of returning to userspace.
pub fn handle_syscall<'a, K: Kernel>(
    kernel: K,
    id: u16,
    args: K::SyscallArgs<'a>,
) -> SysCallReturnValue {
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: {:#06x}", id as usize);

    crate::trace_span_start_if!(kernel, SYSCALL_TRACE, "syscall_handler",);

    // Instead of having a architecture independent match here, an array of
    // extern "C" function pointers could be kept and use the architecture's
    // calling convention to directly call them.
    //
    // This allows [`arch::arm_cortex_m::in_interrupt_handler()`] to treat
    // active SVCalls as not in interrupt context.
    let id = match SysCallId::try_from(id) {
        Ok(id) => id,
        Err(_) => {
            log_if::debug_if!(
                SYSCALL_DEBUG,
                "syscall: unknown syscall {}",
                u32::from(id) as u32
            );
            return SysCallReturnValue::from(-(Error::InvalidArgument as isize) as i64);
        }
    };

    let res: SysCallReturnValue = {
        match id {
            SysCallId::ObjectWait => handle_object_wait(kernel, args).into(),
            SysCallId::WaitGroupAdd => handle_wait_group_add(kernel, args).into(),
            SysCallId::WaitGroupRemove => handle_wait_group_remove(kernel, args).into(),
            SysCallId::ChannelTransact => handle_channel_transact(kernel, args).into(),
            SysCallId::ChannelAsyncTransact => handle_channel_async_transact(kernel, args).into(),
            SysCallId::ChannelAsyncTransactComplete => {
                handle_channel_async_transact_complete(kernel, args).into()
            }
            SysCallId::ChannelAsyncCancel => handle_channel_async_cancel(kernel, args).into(),
            SysCallId::ChannelRead => handle_channel_read(kernel, args).into(),
            SysCallId::ChannelRespond => handle_channel_respond(kernel, args).into(),
            SysCallId::InterruptAck => handle_interrupt_ack(kernel, args).into(),
            SysCallId::ThreadStart => handle_thread_start(kernel, args).into(),
            SysCallId::TaskTerminate => handle_task_terminate(kernel, args).into(),
            SysCallId::TaskJoin => handle_task_join(kernel, args).into(),
            SysCallId::ThreadExit => handle_thread_exit(kernel, args),
            SysCallId::ProcessStart => handle_process_start(kernel, args).into(),
            SysCallId::ProcessExit => handle_process_exit(kernel, args),
            SysCallId::RaisePeerUserSignal => handle_set_peer_user_signal(kernel, args).into(),
            SysCallId::DebugPutc => handle_debug_putc(kernel, args).into(),
            SysCallId::DebugShutdown => handle_debug_shutdown(kernel, args).into(),
            SysCallId::DebugLog => handle_debug_log(kernel, args).into(),
            SysCallId::DebugNop => 0u64.into(),
            SysCallId::DebugTriggerInterrupt => handle_debug_trigger_interrupt(kernel, args).into(),
            SysCallId::DebugClockNow => handle_debug_clock_now(kernel, args).into(),
            SysCallId::SysCallLowerBound
            | SysCallId::SysCallUpperBound
            | SysCallId::DebugSysCallLowerBound
            | SysCallId::DebugSysCallUpperBound => {
                pw_assert::panic!("Marker variants are unreachable");
            }
        }
    };
    log_if::debug_if!(SYSCALL_DEBUG, "syscall: {:#06x} returning", id as usize);
    crate::trace_span_end_if!(kernel, SYSCALL_TRACE);

    res
}

#[cfg(test)]
mod tests {
    use unittest::test;

    use super::*;

    const fn make_pattern<const N: usize>() -> [u8; N] {
        let mut buf = [0u8; N];
        let mut i = 0;
        let mut val = 0u8;
        while i < N {
            buf[i] = val;
            val = val.wrapping_add(1);
            i += 1;
        }
        buf
    }

    static PATTERN: [u8; DEBUG_LOG_STAGING_BUF_SIZE * 2 + 5] = make_pattern();

    fn assert_staged_chunks(input: &'static [u8], expected_lens: &[usize]) -> unittest::Result<()> {
        let input_start = input.as_ptr().addr();
        let input_end = input_start + input.len();
        let mut offset: usize = 0;
        let mut calls = 0;
        let mut len_mismatch = false;
        let mut data_mismatch = false;
        let mut aliased = false;

        // SAFETY: `input` is a slice of immutable static initialized memory
        // outside the kernel stack, so it cannot wrap, exceed `isize::MAX`,
        // overlap the stack, or be concurrently mutated during the call.
        let res = unsafe {
            write_raw_chunks(input.as_ptr(), input.len(), |chunk| {
                if expected_lens.get(calls) != Some(&chunk.len()) {
                    len_mismatch = true;
                }
                if input.get(offset..offset.saturating_add(chunk.len())) != Some(chunk) {
                    data_mismatch = true;
                }
                let chunk_start = chunk.as_ptr().addr();
                let chunk_end = chunk_start.saturating_add(chunk.len());
                if chunk_start < input_end && input_start < chunk_end {
                    aliased = true;
                }
                offset = offset.saturating_add(chunk.len());
                calls += 1;
                Ok(())
            })
        };

        unittest::assert_eq!(res, Ok(()));
        unittest::assert_eq!(calls, expected_lens.len());
        unittest::assert_eq!(offset, input.len());
        unittest::assert_false!(len_mismatch);
        unittest::assert_false!(data_mismatch);
        unittest::assert_false!(aliased);
        Ok(())
    }

    #[test]
    fn write_raw_chunks_empty_skips_write() -> unittest::Result<()> {
        let mut calls = 0;
        // SAFETY: `len == 0`, so `write_raw_chunks` requires no valid pointer
        // range and performs no reads.
        let res = unsafe {
            write_raw_chunks(ptr::null(), 0, |_| {
                calls += 1;
                Ok(())
            })
        };
        unittest::assert_eq!(res, Ok(()));
        unittest::assert_eq!(calls, 0);
        Ok(())
    }

    #[test]
    fn write_raw_chunks_single_partial_chunk() -> unittest::Result<()> {
        assert_staged_chunks(&PATTERN[..13], &[13])
    }

    #[test]
    fn write_raw_chunks_exact_buffer_size() -> unittest::Result<()> {
        assert_staged_chunks(
            &PATTERN[..DEBUG_LOG_STAGING_BUF_SIZE],
            &[DEBUG_LOG_STAGING_BUF_SIZE],
        )
    }

    #[test]
    fn write_raw_chunks_multiple_chunks() -> unittest::Result<()> {
        assert_staged_chunks(
            &PATTERN,
            &[DEBUG_LOG_STAGING_BUF_SIZE, DEBUG_LOG_STAGING_BUF_SIZE, 5],
        )
    }

    #[test]
    fn write_raw_chunks_propagates_error_and_stops() -> unittest::Result<()> {
        let mut calls = 0;
        // SAFETY: `PATTERN` is immutable static initialized memory outside the
        // kernel stack and is never mutated.
        let res = unsafe {
            write_raw_chunks(PATTERN.as_ptr(), PATTERN.len(), |_| {
                calls += 1;
                if calls == 2 {
                    return Err(Error::DataLoss);
                }
                Ok(())
            })
        };
        unittest::assert_eq!(res, Err(Error::DataLoss));
        unittest::assert_eq!(calls, 2);
        Ok(())
    }
}

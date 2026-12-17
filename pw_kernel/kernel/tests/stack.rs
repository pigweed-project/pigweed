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

#[cfg(test)]
mod tests {
    use core::mem::MaybeUninit;

    use foreign_box::StaticStorage;
    use kernel::scheduler::{Stack, StackStorage, StackStorageExt as _};
    use unittest::test;

    #[test]
    fn stack_initialize_fills_stack_with_pattern() -> unittest::Result<()> {
        const STACK_SIZE: usize = 256;
        let mut storage = StackStorage::<STACK_SIZE> {
            stack: [MaybeUninit::uninit(); STACK_SIZE],
        };

        {
            // SAFETY: `storage.stack` is a valid 256-byte mutable array that
            // outlives `stack` and is not accessed through any other reference
            // or pointer until after `stack` is dropped at the end of this
            // block.
            let mut stack =
                unsafe { Stack::from_raw_parts(storage.stack.as_mut_ptr(), STACK_SIZE) };
            // SAFETY: No thread is executing on `stack`.
            unsafe {
                stack.initialize();
            }
        }

        let stack_slice = unsafe {
            core::slice::from_raw_parts(
                storage.stack.as_ptr().cast::<u32>(),
                STACK_SIZE / size_of::<u32>(),
            )
        };

        for &val in stack_slice.iter() {
            unittest::assert_eq!(val, magic_values::UNUSED_STACK_PATTERN);
        }

        Ok(())
    }

    #[test]
    fn stack_from_raw_parts_zero_length_is_noop() -> unittest::Result<()> {
        let mut storage = StackStorage::<8> {
            stack: [MaybeUninit::new(0x5a); 8],
        };
        let ptr = storage.stack.as_mut_ptr();

        {
            // SAFETY: `ptr` is aligned to 8 bytes (via `StackStorage`), `len`
            // is 0, and `storage` is not accessed until `stack` is dropped.
            let mut stack = unsafe { Stack::from_raw_parts(ptr, 0) };
            unittest::assert_eq!(stack.start(), ptr.cast_const());
            unittest::assert_eq!(stack.end(), ptr.cast_const());
            unittest::assert_false!(stack.contains(ptr.cast_const()));
            // SAFETY: No thread is executing on `stack`.
            unsafe {
                stack.initialize();
            }
        }

        for byte in &storage.stack {
            // SAFETY: Every byte was initialized to `0x5a` above and `initialize`
            // performed zero writes.
            unittest::assert_eq!(unsafe { byte.assume_init() }, 0x5a);
        }

        Ok(())
    }

    #[test]
    fn stack_from_slice_and_end_mut() -> unittest::Result<()> {
        const STACK_SIZE: usize = 64;
        static STORAGE: StaticStorage<StackStorage<STACK_SIZE>> = StaticStorage::new();

        // SAFETY: Each unit test executes at most once in the runner.
        let storage = unsafe { STORAGE.init(StackStorage::ZEROED) };
        let expected_start = storage.stack.as_ptr();
        // SAFETY: `STACK_SIZE` is the exact length of `storage.stack`.
        let expected_end = unsafe { expected_start.add(STACK_SIZE) };

        let mut stack = Stack::from_slice(&mut storage.stack);
        unittest::assert_eq!(stack.start(), expected_start);
        unittest::assert_eq!(stack.end(), expected_end);
        // SAFETY: No thread is executing on `stack`, and the returned pointer
        // is only compared for address equality (not dereferenced).
        unittest::assert_eq!(unsafe { stack.end_mut() }.cast_const(), expected_end);

        unittest::assert_true!(stack.contains(expected_start));
        unittest::assert_false!(stack.contains(expected_end));

        // SAFETY: No thread is executing on `stack`.
        unsafe {
            stack.initialize();
        }
        // SAFETY: `stack.start()` is 8-byte aligned and `initialize()` wrote
        // `STACK_SIZE` initialized `u32` words.
        let words = unsafe {
            core::slice::from_raw_parts(stack.start().cast::<u32>(), STACK_SIZE / size_of::<u32>())
        };
        for &word in words {
            unittest::assert_eq!(word, magic_values::UNUSED_STACK_PATTERN);
        }

        Ok(())
    }
}

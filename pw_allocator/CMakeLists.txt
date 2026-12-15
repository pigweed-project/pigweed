# Copyright 2023 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.

include($ENV{PW_ROOT}/pw_build/pigweed.cmake)

# The core target of this module.

pw_add_library(pw_allocator STATIC
  HEADERS
    public/pw_allocator/allocator.h
    public/pw_allocator/capability.h
    public/pw_allocator/deallocator.h
    public/pw_allocator/enable_shared_from_this.h
    public/pw_allocator/internal/bit.h
    public/pw_allocator/internal/control_block.h
    public/pw_allocator/internal/managed_ptr.h
    public/pw_allocator/layout.h
    public/pw_allocator/pool.h
    public/pw_allocator/shared_ptr.h
    public/pw_allocator/unique_ptr.h
    public/pw_allocator/weak_ptr.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.config
    pw_allocator.fragmentation
    pw_allocator.hardening
    pw_assert.assert
    pw_numeric.checked_arithmetic
    pw_bytes
    pw_preprocessor
    pw_status
    pw_result
  PRIVATE_DEPS
    pw_assert.check
    pw_bytes.alignment
    pw_third_party.fuchsia.stdcompat
  SOURCES
    allocator.cc
    control_block.cc
    deallocator.cc
    managed_ptr.cc
)

# TODO(b/376730645): These deprecated aliases cannot be removed yet due to
# downstream dependencies.
add_library(pw_allocator.allocator ALIAS pw_allocator)
add_library(pw_allocator.deallocator ALIAS pw_allocator)

# Module configuration

pw_add_module_config(pw_allocator_CONFIG)

pw_add_library(pw_allocator.config INTERFACE
  HEADERS
    public/pw_allocator/config.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    ${pw_allocator_CONFIG}
    pw_preprocessor
)

pw_add_library(pw_allocator.test_config INTERFACE
  PUBLIC_DEFINES
    PW_ALLOCATOR_HARDENING=PW_ALLOCATOR_HARDENING_DEBUG
    PW_ALLOCATOR_BLOCK_POISON_INTERVAL=4
)

# Libraries

pw_add_library(pw_allocator.abstract_allocator INTERFACE
  HEADERS
    public/pw_allocator/abstract_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_deallocator
    pw_preprocessor
)

pw_add_library(pw_allocator.abstract_deallocator INTERFACE
  HEADERS
    public/pw_allocator/abstract_deallocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_result
    pw_status
)

pw_add_library(pw_allocator.abstract_pool INTERFACE
  HEADERS
    public/pw_allocator/abstract_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_deallocator
    pw_preprocessor
)

pw_add_library(pw_allocator.allocator_as_pool STATIC
  HEADERS
    public/pw_allocator/allocator_as_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_pool
    pw_preprocessor
    pw_status
  SOURCES
    allocator_as_pool.cc
)

pw_add_library(pw_allocator.async_pool STATIC
  HEADERS
    public/pw_allocator/async_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.forwarding_pool
    pw_async2
    pw_preprocessor
  SOURCES
    async_pool.cc
)

pw_add_library(pw_allocator.best_fit INTERFACE
  HEADERS
    public/pw_allocator/best_fit.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.bucket.sorted
    pw_allocator.bucket.fast_sorted
    pw_allocator.config
    pw_preprocessor
)

pw_add_library(pw_allocator.block_allocator STATIC
  HEADERS
    public/pw_allocator/block_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.config
    pw_allocator.block.allocatable
    pw_allocator.block.basic
    pw_allocator.block.iterable
    pw_allocator.block.result
    pw_allocator.block.poisonable
    pw_allocator.block.with_layout
    pw_allocator.fragmentation
    pw_allocator.hardening
    pw_assert.assert
    pw_bytes
    pw_preprocessor
    pw_result
    pw_status
  PRIVATE_DEPS
    pw_assert.check
  SOURCES
    block_allocator.cc
)

pw_add_library(pw_allocator.bucket_allocator INTERFACE
  HEADERS
    public/pw_allocator/bucket_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.bucket.unordered
    pw_preprocessor
    pw_status
)

pw_add_library(pw_allocator.buddy_allocator STATIC
  HEADERS
    public/pw_allocator/buddy_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.abstract_allocator
    pw_allocator.block.basic
    pw_allocator.bucket.unordered
    pw_allocator.hardening
    pw_bytes
    pw_containers.vector
    pw_preprocessor
    pw_status
  PRIVATE_DEPS
    pw_allocator
    pw_assert.check
    pw_numeric.checked_arithmetic
    pw_third_party.fuchsia.stdcompat
  SOURCES
    buddy_allocator.cc
)

pw_add_library(pw_allocator.bump_allocator STATIC
  HEADERS
    public/pw_allocator/bump_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_allocator
    pw_bytes
    pw_preprocessor
  PRIVATE_DEPS
    pw_bytes.alignment
  SOURCES
    bump_allocator.cc
)

pw_add_library(pw_allocator.chunk_pool STATIC
  HEADERS
    public/pw_allocator/chunk_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_pool
    pw_bytes
    pw_preprocessor
    pw_result
    pw_status
  PRIVATE_DEPS
    pw_bytes.alignment
    pw_assert.check
    pw_third_party.fuchsia.stdcompat
  SOURCES
    chunk_pool.cc
)

pw_add_library(pw_allocator.dl_allocator INTERFACE
  HEADERS
    public/pw_allocator/dl_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.bucket.fast_sorted
    pw_allocator.bucket.unordered
    pw_allocator.config
    pw_preprocessor
    pw_third_party.fuchsia.stdcompat
)

pw_add_library(pw_allocator.fallback_allocator STATIC
  SOURCES
    fallback_allocator.cc
  HEADERS
    public/pw_allocator/fallback_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_preprocessor
    pw_result
    pw_status
  PRIVATE_DEPS
    pw_assert.check
)

pw_add_library(pw_allocator.first_fit INTERFACE
  HEADERS
    public/pw_allocator/first_fit.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.config
    pw_allocator.block.detailed_block
    pw_allocator.bucket.sequenced
    pw_preprocessor
)

pw_add_library(pw_allocator.forwarding_allocator INTERFACE
  HEADERS
    public/pw_allocator/forwarding_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_preprocessor
    pw_result
)

pw_add_library(pw_allocator.forwarding_pool INTERFACE
  HEADERS
    public/pw_allocator/forwarding_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_preprocessor
    pw_result
)

pw_add_library(pw_allocator.fragmentation STATIC
  HEADERS
    public/pw_allocator/fragmentation.h
  PUBLIC_INCLUDES
    public
  PRIVATE_DEPS
    pw_assert.check
    pw_numeric.checked_arithmetic
  SOURCES
    fragmentation.cc
)

pw_add_library(pw_allocator.framing_allocator STATIC
  HEADERS
    public/pw_allocator/framing_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.bump_allocator
    pw_allocator.forwarding_allocator
    pw_allocator.hardening
    pw_allocator
    pw_assert.assert
    pw_bytes.alignment
    pw_preprocessor
    pw_status
  PRIVATE_DEPS
    pw_assert.check
  SOURCES
    framing_allocator.cc
)

pw_add_library(pw_allocator.freertos_allocator STATIC
  PUBLIC_DEPS
    pw_allocator.freertos_allocator_headers
  SOURCES
    freertos_allocator.cc
  PRIVATE_DEPS
    pw_third_party.freertos
)

# Provide a separate header library to allow the unit tests to use a stub
# implementation of FreeRTOS.
pw_add_library(pw_allocator.freertos_allocator_headers INTERFACE
  HEADERS
    public/pw_allocator/freertos_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.abstract_allocator
    pw_preprocessor
)

pw_add_library(pw_allocator.guarded_allocator STATIC
  HEADERS
    public/pw_allocator/guarded_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.framing_allocator
    pw_allocator.synchronized_allocator
    pw_preprocessor
    pw_result
    pw_sync.borrow
  PRIVATE_DEPS
    pw_assert.check
    pw_bytes.alignment
    pw_span
    pw_third_party.fuchsia.stdcompat
  SOURCES
    guarded_allocator.cc
)

pw_add_library(pw_allocator.hardening INTERFACE
  HEADERS
    public/pw_allocator/hardening.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.config
    pw_assert.assert
    pw_numeric.checked_arithmetic
)

pw_add_library(pw_allocator.libc_allocator STATIC
  SOURCES
    libc_allocator.cc
  HEADERS
    public/pw_allocator/libc_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_allocator
    pw_preprocessor
)

pw_add_library(pw_allocator.null_allocator STATIC
  SOURCES
    null_allocator.cc
  HEADERS
    public/pw_allocator/null_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.abstract_allocator
    pw_preprocessor
)

pw_add_library(pw_allocator.origin_allocator STATIC
  HEADERS
    public/pw_allocator/origin_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.framing_allocator
    pw_preprocessor
    pw_tokenizer
  SOURCES
    origin_allocator.cc
  PRIVATE_DEPS
    pw_assert.check
)

pw_add_library(pw_allocator.metrics INTERFACE
  HEADERS
    public/pw_allocator/metrics.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_metric
)

pw_add_library(pw_allocator.pmr_allocator STATIC
  HEADERS
    public/pw_allocator/pmr_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.config
    pw_preprocessor
    pw_status
  SOURCES
    pmr_allocator.cc
  PRIVATE_DEPS
    pw_assert.check
)

pw_add_library(pw_allocator.synchronized_allocator INTERFACE
  HEADERS
    public/pw_allocator/synchronized_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.forwarding_allocator
    pw_preprocessor
    pw_sync.borrow
    pw_sync.lock_annotations
    pw_sync.no_lock
)

pw_add_library(pw_allocator.tagging_allocator STATIC
  HEADERS
    public/pw_allocator/tagging_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.framing_allocator
    pw_preprocessor
    pw_tokenizer
  SOURCES
    tagging_allocator.cc
)

pw_add_library(pw_allocator.tlsf_allocator INTERFACE
  HEADERS
    public/pw_allocator/tlsf_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.bucket.sorted
    pw_allocator.bucket.fast_sorted
    pw_allocator.config
    pw_preprocessor
    pw_third_party.fuchsia.stdcompat
)

pw_add_library(pw_allocator.tracking_allocator INTERFACE
  HEADERS
    public/pw_allocator/tracking_allocator.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.forwarding_allocator
    pw_allocator.metrics
    pw_assert.assert
    pw_preprocessor
    pw_status
)

pw_add_library(pw_allocator.typed_pool INTERFACE
  HEADERS
    public/pw_allocator/typed_pool.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.chunk_pool
    pw_allocator.hardening
    pw_bytes
    pw_preprocessor
)

pw_add_library(pw_allocator.worst_fit INTERFACE
  HEADERS
    public/pw_allocator/worst_fit.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.bucket.sorted
    pw_allocator.bucket.fast_sorted
    pw_allocator.config
    pw_preprocessor
)

# Test support

pw_add_library(pw_allocator.testing INTERFACE
  HEADERS
    public/pw_allocator/fault_injecting_allocator.h
    public/pw_allocator/testing.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.first_fit
    pw_allocator.forwarding_allocator
    pw_allocator.hardening
    pw_allocator.metrics
    pw_allocator.test_config
    pw_allocator.tracking_allocator
    pw_assert.assert
    pw_bytes
    pw_preprocessor
    pw_result
    pw_status
    pw_unit_test
)

pw_add_library(pw_allocator.block_allocator_testing INTERFACE
  HEADERS
    public/pw_allocator/block_allocator_testing.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.block.testing
    pw_allocator.block_allocator
    pw_allocator.block.detailed_block
    pw_allocator.fuzzing
    pw_allocator.test_harness
    pw_assert.assert
    pw_bytes.alignment
    pw_status
    pw_third_party.fuchsia.stdcompat
    pw_unit_test
)

pw_add_library(pw_allocator.counter STATIC
  HEADERS
    public/pw_allocator/internal/counter.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.testing
    pw_unit_test
  SOURCES
    counter.cc
)

pw_add_library(pw_allocator._freertos_testing STATIC
  HEADERS
    private_overrides/FreeRTOS.h
  PUBLIC_INCLUDES
    private_overrides
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.testing
  SOURCES
    freertos_testing.cc
)

pw_add_library(pw_allocator.sync_allocator_testing STATIC
  HEADERS
    public/pw_allocator/sync_allocator_testing.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.test_config
    pw_containers.vector
    pw_sync.binary_semaphore
    pw_thread.test_thread_context
    pw_thread.thread
    pw_thread.thread_core
    pw_unit_test
  PRIVATE_DEPS
    pw_status
    pw_thread.yield
  SOURCES
    sync_allocator_testing.cc
)

pw_add_library(pw_allocator.test_harness STATIC
  HEADERS
    public/pw_allocator/test_harness.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_containers.intrusive_list
    pw_containers.vector
    pw_random
  PRIVATE_DEPS
    pw_assert.assert
    pw_assert.check
    pw_third_party.fuchsia.stdcompat
  SOURCES
    test_harness.cc
)

pw_add_library(pw_allocator.fuzzing STATIC
  HEADERS
    public/pw_allocator/fuzzing.h
  PUBLIC_INCLUDES
    public
  PUBLIC_DEPS
    pw_allocator
    pw_allocator.test_harness
    pw_fuzzer.fuzztest
  SOURCES
    fuzzing.cc
)

# Tests

pw_add_test(pw_allocator.abstract_allocator_test
  SOURCES
    abstract_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.abstract_allocator
    pw_allocator.testing
    pw_status
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.abstract_deallocator_test
  SOURCES
    abstract_deallocator_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.abstract_deallocator
    pw_allocator.testing
    pw_status
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.abstract_pool_test
  SOURCES
    abstract_pool_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.abstract_pool
    pw_allocator.testing
    pw_status
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.allocator_as_pool_test
  SOURCES
    allocator_as_pool_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.allocator_as_pool
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.allocator_test
  SOURCES
    allocator_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.abstract_allocator
    pw_allocator.counter
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.async_pool_test
  SOURCES
    async_pool_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.async_pool
    pw_allocator.chunk_pool
    pw_allocator.testing
    pw_allocator.testing
    pw_async2
    pw_async2.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.best_fit_test
  SOURCES
    best_fit_test.cc
  PRIVATE_DEPS
    pw_allocator.best_fit
    pw_allocator.block_allocator_testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.bucket_allocator_test
  SOURCES
    bucket_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.bucket_allocator
    pw_allocator.block_allocator_testing
    pw_allocator.bucket_allocator
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.buddy_allocator_test
  SOURCES
    buddy_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.buddy_allocator
    pw_allocator.fuzzing
    pw_allocator.testing
    pw_bytes.alignment
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.bump_allocator_test
  SOURCES
    bump_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.bump_allocator
    pw_allocator.testing
    pw_third_party.fuchsia.stdcompat
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.chunk_pool_test
  SOURCES
    chunk_pool_test.cc
  PRIVATE_DEPS
    pw_allocator.counter
    pw_allocator.chunk_pool
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.dl_allocator_test
  SOURCES
    dl_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.block_allocator_testing
    pw_allocator.dl_allocator
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.fault_injecting_allocator_test
  PRIVATE_DEPS
    pw_allocator.testing
  SOURCES
    fault_injecting_allocator_test.cc
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.fallback_allocator_test
  PRIVATE_DEPS
    pw_allocator.fallback_allocator
    pw_allocator.forwarding_allocator
    pw_allocator.null_allocator
    pw_allocator.testing
    pw_status
  SOURCES
    fallback_allocator_test.cc
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.first_fit_test
  SOURCES
    first_fit_test.cc
  PRIVATE_DEPS
    pw_allocator.block_allocator_testing
    pw_allocator.first_fit
    pw_third_party.fuchsia.stdcompat
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.fragmentation_test
  SOURCES
    fragmentation_test.cc
  PRIVATE_DEPS
    pw_allocator.fragmentation
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.framing_allocator_test
  SOURCES
    framing_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.framing_allocator
    pw_allocator.testing
    pw_compilation_testing._pigweed_only_negative_compilation
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.freertos_allocator_test
  SOURCES
    freertos_allocator.cc
    freertos_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.freertos_allocator_headers
    pw_allocator.testing
    pw_allocator._freertos_testing
)

pw_add_test(pw_allocator.guarded_allocator_test
  SOURCES
    guarded_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.first_fit
    pw_allocator.guarded_allocator
    pw_allocator.sync_allocator_testing
    pw_sync.interrupt_spin_lock
    pw_sync.mutex
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.layout_test
  SOURCES
    layout_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.testing
    pw_result
    pw_status
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.libc_allocator_test
  SOURCES
    libc_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.libc_allocator
    pw_allocator.testing
    pw_unit_test
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.lifetime_test
  SOURCES
    lifetime_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.best_fit
    pw_allocator.bump_allocator
    pw_allocator.chunk_pool
    pw_allocator.config
    pw_allocator.origin_allocator
    pw_allocator.pmr_allocator
    pw_allocator.synchronized_allocator
    pw_allocator.tagging_allocator
    pw_allocator.testing
    pw_allocator.tracking_allocator
    pw_compilation_testing._pigweed_only_negative_compilation
    pw_preprocessor
    pw_sync.borrow
    pw_sync.no_lock
    pw_tokenizer
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.metrics_test
  SOURCES
    metrics_test.cc
  PRIVATE_DEPS
    pw_allocator.metrics
    pw_unit_test
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.null_allocator_test
  SOURCES
    null_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.null_allocator
    pw_allocator.testing
    pw_unit_test
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.origin_allocator_test
  SOURCES
    origin_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.origin_allocator
    pw_allocator
    pw_allocator.testing
    pw_tokenizer
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.pmr_allocator_test
  SOURCES
    pmr_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.pmr_allocator
    pw_allocator.testing
    pw_unit_test
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.shared_ptr_test
  SOURCES
    shared_ptr_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.counter
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.synchronized_allocator_test
  SOURCES
    synchronized_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.first_fit
    pw_allocator.testing
    pw_allocator.test_harness
    pw_allocator.synchronized_allocator
    pw_allocator.sync_allocator_testing
    pw_polyfill
    pw_sync.interrupt_spin_lock
    pw_sync.mutex
    pw_sync.no_lock
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.tagging_allocator_test
  SOURCES
    tagging_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.tagging_allocator
    pw_allocator.testing
    pw_tokenizer
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.tlsf_allocator_test
  SOURCES
    tlsf_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator.block_allocator_testing
    pw_allocator.tlsf_allocator
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.tracking_allocator_test
  SOURCES
    tracking_allocator_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.first_fit
    pw_allocator.forwarding_allocator
    pw_allocator.metrics
    pw_allocator.testing
    pw_allocator.tracking_allocator
    pw_compilation_testing._pigweed_only_negative_compilation
    pw_log
    pw_metric
    pw_polyfill
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.typed_pool_test
  SOURCES
    typed_pool_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.testing
    pw_allocator.typed_pool
    pw_bytes.alignment
    pw_unit_test
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.unique_ptr_test
  SOURCES
    unique_ptr_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.counter
    pw_allocator.testing
    pw_compilation_testing._pigweed_only_negative_compilation
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.enable_shared_from_this_test
  SOURCES
    enable_shared_from_this_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.weak_ptr_test
  SOURCES
    weak_ptr_test.cc
  PRIVATE_DEPS
    pw_allocator
    pw_allocator.counter
    pw_allocator.testing
  GROUPS
    modules
    pw_allocator
)

pw_add_test(pw_allocator.worst_fit_test
  SOURCES
    worst_fit_test.cc
  PRIVATE_DEPS
    pw_allocator.block_allocator_testing
    pw_allocator.worst_fit
  GROUPS
    modules
    pw_allocator
)

add_subdirectory(benchmarks)
add_subdirectory(block)
add_subdirectory(bucket)
add_subdirectory(examples)

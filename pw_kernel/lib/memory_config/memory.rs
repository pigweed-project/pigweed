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

use core::mem;

const READABLE: usize = 1 << 0;
const WRITEABLE: usize = 1 << 1;
const EXECUTABLE: usize = 1 << 2;
const DEVICE: usize = 1 << 3;

#[derive(Clone, Copy)]
#[allow(dead_code)]
#[repr(usize)]
pub enum MemoryRegionType {
    /// Read Only, Non-Executable data.
    ReadOnlyData = READABLE,

    /// Mode Read/Write, Non-Executable data.
    ReadWriteData = READABLE | WRITEABLE,

    /// Mode Read Only, Executable data.
    ReadOnlyExecutable = READABLE | EXECUTABLE,

    /// Mode Read/Write, Executable data.
    ReadWriteExecutable = READABLE | WRITEABLE | EXECUTABLE,

    /// Device MMIO memory.
    Device = READABLE | WRITEABLE | DEVICE,
}

impl MemoryRegionType {
    #[must_use]
    pub fn has_access(&self, request: Self) -> bool {
        let request_bits = request as usize;
        let self_bits = *self as usize;
        request_bits & self_bits == request_bits
    }

    #[must_use]
    const fn is_mask_set(&self, mask: usize) -> bool {
        *self as usize & mask == mask
    }

    #[must_use]
    pub const fn is_readable(&self) -> bool {
        self.is_mask_set(READABLE)
    }

    #[must_use]
    pub const fn is_writeable(&self) -> bool {
        self.is_mask_set(WRITEABLE)
    }

    #[must_use]
    pub const fn is_executable(&self) -> bool {
        self.is_mask_set(EXECUTABLE)
    }
}

/// Architecture independent memory region description.
///
/// `MemoryRegion` provides an architecture independent way to describe a memory
/// regions and its configuration.
#[allow(dead_code)]
pub struct MemoryRegion {
    /// Type of the memory region
    pub ty: MemoryRegionType,

    /// Start address of the memory region (inclusive)
    pub start: usize,

    /// End address of the memory region (exclusive)
    pub end: usize,
}

impl MemoryRegion {
    #[must_use]
    pub const fn new(ty: MemoryRegionType, start: usize, end: usize) -> Self {
        Self { ty, start, end }
    }

    /// Returns whether `self` permits access to `region`.
    ///
    /// Returns `false` for empty or inverted regions.
    #[must_use]
    pub fn has_access(&self, region: &Self) -> bool {
        if region.start >= region.end {
            return false;
        }
        if region.start < self.start || region.end > self.end {
            return false;
        }

        self.ty.has_access(region.ty)
    }

    #[must_use]
    pub fn regions_have_access(regions: &[Self], validation_region: &Self) -> bool {
        regions.iter().fold(false, |acc, region| {
            acc | region.has_access(validation_region)
        })
    }

    /// Calculates the size of the region.
    #[must_use]
    pub const fn size(&self) -> usize {
        self.end - self.start
    }

    /// Returns whether the region is a naturally aligned power of two.  This means the size of
    /// the region is a power of two, and the start address is aligned with respect to size.
    #[must_use]
    pub const fn is_napot(&self) -> bool {
        let size = self.size();
        size.is_power_of_two() && self.start & (size - 1) == 0
    }
}

/// Architecture agnostic operation on memory configuration
pub trait MemoryConfig {
    const KERNEL_THREAD_MEMORY_CONFIG: Self;

    /// Check for access to specified address range.
    ///
    /// Returns true if the memory configuration has access (as specified by
    /// `access_type` to the memory range specified by `start_addr` (inclusive)
    /// and `end_addr` (exclusive).
    #[allow(dead_code)]
    fn range_has_access(
        &self,
        access_type: MemoryRegionType,
        start_addr: usize,
        end_addr: usize,
    ) -> bool;

    /// Check for access to a specified object.
    ///
    /// Returns `true` if the memory configuration has access (as specified by
    /// `access_type`) to the byte range
    /// `[object.addr(), object.addr() + mem::size_of::<T>())`.
    ///
    /// Returns `false` if `T` is zero-sized (`mem::size_of::<T>() == 0`) or if
    /// computing the exclusive end address overflows `usize`.
    #[allow(dead_code)]
    #[must_use]
    fn has_access<T: Sized>(&self, access_type: MemoryRegionType, object: *const T) -> bool {
        let size = mem::size_of::<T>();
        if size == 0 {
            return false;
        }
        let start = object.addr();
        let Some(end) = start.checked_add(size) else {
            return false;
        };
        self.range_has_access(access_type, start, end)
    }
}

#[cfg(test)]
mod tests {
    use core::{mem, ptr};

    use unittest::test;

    use crate::{MemoryConfig, MemoryRegion, MemoryRegionType};

    #[test]
    fn memory_type_is_readable_returns_correct_value() -> unittest::Result<()> {
        unittest::assert_true!(MemoryRegionType::ReadOnlyData.is_readable());
        unittest::assert_true!(MemoryRegionType::ReadWriteData.is_readable());
        unittest::assert_true!(MemoryRegionType::ReadOnlyExecutable.is_readable());
        unittest::assert_true!(MemoryRegionType::ReadWriteExecutable.is_readable());
        unittest::assert_true!(MemoryRegionType::Device.is_readable());
        Ok(())
    }

    #[test]
    fn memory_type_is_writeable_returns_correct_value() -> unittest::Result<()> {
        unittest::assert_false!(MemoryRegionType::ReadOnlyData.is_writeable());
        unittest::assert_true!(MemoryRegionType::ReadWriteData.is_writeable());
        unittest::assert_false!(MemoryRegionType::ReadOnlyExecutable.is_writeable());
        unittest::assert_true!(MemoryRegionType::ReadWriteExecutable.is_writeable());
        unittest::assert_true!(MemoryRegionType::Device.is_writeable());
        Ok(())
    }

    #[test]
    fn memory_type_is_executable_returns_correct_value() -> unittest::Result<()> {
        unittest::assert_false!(MemoryRegionType::ReadOnlyData.is_executable());
        unittest::assert_false!(MemoryRegionType::ReadWriteData.is_executable());
        unittest::assert_true!(MemoryRegionType::ReadOnlyExecutable.is_executable());
        unittest::assert_true!(MemoryRegionType::ReadWriteExecutable.is_executable());
        unittest::assert_false!(MemoryRegionType::Device.is_executable());
        Ok(())
    }

    #[test]
    fn memory_type_has_access_returns_correct_value() -> unittest::Result<()> {
        // These checks are implemented using bit masks/math so the full space
        // is validated explicitly.
        unittest::assert_true!(
            MemoryRegionType::ReadOnlyData.has_access(MemoryRegionType::ReadOnlyData)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyData.has_access(MemoryRegionType::ReadWriteData)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyData.has_access(MemoryRegionType::ReadOnlyExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyData.has_access(MemoryRegionType::ReadWriteExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyData.has_access(MemoryRegionType::Device)
        );

        unittest::assert_true!(
            MemoryRegionType::ReadWriteData.has_access(MemoryRegionType::ReadOnlyData)
        );
        unittest::assert_true!(
            MemoryRegionType::ReadWriteData.has_access(MemoryRegionType::ReadWriteData)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadWriteData.has_access(MemoryRegionType::ReadOnlyExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadWriteData.has_access(MemoryRegionType::ReadWriteExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadWriteData.has_access(MemoryRegionType::Device)
        );

        unittest::assert_true!(
            MemoryRegionType::ReadOnlyExecutable.has_access(MemoryRegionType::ReadOnlyData)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyExecutable.has_access(MemoryRegionType::ReadWriteData)
        );
        unittest::assert_true!(
            MemoryRegionType::ReadOnlyExecutable.has_access(MemoryRegionType::ReadOnlyExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyExecutable.has_access(MemoryRegionType::ReadWriteExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadOnlyExecutable.has_access(MemoryRegionType::Device)
        );

        unittest::assert_true!(
            MemoryRegionType::ReadWriteExecutable.has_access(MemoryRegionType::ReadOnlyData)
        );
        unittest::assert_true!(
            MemoryRegionType::ReadWriteExecutable.has_access(MemoryRegionType::ReadWriteData)
        );
        unittest::assert_true!(
            MemoryRegionType::ReadWriteExecutable.has_access(MemoryRegionType::ReadOnlyExecutable)
        );
        unittest::assert_true!(
            MemoryRegionType::ReadWriteExecutable.has_access(MemoryRegionType::ReadWriteExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::ReadWriteExecutable.has_access(MemoryRegionType::Device)
        );

        unittest::assert_true!(MemoryRegionType::Device.has_access(MemoryRegionType::ReadOnlyData));
        unittest::assert_true!(
            MemoryRegionType::Device.has_access(MemoryRegionType::ReadWriteData)
        );
        unittest::assert_false!(
            MemoryRegionType::Device.has_access(MemoryRegionType::ReadOnlyExecutable)
        );
        unittest::assert_false!(
            MemoryRegionType::Device.has_access(MemoryRegionType::ReadWriteExecutable)
        );
        unittest::assert_true!(MemoryRegionType::Device.has_access(MemoryRegionType::Device));
        Ok(())
    }

    #[test]
    fn memory_region_allows_access_to_full_region() -> unittest::Result<()> {
        unittest::assert_true!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_allows_access_to_beginning_region() -> unittest::Result<()> {
        unittest::assert_true!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x1500_0000)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_allows_access_to_middle_region() -> unittest::Result<()> {
        unittest::assert_true!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1200_0000, 0x1500_0000)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_allows_access_to_ending_region() -> unittest::Result<()> {
        unittest::assert_true!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1500_0000, 0x2000_0000)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_disallows_access_region_before_start() -> unittest::Result<()> {
        unittest::assert_false!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x0fff_ffff, 0x2000_0000)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_disallows_access_region_after_end() -> unittest::Result<()> {
        unittest::assert_false!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0001)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_region_disallows_access_to_superset() -> unittest::Result<()> {
        unittest::assert_false!(
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000).has_access(
                &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x0fff_ffff, 0x2000_0001)
            )
        );

        Ok(())
    }

    #[test]
    fn memory_regions_allows_access_to_subregion_regions() -> unittest::Result<()> {
        const REGIONS: &[MemoryRegion] = &[
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000),
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x2000_0000, 0x3000_0000),
        ];

        unittest::assert_true!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000)
        ));
        unittest::assert_true!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x2000_0000, 0x3000_0000)
        ));

        Ok(())
    }

    #[test]
    fn memory_regions_disallows_access_spanning_multiple_regions() -> unittest::Result<()> {
        const REGIONS: &[MemoryRegion] = &[
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000),
            MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x2000_0000, 0x3000_0000),
        ];

        unittest::assert_false!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x3000_0000)
        ));

        Ok(())
    }

    #[test]
    fn memory_regions_allows_access_to_sub_region_type() -> unittest::Result<()> {
        const REGIONS: &[MemoryRegion] = &[
            MemoryRegion::new(
                MemoryRegionType::ReadOnlyExecutable,
                0x1000_0000,
                0x2000_0000,
            ),
            MemoryRegion::new(MemoryRegionType::ReadWriteData, 0x2000_0000, 0x3000_0000),
        ];

        unittest::assert_true!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000)
        ));
        unittest::assert_true!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x2000_0000, 0x3000_0000)
        ));

        Ok(())
    }

    #[test]
    fn memory_regions_disallows_access_to_wrong_region_type() -> unittest::Result<()> {
        const REGIONS: &[MemoryRegion] = &[
            MemoryRegion::new(
                MemoryRegionType::ReadOnlyExecutable,
                0x1000_0000,
                0x2000_0000,
            ),
            MemoryRegion::new(MemoryRegionType::ReadWriteData, 0x2000_0000, 0x3000_0000),
        ];

        unittest::assert_false!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(MemoryRegionType::ReadWriteData, 0x1000_0000, 0x2000_0000)
        ));
        unittest::assert_false!(MemoryRegion::regions_have_access(
            REGIONS,
            &MemoryRegion::new(
                MemoryRegionType::ReadOnlyExecutable,
                0x2000_0000,
                0x3000_0000
            )
        ));

        Ok(())
    }

    #[test]
    fn memory_region_disallows_empty_range() -> unittest::Result<()> {
        let region = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000);
        unittest::assert_false!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1000_0000,
            0x1000_0000,
        )));
        unittest::assert_false!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1500_0000,
            0x1500_0000,
        )));
        unittest::assert_false!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x2000_0000,
            0x2000_0000,
        )));

        // Region starting at 0 ensures `(0, 0)` reaches the end-bound check
        // rather than short-circuiting on `region.start < self.start`.
        let zero_based = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0, 0x2000_0000);
        unittest::assert_false!(zero_based.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0,
            0,
        )));
        unittest::assert_false!(zero_based.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1000_0000,
            0x1000_0000,
        )));

        Ok(())
    }

    #[test]
    fn memory_region_disallows_inverted_range() -> unittest::Result<()> {
        let region = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, 0x2000_0000);
        unittest::assert_false!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1500_0000,
            0x1400_0000,
        )));
        unittest::assert_false!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1500_0000,
            0,
        )));

        let zero_based = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0, 0x2000_0000);
        unittest::assert_false!(zero_based.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            1,
            0,
        )));

        Ok(())
    }

    #[test]
    fn memory_region_allows_zero_based_range() -> unittest::Result<()> {
        let region = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0, 0x2000_0000);
        unittest::assert_true!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0,
            1,
        )));
        unittest::assert_true!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0,
            0x2000_0000,
        )));

        Ok(())
    }

    #[test]
    fn memory_region_allows_range_up_to_usize_max() -> unittest::Result<()> {
        let region = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0x1000_0000, usize::MAX);
        unittest::assert_true!(region.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0x1000_0000,
            usize::MAX,
        )));

        let zero_based = MemoryRegion::new(MemoryRegionType::ReadOnlyData, 0, usize::MAX);
        unittest::assert_true!(zero_based.has_access(&MemoryRegion::new(
            MemoryRegionType::ReadOnlyData,
            0,
            usize::MAX,
        )));

        Ok(())
    }

    enum StubMemoryConfig {
        AllowAll,
        ExpectRange { start: usize, end: usize },
    }

    impl MemoryConfig for StubMemoryConfig {
        const KERNEL_THREAD_MEMORY_CONFIG: Self = Self::AllowAll;

        fn range_has_access(
            &self,
            _access_type: MemoryRegionType,
            start_addr: usize,
            end_addr: usize,
        ) -> bool {
            match *self {
                Self::AllowAll => true,
                Self::ExpectRange { start, end } => start_addr == start && end_addr == end,
            }
        }
    }

    #[test]
    fn memory_config_has_access_rejects_overflow() -> unittest::Result<()> {
        // `AllowAll` unconditionally permits any range passed to `range_has_access`,
        // proving `has_access` short-circuits on overflow without delegating.
        let allow_all = StubMemoryConfig::AllowAll;

        let overflowing_ptr: *const u64 = ptr::without_provenance(usize::MAX - 2);
        unittest::assert_false!(
            allow_all.has_access(MemoryRegionType::ReadWriteData, overflowing_ptr)
        );

        let min_overflow_ptr: *const u64 =
            ptr::without_provenance(usize::MAX - mem::size_of::<u64>() + 1);
        unittest::assert_false!(
            allow_all.has_access(MemoryRegionType::ReadWriteData, min_overflow_ptr)
        );

        let max_u8_ptr: *const u8 = ptr::without_provenance(usize::MAX);
        unittest::assert_false!(allow_all.has_access(MemoryRegionType::ReadWriteData, max_u8_ptr));

        // Exact upper boundary where `start + mem::size_of::<u64>() == usize::MAX`.
        let max_valid_start = usize::MAX - mem::size_of::<u64>();
        let exact_max_config = StubMemoryConfig::ExpectRange {
            start: max_valid_start,
            end: usize::MAX,
        };
        let exact_max_ptr: *const u64 = ptr::without_provenance(max_valid_start);
        unittest::assert_true!(
            exact_max_config.has_access(MemoryRegionType::ReadWriteData, exact_max_ptr)
        );

        let valid_config = StubMemoryConfig::ExpectRange {
            start: 0x1000_0000,
            end: 0x1000_0000 + mem::size_of::<u64>(),
        };
        let valid_ptr: *const u64 = ptr::without_provenance(0x1000_0000);
        unittest::assert_true!(valid_config.has_access(MemoryRegionType::ReadWriteData, valid_ptr));

        let zero_based_config = StubMemoryConfig::ExpectRange {
            start: 0,
            end: mem::size_of::<u64>(),
        };
        let zero_ptr: *const u64 = ptr::without_provenance(0);
        unittest::assert_true!(
            zero_based_config.has_access(MemoryRegionType::ReadWriteData, zero_ptr)
        );

        Ok(())
    }

    #[test]
    fn memory_config_has_access_disallows_zst() -> unittest::Result<()> {
        let allow_all = StubMemoryConfig::AllowAll;
        for addr in [0, 0x1500_0000, usize::MAX] {
            let zst_ptr: *const () = ptr::without_provenance(addr);
            unittest::assert_false!(allow_all.has_access(MemoryRegionType::ReadWriteData, zst_ptr));
        }

        Ok(())
    }
}

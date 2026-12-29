//! Minimal safe Rust wrapper over `include/arenix/arenix_c.h`.
//!
//! Link against `libarenix_core` (plus `stdc++`) using `RUSTFLAGS="-L /path/to/lib -l static=arenix_core -l dylib=stdc++"`.
//! `Region` itself is single-threaded (`!Send`, `!Sync`).

use std::marker::PhantomData;
use std::ptr::NonNull;

#[repr(C)]
pub struct ArenixRegionRaw {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GrowthPolicy {
    None = 0,
    Fixed = 1,
    Geometric2x = 2,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct Checkpoint {
    pub owner: *const core::ffi::c_void,
    pub block: *mut core::ffi::c_void,
    pub offset: usize,
    pub used_bytes: usize,
    pub alignment_padding: usize,
    pub reset_epoch: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, Default)]
pub struct Stats {
    pub initial_capacity: usize,
    pub total_capacity: usize,
    pub used_bytes: usize,
    pub remaining_bytes: usize,
    pub peak_bytes: usize,
    pub alignment_padding: usize,
    pub allocation_requests: usize,
    pub successful_allocations: usize,
    pub failed_allocations: usize,
    pub growth_events: usize,
    pub active_blocks: usize,
    pub oversized_blocks: usize,
    pub released_blocks: usize,
    pub checkpoints_created: usize,
    pub rollbacks: usize,
    pub reset_count: usize,
}

extern "C" {
    fn arenix_region_create(
        initial_capacity: usize,
        policy: GrowthPolicy,
        max_block_size: usize,
    ) -> *mut ArenixRegionRaw;
    fn arenix_region_alloc(
        region: *mut ArenixRegionRaw,
        size: usize,
        alignment: usize,
    ) -> *mut core::ffi::c_void;
    fn arenix_region_reset(region: *mut ArenixRegionRaw);
    fn arenix_region_checkpoint(region: *mut ArenixRegionRaw, out_cp: *mut Checkpoint) -> i32;
    fn arenix_region_rollback(region: *mut ArenixRegionRaw, cp: *const Checkpoint) -> i32;
    fn arenix_region_stats(region: *const ArenixRegionRaw, out_stats: *mut Stats) -> i32;
    fn arenix_region_destroy(region: *mut ArenixRegionRaw);
}

pub struct Region {
    ptr: NonNull<ArenixRegionRaw>,
    _not_send_sync: PhantomData<*mut ()>,
}

impl Region {
    pub fn new(initial_capacity: usize, policy: GrowthPolicy, max_block_size: usize) -> Option<Self> {
        // Safety: C ABI returns either a valid heap handle or NULL.
        let raw = unsafe { arenix_region_create(initial_capacity, policy, max_block_size) };
        NonNull::new(raw).map(|ptr| Self {
            ptr,
            _not_send_sync: PhantomData,
        })
    }

    pub fn alloc(&mut self, size: usize, alignment: usize) -> Option<NonNull<u8>> {
        // Safety: handle is valid and exclusive (&mut self).
        let p = unsafe { arenix_region_alloc(self.ptr.as_ptr(), size, alignment) } as *mut u8;
        NonNull::new(p)
    }

    pub fn checkpoint(&mut self) -> Option<Checkpoint> {
        let mut cp = Checkpoint {
            owner: core::ptr::null(),
            block: core::ptr::null_mut(),
            offset: 0,
            used_bytes: 0,
            alignment_padding: 0,
            reset_epoch: 0,
        };
        let ok = unsafe { arenix_region_checkpoint(self.ptr.as_ptr(), &mut cp) };
        if ok == 1 { Some(cp) } else { None }
    }

    pub fn rollback(&mut self, cp: &Checkpoint) -> bool {
        unsafe { arenix_region_rollback(self.ptr.as_ptr(), cp) == 1 }
    }

    pub fn reset(&mut self) {
        unsafe { arenix_region_reset(self.ptr.as_ptr()) };
    }

    pub fn stats(&self) -> Stats {
        let mut st = Stats::default();
        unsafe {
            let _ = arenix_region_stats(self.ptr.as_ptr(), &mut st);
        }
        st
    }
}

impl Drop for Region {
    fn drop(&mut self) {
        unsafe { arenix_region_destroy(self.ptr.as_ptr()) };
    }
}

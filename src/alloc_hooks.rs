//! Host memory hooks (`pocket_host_alloc`, `pocket_host_free`, `pocket_host_realloc`)
//! required by `libpocket_archive.a` and `bk7258_qjs_bridge.c`, plus a `#![no_std]`
//! `PsramGlobalAlloc` for Rust `alloc` on BK7258 CPU2.

use core::alloc::{GlobalAlloc, Layout};
use core::ffi::c_void;
#[cfg(feature = "bk7258")]
use core::ptr;

#[cfg(feature = "bk7258")]
use crate::ffi::{bk7258_pocket_psram_alloc, bk7258_pocket_psram_free};

#[cfg(feature = "bk7258")]
const HDR_SIZE: usize = core::mem::size_of::<usize>();

/// Allocates `size` bytes aligned to `align` (power of 2, >= pointer alignment)
/// from BK7258 PSRAM. Exported only under `bk7258` because host `libpocket_archive.a`
/// provides its own `std`-backed `pocket_host_alloc` symbols.
#[cfg(feature = "bk7258")]
#[no_mangle]
pub unsafe extern "C" fn pocket_host_alloc(size: usize, align: usize) -> *mut c_void {
    let eff_align = align.max(HDR_SIZE);
    let alloc_size = size.max(1);
    let total = match alloc_size.checked_add(eff_align + HDR_SIZE) {
        Some(v) => v,
        None => return ptr::null_mut(),
    };
    let raw = bk7258_pocket_psram_alloc(total) as usize;
    if raw == 0 {
        return ptr::null_mut();
    }
    let aligned = (raw + HDR_SIZE + eff_align - 1) & !(eff_align - 1);
    *((aligned - HDR_SIZE) as *mut usize) = raw;
    aligned as *mut c_void
}

#[cfg(feature = "bk7258")]
#[no_mangle]
pub unsafe extern "C" fn pocket_host_free(ptr: *mut c_void, size: usize, align: usize) {
    if ptr.is_null() {
        return;
    }
    let _ = (size, align);
    let raw = *((ptr as usize - HDR_SIZE) as *const usize);
    bk7258_pocket_psram_free(raw as *mut c_void);
}

#[cfg(feature = "bk7258")]
#[no_mangle]
pub unsafe extern "C" fn pocket_host_realloc(
    ptr: *mut c_void,
    old_size: usize,
    align: usize,
    new_size: usize,
) -> *mut c_void {
    if ptr.is_null() {
        return pocket_host_alloc(new_size, align);
    }
    if new_size == 0 {
        pocket_host_free(ptr, old_size, align);
        return ptr::null_mut();
    }
    let next = pocket_host_alloc(new_size, align);
    if next.is_null() {
        return ptr::null_mut();
    }
    let copy_len = old_size.min(new_size);
    ptr::copy_nonoverlapping(ptr as *const u8, next as *mut u8, copy_len);
    pocket_host_free(ptr, old_size, align);
    next
}

#[cfg(not(feature = "bk7258"))]
extern "C" {
    pub fn pocket_host_alloc(size: usize, align: usize) -> *mut c_void;
    pub fn pocket_host_free(ptr: *mut c_void, size: usize, align: usize);
    pub fn pocket_host_realloc(
        ptr: *mut c_void,
        old_size: usize,
        align: usize,
        new_size: usize,
    ) -> *mut c_void;
}

/// Optional `#[global_allocator]` for `#![no_std]` BK7258 CPU2 Rust apps
/// backed by CPU2's PSRAM heap.
pub struct PsramGlobalAlloc;

unsafe impl GlobalAlloc for PsramGlobalAlloc {
    unsafe fn alloc(&self, layout: Layout) -> *mut u8 {
        pocket_host_alloc(layout.size(), layout.align()) as *mut u8
    }

    unsafe fn dealloc(&self, ptr: *mut u8, layout: Layout) {
        pocket_host_free(ptr as *mut c_void, layout.size(), layout.align());
    }

    unsafe fn realloc(&self, ptr: *mut u8, layout: Layout, new_size: usize) -> *mut u8 {
        pocket_host_realloc(ptr as *mut c_void, layout.size(), layout.align(), new_size) as *mut u8
    }
}

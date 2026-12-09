//! Zero-copy `&'static [u8]` `.pkb` package source implementing `pocket_package_source_v1`.

use core::ffi::c_void;
use core::ptr;

use crate::ffi::{
    pocket_package_source_v1, POCKET_STATUS_INVALID, POCKET_STATUS_OK, POCKET_STATUS_UNSUPPORTED,
};

#[repr(C)]
pub struct StaticPackage {
    data: &'static [u8],
}

impl StaticPackage {
    pub const fn new(data: &'static [u8]) -> Self {
        Self { data }
    }

    pub const fn len(&self) -> usize {
        self.data.len()
    }

    pub const fn is_empty(&self) -> bool {
        self.data.is_empty()
    }

    pub fn vtable() -> &'static pocket_package_source_v1 {
        &STATIC_PKG_VTABLE
    }
}

unsafe extern "C" fn pkg_length(ctx: *mut c_void, out_len: *mut usize) -> i32 {
    if ctx.is_null() || out_len.is_null() {
        return POCKET_STATUS_INVALID;
    }
    let pkg = &*(ctx as *const StaticPackage);
    *out_len = pkg.data.len();
    POCKET_STATUS_OK
}

unsafe extern "C" fn pkg_all(
    ctx: *mut c_void,
    out_data: *mut *const u8,
    out_len: *mut usize,
) -> i32 {
    if ctx.is_null() || out_data.is_null() || out_len.is_null() {
        return POCKET_STATUS_INVALID;
    }
    let pkg = &*(ctx as *const StaticPackage);
    *out_data = pkg.data.as_ptr();
    *out_len = pkg.data.len();
    POCKET_STATUS_OK
}

unsafe extern "C" fn pkg_range(
    ctx: *mut c_void,
    offset: usize,
    length: usize,
    out_buf: *mut u8,
) -> i32 {
    if ctx.is_null() || out_buf.is_null() {
        return POCKET_STATUS_INVALID;
    }
    let pkg = &*(ctx as *const StaticPackage);
    let end = match offset.checked_add(length) {
        Some(v) if v <= pkg.data.len() => v,
        _ => return POCKET_STATUS_INVALID,
    };
    ptr::copy_nonoverlapping(pkg.data.as_ptr().add(offset), out_buf, end - offset);
    POCKET_STATUS_OK
}

unsafe extern "C" fn pkg_take(
    _ctx: *mut c_void,
    _out_data: *mut *const u8,
    _out_len: *mut usize,
) -> i32 {
    POCKET_STATUS_UNSUPPORTED
}

static STATIC_PKG_VTABLE: pocket_package_source_v1 = pocket_package_source_v1 {
    struct_size: core::mem::size_of::<pocket_package_source_v1>(),
    length: Some(pkg_length),
    all: Some(pkg_all),
    range: Some(pkg_range),
    take: Some(pkg_take),
    sections: ptr::null(),
};

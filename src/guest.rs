//! Safe Rust wrapper around QuickJS-NG + `pocket-guest-quickjs` with typed
//! `JsObject` property builder (no raw `JSValue` ABI coupling).

extern crate alloc;

use alloc::boxed::Box;
use core::ffi::{c_char, c_void, CStr};

use crate::ffi::{
    bk_qjs_guest_create, bk_qjs_guest_destroy, bk_qjs_guest_error, bk_qjs_guest_heap_used,
    bk_qjs_guest_interrupt, bk_qjs_guest_t, bk_qjs_guest_vtable, bk_qjs_obj_set_bool,
    bk_qjs_obj_set_f64, bk_qjs_obj_set_i32, bk_qjs_obj_set_str, bk_qjs_obj_set_u32, bk_qjs_obj_t,
    pocket_guest_v1,
};

/// Safe builder for populating a JS object returned to PocketJS guest code.
pub struct JsObject {
    raw: *mut bk_qjs_obj_t,
}

impl JsObject {
    pub fn u32(&mut self, key: &CStr, v: u32) -> &mut Self {
        unsafe { bk_qjs_obj_set_u32(self.raw, key.as_ptr(), v) };
        self
    }

    pub fn i32(&mut self, key: &CStr, v: i32) -> &mut Self {
        unsafe { bk_qjs_obj_set_i32(self.raw, key.as_ptr(), v) };
        self
    }

    pub fn f64(&mut self, key: &CStr, v: f64) -> &mut Self {
        unsafe { bk_qjs_obj_set_f64(self.raw, key.as_ptr(), v) };
        self
    }

    pub fn bool(&mut self, key: &CStr, v: bool) -> &mut Self {
        unsafe { bk_qjs_obj_set_bool(self.raw, key.as_ptr(), if v { 1 } else { 0 }) };
        self
    }

    pub fn cstr(&mut self, key: &CStr, v: &CStr) -> &mut Self {
        unsafe { bk_qjs_obj_set_str(self.raw, key.as_ptr(), v.as_ptr()) };
        self
    }

    /// Writes a Rust `&str` (truncated to 127 bytes on stack to avoid heap alloc).
    pub fn str(&mut self, key: &CStr, v: &str) -> &mut Self {
        let mut buf = [0u8; 128];
        let bytes = v.as_bytes();
        let n = bytes.len().min(buf.len() - 1);
        buf[..n].copy_from_slice(&bytes[..n]);
        buf[n] = 0;
        unsafe { bk_qjs_obj_set_str(self.raw, key.as_ptr(), buf.as_ptr() as *const c_char) };
        self
    }

    /// Writes a NUL-terminated C byte array (e.g. fixed-size `[u8; 36]` from SHM).
    pub fn c_bytes(&mut self, key: &CStr, bytes: &[u8]) -> &mut Self {
        let len = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
        if let Ok(s) = core::str::from_utf8(&bytes[..len]) {
            self.str(key, s)
        } else {
            self.str(key, "")
        }
    }
}

struct CallbackBox {
    cb: Box<dyn FnMut(&mut JsObject)>,
}

unsafe extern "C" fn bridge_trampoline(user: *mut c_void, obj: *mut bk_qjs_obj_t) {
    if user.is_null() || obj.is_null() {
        return;
    }
    let holder = &mut *(user as *mut CallbackBox);
    let mut js_obj = JsObject { raw: obj };
    (holder.cb)(&mut js_obj);
}

/// QuickJS-NG guest instance with a registered `globalThis.<ns>.<fn>()` bridge.
pub struct QuickJsGuest {
    raw: *mut bk_qjs_guest_t,
    cb_box: *mut CallbackBox,
}

impl QuickJsGuest {
    pub fn new<F>(
        heap_limit: usize,
        stack_limit: usize,
        ns_name: &CStr,
        fn_name: &CStr,
        callback: F,
    ) -> Option<Self>
    where
        F: FnMut(&mut JsObject) + 'static,
    {
        let cb_box = Box::into_raw(Box::new(CallbackBox {
            cb: Box::new(callback),
        }));
        let raw = unsafe {
            bk_qjs_guest_create(
                heap_limit,
                stack_limit,
                ns_name.as_ptr(),
                fn_name.as_ptr(),
                Some(bridge_trampoline),
                cb_box as *mut c_void,
            )
        };
        if raw.is_null() {
            unsafe {
                let _ = Box::from_raw(cb_box);
            }
            return None;
        }
        Some(Self { raw, cb_box })
    }

    pub fn vtable(&self) -> *const pocket_guest_v1 {
        unsafe { bk_qjs_guest_vtable() }
    }

    pub fn raw_ptr(&self) -> *mut bk_qjs_guest_t {
        self.raw
    }

    pub fn heap_used(&self) -> usize {
        unsafe { bk_qjs_guest_heap_used(self.raw) }
    }

    pub fn error_str(&self) -> &str {
        unsafe {
            let p = bk_qjs_guest_error(self.raw);
            if p.is_null() {
                ""
            } else {
                CStr::from_ptr(p).to_str().unwrap_or("")
            }
        }
    }

    pub fn interrupt(&self) {
        unsafe { bk_qjs_guest_interrupt(self.raw) }
    }
}

impl Drop for QuickJsGuest {
    fn drop(&mut self) {
        if !self.raw.is_null() {
            unsafe { bk_qjs_guest_destroy(self.raw) };
            self.raw = core::ptr::null_mut();
        }
        if !self.cb_box.is_null() {
            unsafe {
                let _ = Box::from_raw(self.cb_box);
            }
            self.cb_box = core::ptr::null_mut();
        }
    }
}

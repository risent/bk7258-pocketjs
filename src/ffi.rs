//! Raw C ABI bindings to PocketJS (`pocket_drivers.h` / `pocket_runtime.h`)
//! and the platform-independent `bk7258_qjs_bridge.c` wrapper.
#![allow(non_camel_case_types, dead_code)]

use core::ffi::{c_char, c_int, c_void};

pub const POCKET_STATUS_OK: i32 = 0;
pub const POCKET_STATUS_UNSUPPORTED: i32 = -1;
pub const POCKET_STATUS_INVALID: i32 = -2;
pub const POCKET_STATUS_FAILED: i32 = -3;

pub const POCKET_PIXEL_FORMAT_RGB565: u32 = 0;
pub const POCKET_DISPLAY_ROLE_PRIMARY: u32 = 0;
pub const POCKET_TARGET_CPU_VISIBLE: u32 = 0;
pub const POCKET_DISPLAY_DOUBLE_BUFFERED: u32 = 1;
pub const POCKET_DISPLAY_PARTIAL_REFRESH: u32 = 2;
pub const POCKET_DISPLAY_FRAME_STORAGE: u32 = 4;
pub const POCKET_RENDERER_SOFTWARE: u32 = 0;

#[repr(C)]
pub struct pocket_runtime {
    _private: [u8; 0],
}

#[repr(C)]
pub struct pocket_guest_v1 {
    _private: [u8; 0],
}

#[repr(C)]
pub struct bk_qjs_guest_t {
    _private: [u8; 0],
}

#[repr(C)]
pub struct bk_qjs_obj_t {
    _private: [u8; 0],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct pocket_rect {
    pub struct_size: usize,
    pub x: u32,
    pub y: u32,
    pub width: u32,
    pub height: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct pocket_buffer_identity {
    pub struct_size: usize,
    pub buffer: u64,
    pub generation: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct pocket_surface {
    pub struct_size: usize,
    pub pixels: *mut u8,
    pub byte_length: usize,
    pub region: *const pocket_rect,
    pub stride_bytes: usize,
    pub pixel_format: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct pocket_target {
    pub struct_size: usize,
    pub kind: u32,
    pub region: *const pocket_rect,
    pub pixel_format: u32,
    pub surface: *mut pocket_surface,
    pub device_handle: u64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct pocket_display_descriptor {
    pub struct_size: usize,
    pub role: u32,
    pub width: u32,
    pub height: u32,
    pub pixel_format: u32,
    pub stride_bytes: usize,
    pub target_kind: u32,
    pub flags: u32,
    pub refresh_width: u32,
    pub refresh_height: u32,
    pub window_x_alignment: u32,
    pub window_y_alignment: u32,
    pub vsync_source: u32,
}

pub type pocket_display_descriptor_fn =
    Option<unsafe extern "C" fn(*mut c_void, *mut pocket_display_descriptor) -> i32>;
pub type pocket_display_acquire_fn =
    Option<unsafe extern "C" fn(*mut c_void, *const pocket_rect, *mut pocket_target) -> i32>;
pub type pocket_display_flush_fn =
    Option<unsafe extern "C" fn(*mut c_void, *const pocket_rect, usize, *mut u64) -> i32>;
pub type pocket_display_wait_fn = Option<unsafe extern "C" fn(*mut c_void, u64) -> i32>;
pub type pocket_display_frame_identity_fn =
    Option<unsafe extern "C" fn(*mut c_void, *mut pocket_buffer_identity) -> i32>;

#[repr(C)]
pub struct pocket_display_output_v1 {
    pub struct_size: usize,
    pub descriptor: pocket_display_descriptor_fn,
    pub acquire: pocket_display_acquire_fn,
    pub flush: pocket_display_flush_fn,
    pub wait: pocket_display_wait_fn,
    pub vsync: *const c_void,
    pub frame_identity: pocket_display_frame_identity_fn,
    pub move_pixels: *const c_void,
    pub host_damage: *const c_void,
}

unsafe impl Sync for pocket_display_output_v1 {}

pub type pocket_package_length_fn = Option<unsafe extern "C" fn(*mut c_void, *mut usize) -> i32>;
pub type pocket_package_all_fn =
    Option<unsafe extern "C" fn(*mut c_void, *mut *const u8, *mut usize) -> i32>;
pub type pocket_package_range_fn =
    Option<unsafe extern "C" fn(*mut c_void, usize, usize, *mut u8) -> i32>;
pub type pocket_package_take_fn =
    Option<unsafe extern "C" fn(*mut c_void, *mut *const u8, *mut usize) -> i32>;

#[repr(C)]
pub struct pocket_package_source_v1 {
    pub struct_size: usize,
    pub length: pocket_package_length_fn,
    pub all: pocket_package_all_fn,
    pub range: pocket_package_range_fn,
    pub take: pocket_package_take_fn,
    pub sections: *const c_void,
}

unsafe impl Sync for pocket_package_source_v1 {}

#[repr(C)]
pub struct pocket_profile_display {
    pub struct_size: usize,
    pub physical: [u32; 2],
    pub logical: *const u32,
    pub logical_count: usize,
    pub raster_density: u32,
}

#[repr(C)]
pub struct pocket_profile_range {
    pub struct_size: usize,
    pub min: [u32; 2],
    pub max: [u32; 2],
}

#[repr(C)]
pub struct pocket_profile_facts {
    pub struct_size: usize,
    pub id: *const u8,
    pub id_length: usize,
    pub tick_hz: u32,
    pub input_classes: u32,
    pub display: *const pocket_profile_display,
    pub auxiliary: *const pocket_profile_display,
    pub dynamic_viewport: *const pocket_profile_range,
    pub cadences: *const u32,
    pub cadence_count: usize,
    pub capabilities: *const u8,
    pub capabilities_length: usize,
    pub presentations: *const u8,
    pub presentations_length: usize,
    pub animation: *const u8,
    pub animation_length: usize,
}

#[repr(C)]
pub struct pocket_runtime_config {
    pub struct_size: usize,
    pub profile_hash: [u8; 32],
    pub host_abi: u32,
    pub tick_hz: u32,
    pub heap_limit: usize,
    pub frame_buffer_budget: usize,
    pub profile: *const pocket_profile_facts,
}

pub type bk_qjs_read_cb_t = Option<unsafe extern "C" fn(*mut c_void, *mut bk_qjs_obj_t)>;

extern "C" {
    pub fn pocket_runtime_create(config: *const pocket_runtime_config) -> *mut pocket_runtime;
    pub fn pocket_runtime_destroy(runtime: *mut pocket_runtime);
    pub fn pocket_runtime_set_package_source(
        runtime: *mut pocket_runtime,
        source: *const pocket_package_source_v1,
        context: *mut c_void,
    ) -> i32;
    pub fn pocket_runtime_set_guest(
        runtime: *mut pocket_runtime,
        guest: *const pocket_guest_v1,
        context: *mut c_void,
    ) -> i32;
    pub fn pocket_runtime_add_display(
        runtime: *mut pocket_runtime,
        display: *const pocket_display_output_v1,
        context: *mut c_void,
        renderer: u32,
    ) -> i32;
    pub fn pocket_runtime_boot(runtime: *mut pocket_runtime) -> i32;
    pub fn pocket_runtime_tick(runtime: *mut pocket_runtime) -> i32;

    pub fn bk_qjs_guest_create(
        heap_limit: usize,
        stack_limit: usize,
        ns_name: *const c_char,
        fn_name: *const c_char,
        cb: bk_qjs_read_cb_t,
        user: *mut c_void,
    ) -> *mut bk_qjs_guest_t;
    pub fn bk_qjs_guest_vtable() -> *const pocket_guest_v1;
    pub fn bk_qjs_guest_error(g: *const bk_qjs_guest_t) -> *const c_char;
    pub fn bk_qjs_guest_heap_used(g: *const bk_qjs_guest_t) -> usize;
    pub fn bk_qjs_guest_interrupt(g: *mut bk_qjs_guest_t);
    pub fn bk_qjs_guest_destroy(g: *mut bk_qjs_guest_t);

    pub fn bk_qjs_obj_set_u32(o: *mut bk_qjs_obj_t, key: *const c_char, v: u32);
    pub fn bk_qjs_obj_set_i32(o: *mut bk_qjs_obj_t, key: *const c_char, v: i32);
    pub fn bk_qjs_obj_set_f64(o: *mut bk_qjs_obj_t, key: *const c_char, v: f64);
    pub fn bk_qjs_obj_set_bool(o: *mut bk_qjs_obj_t, key: *const c_char, v: c_int);
    pub fn bk_qjs_obj_set_str(o: *mut bk_qjs_obj_t, key: *const c_char, s: *const c_char);
}

#[cfg(feature = "bk7258")]
extern "C" {
    pub fn bk7258_pocket_psram_alloc(size: usize) -> *mut c_void;
    pub fn bk7258_pocket_psram_free(ptr: *mut c_void);
    pub fn bk7258_pocket_dcache_flush(addr: *mut c_void, size: usize);
    pub fn bk7258_pocket_time_ms() -> u32;
    pub fn bk7258_pocket_delay_ms(ms: u32);
    pub fn bk7258_pocket_lcd_present(
        width: u32,
        height: u32,
        fb_addr: *mut c_void,
        fb_bytes: usize,
    ) -> i32;
    pub fn bk7258_pocket_sram_total() -> u32;
    pub fn bk7258_pocket_sram_free() -> u32;
    pub fn bk7258_pocket_sram_min_free() -> u32;
    pub fn bk7258_pocket_psram_total_bytes() -> u32;
    pub fn bk7258_pocket_psram_free_bytes() -> u32;
    pub fn bk7258_pocket_psram_min_free_bytes() -> u32;
    pub fn bk7258_pocket_task_count() -> u32;
    pub fn bk7258_pocket_spawn_thread(
        name: *const c_char,
        prio: u8,
        stack_bytes: u32,
        entry: Option<unsafe extern "C" fn(*mut c_void)>,
        arg: *mut c_void,
        use_psram_stack: c_int,
    ) -> i32;
}

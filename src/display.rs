//! Double-buffered RGB565 `pocket_display_output_v1` adapter with pluggable
//! `PanelSink` (BK7258 CPU2 direct ST7701SN or host in-memory simulator) and
//! synchronized `OverlayHandle` for concurrent front-buffer video compositing.

extern crate alloc;

use alloc::boxed::Box;
use alloc::sync::Arc;
use alloc::vec;
use alloc::vec::Vec;
use core::cell::UnsafeCell;
use core::ffi::c_void;
use core::ptr;
use core::sync::atomic::{AtomicBool, AtomicUsize, Ordering};

use crate::ffi::{
    pocket_buffer_identity, pocket_display_descriptor, pocket_display_output_v1, pocket_rect,
    pocket_surface, pocket_target, POCKET_DISPLAY_DOUBLE_BUFFERED, POCKET_DISPLAY_FRAME_STORAGE,
    POCKET_DISPLAY_PARTIAL_REFRESH, POCKET_DISPLAY_ROLE_PRIMARY, POCKET_PIXEL_FORMAT_RGB565,
    POCKET_STATUS_FAILED, POCKET_STATUS_INVALID, POCKET_STATUS_OK, POCKET_TARGET_CPU_VISIBLE,
};
use crate::overlay::VideoOverlay;

/// Platform sink that presents a completed RGB565 framebuffer.
pub trait PanelSink {
    fn present(&mut self, width: u32, height: u32, fb_rgb565: &[u16]) -> Result<(), i32>;
}

/// BK7258 CPU2 direct ST7701SN RGB565 panel sink (via `bk7258_pocket_bsp.c`).
#[cfg(feature = "bk7258")]
pub struct Bk7258DirectSink;

#[cfg(feature = "bk7258")]
impl PanelSink for Bk7258DirectSink {
    fn present(&mut self, width: u32, height: u32, fb_rgb565: &[u16]) -> Result<(), i32> {
        let rc = unsafe {
            crate::ffi::bk7258_pocket_lcd_present(
                width,
                height,
                fb_rgb565.as_ptr() as *mut c_void,
                fb_rgb565.len() * 2,
            )
        };
        if rc == 0 {
            Ok(())
        } else {
            Err(rc)
        }
    }
}

/// In-memory host simulator sink (for `cargo test` and headless visual verification).
pub struct MemorySink {
    pub flushes: u32,
    pub last_frame: Vec<u16>,
    pub width: u32,
    pub height: u32,
}

impl MemorySink {
    pub fn new() -> Self {
        Self {
            flushes: 0,
            last_frame: Vec::new(),
            width: 0,
            height: 0,
        }
    }

    pub fn non_zero_pixels(&self) -> usize {
        self.last_frame.iter().filter(|&&px| px != 0).count()
    }

    pub fn fnv1a_32(&self) -> u32 {
        let mut h: u32 = 0x811C_9DC5;
        for &px in &self.last_frame {
            h ^= (px & 0xFF) as u32;
            h = h.wrapping_mul(0x0100_0193);
            h ^= (px >> 8) as u32;
            h = h.wrapping_mul(0x0100_0193);
        }
        h
    }
}

impl Default for MemorySink {
    fn default() -> Self {
        Self::new()
    }
}

impl PanelSink for MemorySink {
    fn present(&mut self, width: u32, height: u32, fb_rgb565: &[u16]) -> Result<(), i32> {
        self.flushes += 1;
        self.width = width;
        self.height = height;
        self.last_frame.clear();
        self.last_frame.extend_from_slice(fb_rgb565);
        Ok(())
    }
}

/// Shared double-framebuffer storage synchronized between the PocketJS render
/// thread (`Rgb565Display`) and an optional background overlay thread
/// (`OverlayHandle`).
///
/// Invariant:
/// - `fb[active_idx]` is exclusively owned by PocketJS rendering (`acquire..flush`).
/// - `fb[active_idx ^ 1]` is the displayed front buffer; `OverlayHandle` only
///   writes to `fb[active_idx ^ 1]` while holding `swap_lock`.
/// - `flush()` acquires `swap_lock` before compositing into `fb[active_idx]`,
///   presenting it, and flipping `active_idx`. Thus the front buffer index never
///   changes while an overlay blit is in progress, and no `&mut Rgb565Display`
///   aliasing occurs.
struct SharedFramebuffers {
    width: u32,
    height: u32,
    fb: [UnsafeCell<Box<[u16]>>; 2],
    active_idx: AtomicUsize,
    started: AtomicBool,
    swap_lock: AtomicBool,
    overlay: Option<VideoOverlay>,
}

// Safety: access to `fb` slots is partitioned by `active_idx` and serialized on
// transitions via `swap_lock`.
unsafe impl Sync for SharedFramebuffers {}
unsafe impl Send for SharedFramebuffers {}

impl SharedFramebuffers {
    fn try_lock(&self) -> bool {
        self.swap_lock
            .compare_exchange(false, true, Ordering::Acquire, Ordering::Relaxed)
            .is_ok()
    }

    fn lock_spin(&self) {
        while !self.try_lock() {
            core::hint::spin_loop();
        }
    }

    fn unlock(&self) {
        self.swap_lock.store(false, Ordering::Release);
    }

    unsafe fn fb_ptr(&self, idx: usize) -> *mut u16 {
        (*self.fb[idx].get()).as_mut_ptr()
    }

    unsafe fn fb_slice(&self, idx: usize) -> &[u16] {
        &*self.fb[idx].get()
    }
}

/// Thread-safe handle for refreshing the video overlay directly into the
/// currently displayed front buffer without borrowing `Rgb565Display`.
#[derive(Clone)]
pub struct OverlayHandle {
    shared: Arc<SharedFramebuffers>,
}

impl OverlayHandle {
    /// Blits the latest overlay frame into the front buffer (`active_idx ^ 1`).
    /// Returns `false` if the display has not started yet, no overlay is
    /// configured, a buffer swap is currently in progress, or no new frame arrived.
    pub fn refresh_front(&self) -> bool {
        if !self.shared.started.load(Ordering::Acquire) {
            return false;
        }
        let Some(ref ov) = self.shared.overlay else {
            return false;
        };
        if !self.shared.try_lock() {
            return false;
        }
        let front_idx = self.shared.active_idx.load(Ordering::Acquire) ^ 1;
        let blitted = unsafe {
            ov.blit_into_raw(
                self.shared.fb_ptr(front_idx),
                self.shared.width,
                self.shared.height,
                false,
            )
        };
        self.shared.unlock();
        blitted
    }
}

/// Double-buffered RGB565 display backing `pocket_display_output_v1`.
pub struct Rgb565Display<S: PanelSink> {
    width: u32,
    height: u32,
    stride_bytes: usize,
    fb_bytes: usize,
    shared: Arc<SharedFramebuffers>,
    next_token: u64,
    pending_token: u64,
    acquired: bool,
    pending: bool,
    region: pocket_rect,
    surface: pocket_surface,
    sink: S,
}

impl<S: PanelSink> Rgb565Display<S> {
    pub fn new(width: u32, height: u32, sink: S) -> Box<Self> {
        Self::new_with_overlay(width, height, sink, None)
    }

    pub fn new_with_overlay(
        width: u32,
        height: u32,
        sink: S,
        overlay: Option<VideoOverlay>,
    ) -> Box<Self> {
        let pixels = (width as usize) * (height as usize);
        let stride_bytes = (width as usize) * 2;
        let fb_bytes = stride_bytes * (height as usize);
        let fb0 = UnsafeCell::new(vec![0u16; pixels].into_boxed_slice());
        let fb1 = UnsafeCell::new(vec![0u16; pixels].into_boxed_slice());
        let shared = Arc::new(SharedFramebuffers {
            width,
            height,
            fb: [fb0, fb1],
            active_idx: AtomicUsize::new(0),
            started: AtomicBool::new(false),
            swap_lock: AtomicBool::new(false),
            overlay,
        });
        Box::new(Self {
            width,
            height,
            stride_bytes,
            fb_bytes,
            shared,
            next_token: 0,
            pending_token: 0,
            acquired: false,
            pending: false,
            region: pocket_rect {
                struct_size: core::mem::size_of::<pocket_rect>(),
                x: 0,
                y: 0,
                width: 0,
                height: 0,
            },
            surface: pocket_surface {
                struct_size: core::mem::size_of::<pocket_surface>(),
                pixels: ptr::null_mut(),
                byte_length: 0,
                region: ptr::null(),
                stride_bytes,
                pixel_format: POCKET_PIXEL_FORMAT_RGB565,
            },
            sink,
        })
    }

    /// Returns a synchronized `OverlayHandle` that can be moved to a dedicated
    /// background task to refresh the front buffer at high frame rates.
    pub fn overlay_handle(&self) -> OverlayHandle {
        OverlayHandle {
            shared: Arc::clone(&self.shared),
        }
    }

    pub fn budget_bytes(&self) -> usize {
        self.fb_bytes * 2
    }

    pub fn sink(&self) -> &S {
        &self.sink
    }

    pub fn vtable() -> &'static pocket_display_output_v1 {
        &DisplayVtable::<S>::VTABLE
    }
}

struct DisplayVtable<S: PanelSink>(core::marker::PhantomData<S>);

impl<S: PanelSink> DisplayVtable<S> {
    const VTABLE: pocket_display_output_v1 = pocket_display_output_v1 {
        struct_size: core::mem::size_of::<pocket_display_output_v1>(),
        descriptor: Some(Self::descriptor),
        acquire: Some(Self::acquire),
        flush: Some(Self::flush),
        wait: Some(Self::wait),
        vsync: ptr::null(),
        frame_identity: Some(Self::identity),
        move_pixels: ptr::null(),
        host_damage: ptr::null(),
    };

    unsafe extern "C" fn descriptor(ctx: *mut c_void, out: *mut pocket_display_descriptor) -> i32 {
        if ctx.is_null() || out.is_null() {
            return POCKET_STATUS_INVALID;
        }
        let d = &*(ctx as *const Rgb565Display<S>);
        if (*out).struct_size < core::mem::size_of::<pocket_display_descriptor>() {
            return POCKET_STATUS_INVALID;
        }
        *out = pocket_display_descriptor {
            struct_size: core::mem::size_of::<pocket_display_descriptor>(),
            role: POCKET_DISPLAY_ROLE_PRIMARY,
            width: d.width,
            height: d.height,
            pixel_format: POCKET_PIXEL_FORMAT_RGB565,
            stride_bytes: d.stride_bytes,
            target_kind: POCKET_TARGET_CPU_VISIBLE,
            flags: POCKET_DISPLAY_FRAME_STORAGE
                | POCKET_DISPLAY_DOUBLE_BUFFERED
                | POCKET_DISPLAY_PARTIAL_REFRESH,
            refresh_width: d.width,
            refresh_height: 1,
            window_x_alignment: d.width,
            window_y_alignment: 1,
            vsync_source: 0,
        };
        POCKET_STATUS_OK
    }

    unsafe extern "C" fn acquire(
        ctx: *mut c_void,
        region: *const pocket_rect,
        out: *mut pocket_target,
    ) -> i32 {
        if ctx.is_null() || region.is_null() || out.is_null() {
            return POCKET_STATUS_INVALID;
        }
        let d = &mut *(ctx as *mut Rgb565Display<S>);
        let r = *region;
        if r.width == 0 || r.height == 0 || r.x + r.width > d.width || r.y + r.height > d.height {
            return POCKET_STATUS_INVALID;
        }
        if d.pending {
            return POCKET_STATUS_FAILED;
        }
        let idx = d.shared.active_idx.load(Ordering::Acquire);
        let byte_off = (r.y as usize) * d.stride_bytes + (r.x as usize) * 2;
        let base_ptr = d.shared.fb_ptr(idx) as *mut u8;
        d.region = r;
        d.acquired = true;
        d.surface = pocket_surface {
            struct_size: core::mem::size_of::<pocket_surface>(),
            pixels: base_ptr.add(byte_off),
            byte_length: d.fb_bytes - byte_off,
            region: &d.region as *const pocket_rect,
            stride_bytes: d.stride_bytes,
            pixel_format: POCKET_PIXEL_FORMAT_RGB565,
        };
        *out = pocket_target {
            struct_size: core::mem::size_of::<pocket_target>(),
            kind: POCKET_TARGET_CPU_VISIBLE,
            region: &d.region as *const pocket_rect,
            pixel_format: POCKET_PIXEL_FORMAT_RGB565,
            surface: &mut d.surface as *mut pocket_surface,
            device_handle: 0,
        };
        POCKET_STATUS_OK
    }

    unsafe extern "C" fn flush(
        ctx: *mut c_void,
        regions: *const pocket_rect,
        count: usize,
        token: *mut u64,
    ) -> i32 {
        if ctx.is_null() || regions.is_null() || count == 0 || token.is_null() {
            return POCKET_STATUS_INVALID;
        }
        let d = &mut *(ctx as *mut Rgb565Display<S>);
        if !d.acquired || d.pending {
            return POCKET_STATUS_INVALID;
        }
        d.acquired = false;

        // Serialize buffer swap with any concurrent OverlayHandle::refresh_front().
        d.shared.lock_spin();
        let idx = d.shared.active_idx.load(Ordering::Acquire);
        if let Some(ref ov) = d.shared.overlay {
            ov.blit_into_raw(d.shared.fb_ptr(idx), d.width, d.height, true);
        }
        let res = d.sink.present(d.width, d.height, d.shared.fb_slice(idx));
        if res.is_ok() {
            d.shared.started.store(true, Ordering::Release);
            d.shared.active_idx.store(idx ^ 1, Ordering::Release);
        }
        d.shared.unlock();

        if res.is_err() {
            return POCKET_STATUS_FAILED;
        }
        d.next_token += 1;
        d.pending_token = d.next_token;
        d.pending = true;
        *token = d.pending_token;
        POCKET_STATUS_OK
    }

    unsafe extern "C" fn wait(ctx: *mut c_void, token: u64) -> i32 {
        if ctx.is_null() {
            return POCKET_STATUS_INVALID;
        }
        let d = &mut *(ctx as *mut Rgb565Display<S>);
        if !d.pending || token != d.pending_token {
            return POCKET_STATUS_INVALID;
        }
        d.pending = false;
        POCKET_STATUS_OK
    }

    unsafe extern "C" fn identity(ctx: *mut c_void, out: *mut pocket_buffer_identity) -> i32 {
        if ctx.is_null() || out.is_null() {
            return POCKET_STATUS_INVALID;
        }
        let d = &*(ctx as *const Rgb565Display<S>);
        *out = pocket_buffer_identity {
            struct_size: core::mem::size_of::<pocket_buffer_identity>(),
            buffer: (d.shared.active_idx.load(Ordering::Acquire) + 1) as u64,
            generation: 1,
        };
        POCKET_STATUS_OK
    }
}

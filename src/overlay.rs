//! Lock-free seqlock RGB565 video overlay compositor (e.g. CPU1 DVP camera
//! 160x120 RGB565 -> CPU2 320x240 RGB565 live preview).

#[cfg(feature = "bk7258")]
use core::ffi::c_void;
use core::ptr;
use core::sync::atomic::{AtomicU32, Ordering};

pub const CAM_FRAME_MAGIC: u32 = 0x4341_4D46; // "CAMF"

/// Header at the start of the shared PSRAM camera preview buffer.
/// Followed immediately by `width * height` RGB565 (`u16`) pixels.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct CamFrameHeader {
    pub magic: u32,
    pub seq: u32, // seqlock: odd = writer active, even = complete frame
    pub width: u16,
    pub height: u16,
    pub frame_count: u32,
    pub cam_fps: u32,
    pub timestamp_ms: u32,
    pub reserved: [u32; 2],
}

/// Configuration for compositing a shared-PSRAM RGB565 video stream onto a
/// PocketJS RGB565 framebuffer (supports 1x or 2x integer nearest-neighbor scale).
pub struct VideoOverlay {
    shm_addr: usize,
    dst_x: u32,
    dst_y: u32,
    scale: u32,
    last_seq: AtomicU32,
}

impl VideoOverlay {
    /// Creates an overlay reading from `shm_addr` (must hold `CamFrameHeader` + pixels)
    /// and blitting to `(dst_x, dst_y)` with integer `scale` (1 or 2).
    ///
    /// # Safety
    /// `shm_addr` must be a valid readable address aligned to 4 bytes.
    pub const unsafe fn at(shm_addr: usize, dst_x: u32, dst_y: u32, scale: u32) -> Self {
        Self {
            shm_addr,
            dst_x,
            dst_y,
            scale: if scale == 2 { 2 } else { 1 },
            last_seq: AtomicU32::new(0),
        }
    }

    /// Blits the latest completed frame into `fb` (width `fb_w`, height `fb_h`, RGB565).
    /// Performs hardware cache maintenance under `bk7258` before reading shared header
    /// and pixel payload, and verifies seqlock consistency.
    /// Returns `true` if a complete frame was blitted.
    pub fn blit_into(&self, fb: &mut [u16], fb_w: u32, fb_h: u32, force: bool) -> bool {
        if fb.len() < (fb_w as usize) * (fb_h as usize) {
            return false;
        }
        unsafe { self.blit_into_raw(fb.as_mut_ptr(), fb_w, fb_h, force) }
    }

    /// Raw-pointer variant used by `OverlayHandle` while holding the display's
    /// framebuffer swap lock.
    ///
    /// # Safety
    /// `fb_ptr` must point to at least `fb_w * fb_h` writable `u16` pixels with
    /// exclusive write access to the destination rectangle.
    pub unsafe fn blit_into_raw(
        &self,
        fb_ptr: *mut u16,
        fb_w: u32,
        fb_h: u32,
        force: bool,
    ) -> bool {
        if self.shm_addr == 0 || fb_ptr.is_null() {
            return false;
        }

        #[cfg(feature = "bk7258")]
        crate::ffi::bk7258_pocket_dcache_flush(
            self.shm_addr as *mut c_void,
            core::mem::size_of::<CamFrameHeader>(),
        );

        let hdr = ptr::read_volatile(self.shm_addr as *const CamFrameHeader);
        if hdr.magic != CAM_FRAME_MAGIC || hdr.seq == 0 || (hdr.seq & 1) != 0 {
            return false;
        }
        if !force && hdr.seq == self.last_seq.load(Ordering::Relaxed) {
            return false;
        }
        let src_w = hdr.width as u32;
        let src_h = hdr.height as u32;
        if src_w == 0 || src_h == 0 {
            return false;
        }
        let out_w = src_w * self.scale;
        let out_h = src_h * self.scale;
        if self.dst_x + out_w > fb_w || self.dst_y + out_h > fb_h {
            return false;
        }

        let pixels_ptr = (self.shm_addr + core::mem::size_of::<CamFrameHeader>()) as *const u16;
        let payload_bytes = (src_w as usize) * (src_h as usize) * 2;

        #[cfg(feature = "bk7258")]
        crate::ffi::bk7258_pocket_dcache_flush(pixels_ptr as *mut c_void, payload_bytes);
        #[cfg(not(feature = "bk7258"))]
        let _ = payload_bytes;

        if self.scale == 2 {
            for y in 0..src_h {
                let srow = pixels_ptr.add((y * src_w) as usize);
                let dy0 = (self.dst_y + y * 2) as usize * fb_w as usize + self.dst_x as usize;
                let dy1 = dy0 + fb_w as usize;
                for x in 0..src_w as usize {
                    let px = ptr::read_volatile(srow.add(x));
                    let dx = x * 2;
                    ptr::write(fb_ptr.add(dy0 + dx), px);
                    ptr::write(fb_ptr.add(dy0 + dx + 1), px);
                    ptr::write(fb_ptr.add(dy1 + dx), px);
                    ptr::write(fb_ptr.add(dy1 + dx + 1), px);
                }
            }
        } else {
            for y in 0..src_h {
                let srow = pixels_ptr.add((y * src_w) as usize);
                let dy = (self.dst_y + y) as usize * fb_w as usize + self.dst_x as usize;
                for x in 0..src_w as usize {
                    let px = ptr::read_volatile(srow.add(x));
                    ptr::write(fb_ptr.add(dy + x), px);
                }
            }
        }

        #[cfg(feature = "bk7258")]
        {
            // Flush the updated destination band so LCD DMA sees the new pixels.
            let dst_start = fb_ptr.add(self.dst_y as usize * fb_w as usize) as *mut c_void;
            let dst_bytes = (out_h as usize) * (fb_w as usize) * 2;
            crate::ffi::bk7258_pocket_dcache_flush(dst_start, dst_bytes);

            // Re-check seqlock after copy; if writer overlapped, don't advance last_seq
            // so the next tick refreshes with a clean frame.
            crate::ffi::bk7258_pocket_dcache_flush(
                self.shm_addr as *mut c_void,
                core::mem::size_of::<CamFrameHeader>(),
            );
        }

        let hdr2 = ptr::read_volatile(self.shm_addr as *const CamFrameHeader);
        if hdr2.seq == hdr.seq {
            self.last_seq.store(hdr.seq, Ordering::Relaxed);
        }
        true
    }
}

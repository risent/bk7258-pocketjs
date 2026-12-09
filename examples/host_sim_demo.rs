//! Minimal host-simulator example that exercises `ShmSlot`, `VideoOverlay`,
//! and `Rgb565Display<MemorySink>` without requiring external C trees or hardware.
//!
//! Run with:
//! ```bash
//! cargo run --example host_sim_demo
//! ```

use bk7258_pocketjs::{
    CamFrameHeader, MemorySink, Rgb565Display, ShmSlot, VideoOverlay, CAM_FRAME_MAGIC,
};

#[repr(C)]
#[derive(Clone, Copy, Debug)]
struct TelemetrySnapshot {
    magic: u32,
    seq: u32,
    cpu0_sram_free: u32,
    wifi_rssi: i32,
}

#[repr(C)]
struct FakeCameraBuffer {
    hdr: CamFrameHeader,
    pixels: [u16; 160 * 120],
}

fn main() {
    // 1. Cross-core shared memory slot simulation
    let mut shm_backing = TelemetrySnapshot {
        magic: 0,
        seq: 0,
        cpu0_sram_free: 0,
        wifi_rssi: 0,
    };
    let slot = unsafe { ShmSlot::<TelemetrySnapshot>::at(&mut shm_backing as *mut _ as usize) };
    slot.write(&TelemetrySnapshot {
        magic: 0x5359_534D,
        seq: 1,
        cpu0_sram_free: 128 * 1024,
        wifi_rssi: -42,
    });
    let snap = slot.read();
    println!(
        "SHM snapshot: seq={}, cpu0_sram_free={} B, rssi={} dBm",
        snap.seq, snap.cpu0_sram_free, snap.wifi_rssi
    );

    // 2. Lock-free seqlock RGB565 video overlay (160x120 -> 320x240 @ 2x)
    let mut cam = Box::new(FakeCameraBuffer {
        hdr: CamFrameHeader {
            magic: CAM_FRAME_MAGIC,
            seq: 2, // even = frame committed
            width: 160,
            height: 120,
            frame_count: 1,
            cam_fps: 15,
            timestamp_ms: 1000,
            reserved: [0; 2],
        },
        pixels: [0u16; 160 * 120],
    });
    for y in 0..120 {
        for x in 0..160 {
            let r5 = ((x * 31) / 159) as u16;
            let g6 = ((y * 63) / 119) as u16;
            let b5 = 16u16;
            cam.pixels[y * 160 + x] = (r5 << 11) | (g6 << 5) | b5;
        }
    }

    let mut fb = vec![0u16; 480 * 854];
    let overlay =
        unsafe { VideoOverlay::at(&mut *cam as *mut FakeCameraBuffer as usize, 24, 96, 2) };
    let updated = overlay.blit_into(&mut fb, 480, 854, false);
    let non_zero = fb.iter().filter(|&&px| px != 0).count();

    // 3. Double-buffered display + synchronized OverlayHandle
    let display = Rgb565Display::new_with_overlay(480, 854, MemorySink::new(), Some(overlay));
    let _overlay_handle = display.overlay_handle();

    println!(
        "Overlay blitted={} | non-zero pixels={} (expected 320x240 = {})",
        updated,
        non_zero,
        320 * 240
    );
    assert!(updated);
    assert_eq!(non_zero, 320 * 240);
}

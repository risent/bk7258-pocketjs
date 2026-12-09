//! Host-simulator integration tests for `bk7258-pocketjs`:
//! 1. `ShmSlot<T>` typed roundtrip
//! 2. `VideoOverlay` 2x RGB565 seqlock compositing (160x120 -> 320x240)
//! 3. `OverlayHandle` synchronized front-buffer refresh
//! 4. (Optional, `--features bundle-quickjs` + `POCKETJS_TEST_PKB`) Full PocketJS +
//!    QuickJS-NG + SolidJS 480x854 RGB565 boot & 10-frame render.

use bk7258_pocketjs::{
    CamFrameHeader, MemorySink, Rgb565Display, ShmSlot, VideoOverlay, CAM_FRAME_MAGIC,
};

#[test]
fn shm_slot_roundtrip() {
    #[repr(C)]
    #[derive(Clone, Copy, PartialEq, Debug)]
    struct Sample {
        magic: u32,
        seq: u32,
        rssi: i32,
    }
    let mut backing = Sample {
        magic: 0,
        seq: 0,
        rssi: 0,
    };
    let slot = unsafe { ShmSlot::<Sample>::at(&mut backing as *mut Sample as usize) };
    let expected = Sample {
        magic: 0x5359_534D,
        seq: 42,
        rssi: -37,
    };
    slot.write(&expected);
    assert_eq!(slot.read(), expected);
}

#[test]
fn video_overlay_2x_blit() {
    #[repr(C)]
    struct FakeCam {
        hdr: CamFrameHeader,
        pixels: [u16; 160 * 120],
    }
    let mut cam = Box::new(FakeCam {
        hdr: CamFrameHeader {
            magic: CAM_FRAME_MAGIC,
            seq: 2, // even = ready
            width: 160,
            height: 120,
            frame_count: 1,
            cam_fps: 25,
            timestamp_ms: 1000,
            reserved: [0; 2],
        },
        pixels: [0xF800u16; 160 * 120], // pure red RGB565
    });
    let mut fb = vec![0u16; 480 * 854];
    let ov = unsafe { VideoOverlay::at(&mut *cam as *mut FakeCam as usize, 24, 96, 2) };
    assert!(ov.blit_into(&mut fb, 480, 854, false));
    // Second call with same seq and force=false should skip
    assert!(!ov.blit_into(&mut fb, 480, 854, false));
    // Check corners of 320x240 rect at (24, 96)
    assert_eq!(fb[96 * 480 + 24], 0xF800);
    assert_eq!(fb[(96 + 239) * 480 + (24 + 319)], 0xF800);
    assert_eq!(fb[95 * 480 + 24], 0x0000);
}

#[test]
fn overlay_handle_front_refresh_tracks_started_state() {
    #[repr(C)]
    struct FakeCam {
        hdr: CamFrameHeader,
        pixels: [u16; 160 * 120],
    }
    let mut cam = Box::new(FakeCam {
        hdr: CamFrameHeader {
            magic: CAM_FRAME_MAGIC,
            seq: 2,
            width: 160,
            height: 120,
            frame_count: 1,
            cam_fps: 15,
            timestamp_ms: 500,
            reserved: [0; 2],
        },
        pixels: [0x07E0u16; 160 * 120], // pure green RGB565
    });

    let ov = unsafe { VideoOverlay::at(&mut *cam as *mut FakeCam as usize, 24, 96, 2) };
    let display = Rgb565Display::new_with_overlay(480, 854, MemorySink::new(), Some(ov));

    let handle = display.overlay_handle();
    // Before first PocketJS flush, display is not started, so refresh_front() is a safe no-op.
    assert!(!handle.refresh_front());
    assert_eq!(display.sink().flushes, 0);
}

#[cfg(feature = "bundle-quickjs")]
#[test]
fn host_sim_full_pocketjs_render() {
    use bk7258_pocketjs::{PocketRunner, ProfileSpec, QuickJsGuest, StaticPackage};

    let Ok(pkb_path) = std::env::var("POCKETJS_TEST_PKB") else {
        // Skip unless POCKETJS_TEST_PKB points to a compiled .pkb bundle.
        return;
    };
    let bytes = std::fs::read(&pkb_path).expect("failed to read POCKETJS_TEST_PKB");
    let leaked: &'static [u8] = Box::leak(bytes.into_boxed_slice());

    let profile = ProfileSpec {
        id: "bk7258-st7701sn",
        host_abi: 12,
        profile_hash: [
            45, 248, 15, 102, 255, 208, 216, 90, 106, 60, 228, 83, 173, 145, 29, 132, 83, 249, 254,
            53, 213, 224, 175, 49, 232, 232, 138, 223, 110, 23, 245, 67,
        ],
        width: 480,
        height: 854,
        tick_hz: 30,
        cadences: &[30, 15, 10],
        capabilities: "text.glyphs.baked\0",
        presentations: "native\0",
        animation: "repaint",
    };

    let mut tick_counter = 0u32;
    let guest = QuickJsGuest::new(
        8 * 1024 * 1024,
        1024 * 1024,
        c"__bk7258App",
        c"read",
        move |obj| {
            tick_counter += 1;
            obj.u32(c"uptimeMs", tick_counter * 100)
                .u32(c"frameCount", tick_counter)
                .str(c"boardName", "BK7258 Host Sim");
        },
    )
    .expect("QuickJsGuest::new");

    let display = Rgb565Display::new(480, 854, MemorySink::new());
    let mut runner = PocketRunner::boot(
        profile,
        StaticPackage::new(leaked),
        display,
        guest,
        3 * 1024 * 1024,
    )
    .expect("PocketRunner::boot");

    for _ in 0..10 {
        runner.tick().expect("runner.tick");
    }

    let sink = runner.display().sink();
    assert!(
        sink.flushes >= 10,
        "expected >=10 flushes, got {}",
        sink.flushes
    );
    assert!(sink.non_zero_pixels() > 0, "framebuffer looks blank");
    assert_ne!(sink.fnv1a_32(), 0);
}

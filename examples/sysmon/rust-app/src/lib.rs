//! BK7258 CPU2 System Monitor + Live Camera Preview built on the reusable
//! `bk7258-pocketjs` `#![no_std]` Rust crate.
//!
//! Exports `sysmon_cpu2_start()` for AVDK CPU2's `main()`.

#![no_std]

extern crate alloc;

use alloc::boxed::Box;
use core::ffi::c_void;
use core::panic::PanicInfo;
use core::sync::atomic::{AtomicU32, Ordering};

use bk7258_pocketjs::ffi::{
    bk7258_pocket_delay_ms, bk7258_pocket_psram_free_bytes, bk7258_pocket_psram_min_free_bytes,
    bk7258_pocket_psram_total_bytes, bk7258_pocket_spawn_thread, bk7258_pocket_sram_free,
    bk7258_pocket_sram_min_free, bk7258_pocket_sram_total, bk7258_pocket_task_count,
    bk7258_pocket_time_ms,
};
use bk7258_pocketjs::{
    Bk7258DirectSink, OverlayHandle, PocketRunner, ProfileSpec, PsramGlobalAlloc, QuickJsGuest,
    Rgb565Display, ShmSlot, StaticPackage, VideoOverlay,
};

#[global_allocator]
static ALLOC: PsramGlobalAlloc = PsramGlobalAlloc;

#[panic_handler]
fn panic(_info: &PanicInfo) -> ! {
    loop {
        unsafe { bk7258_pocket_delay_ms(1000) };
    }
}

const SYSMON_IPC_MAGIC: u32 = 0x5359_534D; // "SYSM"
const SYSMON_CPU2_MAGIC: u32 = 0x4350_5532; // "CPU2"
const SHM_CPU0_ADDR: usize = 0x606F_F000;
const SHM_CPU2_ADDR: usize = 0x606F_F200;
const SHM_CAM_ADDR: usize = 0x606E_0000;

const HEAP_LIMIT_BYTES: usize = 2048 * 1024;
const QJS_STACK_BYTES: usize = 64 * 1024;
const TASK_STACK_BYTES: u32 = 96 * 1024;

static SYSMON_PKB: &[u8] = include_bytes!("../../.build/tricore/sysmon.pkb");

const PROFILE: ProfileSpec = ProfileSpec {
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

/// Must match `bk7258_sysmon_cpu0_stats_t` in `sysmon_ipc.h`.
#[repr(C)]
#[derive(Clone, Copy)]
struct Cpu0Stats {
    magic: u32,
    msg_type: u32,
    seq: u32,
    uptime_ms: u32,
    cpu0_sram_total: u32,
    cpu0_sram_free: u32,
    cpu0_sram_min_free: u32,
    psram_total_bytes: u32,
    psram_free_bytes: u32,
    psram_min_free_bytes: u32,
    cpu0_tasks: u32,
    wifi_connected: u8,
    wifi_rssi: i8,
    wifi_channel: u8,
    reserved: u8,
    wifi_ssid: [u8; 36],
    ip_addr: [u8; 20],
    mqtt_connected: u8,
    mqtt_tls: u8,
    mqtt_inflight: u8,
    ble_adv: u8,
    ble_locked: u8,
    rec_active: u8,
    cam_up: u8,
    cam_state: i8,
    mqtt_pub_sent: u32,
    mqtt_fail: u32,
    rtmp_connected: u8,
    motion_active: u8,
    cam_fps: u16,
    cam_frames: u32,
    rtmp_sent_frames: u32,
    rtmp_sent_bytes: u32,
    rtmp_kbps: u32,
    rtmp_lost_bytes: u32,
    rtmp_ring_used: u32,
    motion_episodes: u32,
    motion_frames: u32,
}

/// Must match `bk7258_sysmon_cpu2_status_t` in `sysmon_ipc.h`.
#[repr(C)]
#[derive(Clone, Copy)]
struct Cpu2Status {
    magic: u32,
    stage: u32,
    heartbeat: u32,
    frame_count: u32,
    fps: u32,
    render_us: u32,
    sram_free_bytes: u32,
    psram_free_bytes: u32,
    last_err: i32,
    err_msg: [u8; 80],
}

static S_HB: AtomicU32 = AtomicU32::new(0);
static S_FPS: AtomicU32 = AtomicU32::new(0);
static S_RENDER_US: AtomicU32 = AtomicU32::new(0);
static S_FRAMES: AtomicU32 = AtomicU32::new(0);
static S_QJS_HEAP: AtomicU32 = AtomicU32::new(0);

fn write_status(stage: u32, err: i32, msg: &str) {
    let slot = unsafe { ShmSlot::<Cpu2Status>::at(SHM_CPU2_ADDR) };
    let mut err_buf = [0u8; 80];
    let bytes = msg.as_bytes();
    let n = bytes.len().min(err_buf.len() - 1);
    err_buf[..n].copy_from_slice(&bytes[..n]);
    let st = Cpu2Status {
        magic: SYSMON_CPU2_MAGIC,
        stage,
        heartbeat: S_HB.fetch_add(1, Ordering::Relaxed) + 1,
        frame_count: S_FRAMES.load(Ordering::Relaxed),
        fps: S_FPS.load(Ordering::Relaxed),
        render_us: S_RENDER_US.load(Ordering::Relaxed),
        sram_free_bytes: unsafe { bk7258_pocket_sram_free() },
        psram_free_bytes: unsafe { bk7258_pocket_psram_free_bytes() },
        last_err: err,
        err_msg: err_buf,
    };
    slot.write(&st);
}

unsafe extern "C" fn cam_overlay_task(arg: *mut c_void) {
    let handle = Box::from_raw(arg as *mut OverlayHandle);
    loop {
        handle.refresh_front();
        bk7258_pocket_delay_ms(100);
    }
}

unsafe extern "C" fn pocketjs_main_task(_arg: *mut c_void) {
    write_status(2, 0, "");

    let overlay = VideoOverlay::at(SHM_CAM_ADDR, 24, 96, 2);
    let display = Rgb565Display::new_with_overlay(480, 854, Bk7258DirectSink, Some(overlay));
    let overlay_handle = display.overlay_handle();
    write_status(3, 0, "");

    let guest = match QuickJsGuest::new(
        HEAP_LIMIT_BYTES,
        QJS_STACK_BYTES,
        c"__bk7258Sysmon",
        c"read",
        |obj| {
            let c0_slot = ShmSlot::<Cpu0Stats>::at(SHM_CPU0_ADDR);
            let c0 = c0_slot.read();
            let valid = c0.magic == SYSMON_IPC_MAGIC;

            obj.u32(
                c"uptimeMs",
                if valid && c0.uptime_ms != 0 {
                    c0.uptime_ms
                } else {
                    bk7258_pocket_time_ms()
                },
            )
            .u32(c"cpu0SramTotal", if valid { c0.cpu0_sram_total } else { 0 })
            .u32(c"cpu0SramFree", if valid { c0.cpu0_sram_free } else { 0 })
            .u32(c"cpu0SramMinFree", if valid { c0.cpu0_sram_min_free } else { 0 })
            .u32(c"cpu1SramTotal", bk7258_pocket_sram_total())
            .u32(c"cpu1SramFree", bk7258_pocket_sram_free())
            .u32(c"cpu1SramMinFree", bk7258_pocket_sram_min_free())
            .u32(c"psramTotal", bk7258_pocket_psram_total_bytes())
            .u32(c"psramFree", bk7258_pocket_psram_free_bytes())
            .u32(c"psramMinFree", bk7258_pocket_psram_min_free_bytes())
            .u32(c"cpu0PsramTotal", if valid { c0.psram_total_bytes } else { 0 })
            .u32(c"cpu0PsramFree", if valid { c0.psram_free_bytes } else { 0 })
            .u32(c"cpu0Tasks", if valid { c0.cpu0_tasks } else { 0 })
            .u32(c"cpu1Tasks", bk7258_pocket_task_count())
            .bool(c"wifiConnected", valid && c0.wifi_connected != 0)
            .i32(c"wifiRssi", if valid { c0.wifi_rssi as i32 } else { -127 })
            .u32(c"wifiChannel", if valid { c0.wifi_channel as u32 } else { 0 })
            .c_bytes(c"wifiSsid", if valid { &c0.wifi_ssid } else { b"DISCONNECTED\0" })
            .c_bytes(c"ipAddr", if valid { &c0.ip_addr } else { b"0.0.0.0\0" })
            .u32(c"fps", S_FPS.load(Ordering::Relaxed))
            .u32(c"renderUs", S_RENDER_US.load(Ordering::Relaxed))
            .u32(c"frameCount", S_FRAMES.load(Ordering::Relaxed))
            .u32(c"qjsHeapUsed", S_QJS_HEAP.load(Ordering::Relaxed))
            .u32(c"ipcSeq", if valid { c0.seq } else { 0 })
            .str(c"boardName", "BK7258 CPU2 (Rust Crate)")
            .bool(c"mqttConnected", valid && c0.mqtt_connected != 0)
            .bool(c"mqttTls", valid && c0.mqtt_tls != 0)
            .u32(c"mqttInflight", if valid { c0.mqtt_inflight as u32 } else { 0 })
            .u32(c"mqttPubSent", if valid { c0.mqtt_pub_sent } else { 0 })
            .u32(c"mqttFail", if valid { c0.mqtt_fail } else { 0 })
            .bool(c"bleAdv", valid && c0.ble_adv != 0)
            .bool(c"bleLocked", valid && c0.ble_locked != 0)
            .bool(c"recActive", valid && c0.rec_active != 0)
            .bool(c"camUp", valid && c0.cam_up != 0)
            .i32(c"camState", if valid { c0.cam_state as i32 } else { 0 })
            .u32(c"camFps", if valid { c0.cam_fps as u32 } else { 0 })
            .u32(c"camFrames", if valid { c0.cam_frames } else { 0 })
            .bool(c"rtmpConnected", valid && c0.rtmp_connected != 0)
            .u32(c"rtmpSentFrames", if valid { c0.rtmp_sent_frames } else { 0 })
            .u32(c"rtmpSentBytes", if valid { c0.rtmp_sent_bytes } else { 0 })
            .u32(c"rtmpKbps", if valid { c0.rtmp_kbps } else { 0 })
            .u32(c"rtmpLostBytes", if valid { c0.rtmp_lost_bytes } else { 0 })
            .u32(c"rtmpRingUsed", if valid { c0.rtmp_ring_used } else { 0 })
            .bool(c"motionActive", valid && c0.motion_active != 0)
            .u32(c"motionEpisodes", if valid { c0.motion_episodes } else { 0 })
            .u32(c"motionFrames", if valid { c0.motion_frames } else { 0 });
        },
    ) {
        Some(g) => g,
        None => {
            write_status(3, -11, "QuickJsGuest::new failed");
            return;
        }
    };

    let mut runner = match PocketRunner::boot(
        PROFILE,
        StaticPackage::new(SYSMON_PKB),
        display,
        guest,
        HEAP_LIMIT_BYTES,
    ) {
        Ok(r) => r,
        Err((code, msg)) => {
            write_status(3, code, &msg);
            return;
        }
    };
    write_status(4, 0, "booted");

    // Spawn 10 Hz camera overlay thread using a synchronized OverlayHandle
    // (owns an Arc to the double-framebuffer storage; no aliasing with Rgb565Display).
    let handle_ptr = Box::into_raw(Box::new(overlay_handle)) as *mut c_void;
    if bk7258_pocket_spawn_thread(
        c"cam_blit".as_ptr(),
        5,
        2048,
        Some(cam_overlay_task),
        handle_ptr,
        0,
    ) != 0
    {
        let _ = Box::from_raw(handle_ptr as *mut OverlayHandle);
    }

    let tick_ms = runner.tick_ms();
    let mut fps_window_start = bk7258_pocket_time_ms();
    let mut fps_window_frames: u32 = 0;

    loop {
        let t0 = bk7258_pocket_time_ms();
        match runner.tick() {
            Ok(()) => {
                let t1 = bk7258_pocket_time_ms();
                let used_ms = t1.saturating_sub(t0);
                S_RENDER_US.store(used_ms * 1000, Ordering::Relaxed);
                S_FRAMES.fetch_add(1, Ordering::Relaxed);
                S_QJS_HEAP.store(runner.guest().heap_used() as u32, Ordering::Relaxed);
                fps_window_frames += 1;

                let elapsed = t1.wrapping_sub(fps_window_start);
                if elapsed >= 1000 {
                    S_FPS.store((fps_window_frames * 1000) / elapsed, Ordering::Relaxed);
                    fps_window_frames = 0;
                    fps_window_start = t1;
                }
                write_status(5, 0, "rust-crate");

                let sleep_ms = if tick_ms > used_ms { tick_ms - used_ms } else { 10 };
                bk7258_pocket_delay_ms(sleep_ms);
            }
            Err(code) => {
                write_status(5, code, runner.guest().error_str());
                bk7258_pocket_delay_ms(1000);
            }
        }
    }
}

#[no_mangle]
pub extern "C" fn sysmon_cpu2_start() {
    write_status(1, 0, "init");
    let rc = unsafe {
        bk7258_pocket_spawn_thread(
            c"pocketjs".as_ptr(),
            4,
            TASK_STACK_BYTES,
            Some(pocketjs_main_task),
            core::ptr::null_mut(),
            1, // PSRAM task stack
        )
    };
    if rc != 0 {
        write_status(1, rc, "spawn pocketjs failed");
    }
}

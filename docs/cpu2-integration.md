# BK7258 CPU2 Integration Guide

This guide documents the hardware bring-up requirements for running `bk7258-pocketjs` on **BK7258 CPU2** alongside existing **CPU0** and **CPU1** firmware in Beken AVDK.

## 1. Tri-Core Physical SRAM Partitioning

BK7258 has **640 KB** of physical SRAM (`0x28000000`–`0x2809FFFF`). When enabling CPU2, ensure the three cores fit strictly inside 640 KB without overlapping or exceeding `0x280A0000` (which triggers a BusFault):

| Core | Base Address | Size | Notes |
| --- | --- | --- | --- |
| CPU0 | `0x28000000` | `0x60000` (384 KB) | Wi-Fi, BLE, MQTT, audio, networking |
| CPU1 | `0x28060000` | `0x30000` (192 KB) | Camera DVP, H.264 encoder, media |
| CPU2 | `0x28090000` | `0x10000` (64 KB) | `bk7258-pocketjs` stack & RTOS kernel (heap/FB in PSRAM) |

## 2. CPU0 LCD Power & Clock Prerequisites

On BK7258, PM/LDO domain voting from CPU2 is a no-op. Before booting CPU2, CPU0 must vote the LCD power domain, display clock, and LCD LDO GPIO ON (without needing to overclock CPU0 to 480 MHz):

```c
bk_pm_module_vote_power_ctrl(PM_POWER_SUB_MODULE_NAME_VIDP_LCD, PM_POWER_MODULE_STATE_ON);
bk_pm_clock_ctrl(PM_CLK_ID_DISP, PM_CLK_CTRL_PWR_UP);
gpio_dev_unmap(LCD_LDO_CTRL_GPIO);
bk_gpio_enable_output(LCD_LDO_CTRL_GPIO);
bk_gpio_set_output_high(LCD_LDO_CTRL_GPIO);
```

## 3. Minimal `#![no_std]` CPU2 Staticlib App

Create a `staticlib` crate that depends on `bk7258-pocketjs` with `default-features = false, features = ["bk7258"]`:

```rust
#![no_std]
extern crate alloc;

use alloc::boxed::Box;
use bk7258_pocketjs::{
    Bk7258DirectSink, OverlayHandle, PocketRunner, ProfileSpec, PsramGlobalAlloc, QuickJsGuest,
    Rgb565Display, StaticPackage, VideoOverlay,
};

#[global_allocator]
static ALLOC: PsramGlobalAlloc = PsramGlobalAlloc;

static APP_PKB: &[u8] = include_bytes!("path/to/app.pkb");

#[no_mangle]
pub extern "C" fn my_cpu2_pocketjs_main() {
    // Optional: attach a lock-free RGB565 camera overlay in shared PSRAM
    let overlay = unsafe { VideoOverlay::at(0x606E_0000, 24, 96, 2) };
    let display = Rgb565Display::new_with_overlay(480, 854, Bk7258DirectSink::new(), Some(overlay));
    let _overlay_handle: OverlayHandle = display.overlay_handle();

    let guest = QuickJsGuest::new(
        6 * 1024 * 1024,
        128 * 1024,
        c"__myApp",
        c"read",
        |obj| {
            obj.u32(c"status", 1).str(c"board", "BK7258 CPU2");
        },
    )
    .expect("QuickJsGuest::new");

    let profile = ProfileSpec {
        id: "bk7258-st7701sn",
        host_abi: 12,
        profile_hash: [0; 32], // replace with hash from `pocket host export`
        width: 480,
        height: 854,
        tick_hz: 30,
        cadences: &[30, 15, 10],
        capabilities: "text.glyphs.baked\0",
        presentations: "native\0",
        animation: "repaint",
    };

    let mut runner = PocketRunner::boot(
        profile,
        StaticPackage::new(APP_PKB),
        display,
        guest,
        2 * 1024 * 1024,
    )
    .expect("PocketRunner::boot");

    loop {
        let _ = runner.tick();
    }
}
```

## 4. Linking with Beken AVDK (CPU2)

Link the following into your CPU2 AVDK application target:
- Your Rust staticlib (`libmy_cpu2_app.a`) built for `thumbv8m.main-none-eabihf`
- `libpocket_archive.a` (from PocketJS built for `thumbv8m.main-none-eabihf`)
- `bsp/bk7258_pocket_bsp.c` and `bsp/bk7258_qjs_shims.c` from this crate
- AVDK `bk_peripheral` (for `&lcd_device_st7701sn`)

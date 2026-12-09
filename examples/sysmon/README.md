# BK7258 Tri-Core System Monitor (`examples/sysmon/`)

A complete end-to-end tri-core example built on [`bk7258-pocketjs`](../../README.md) (SolidJS + `#![no_std]` Rust software rasterizer + QuickJS-NG v0.14.0), rendering a live **480×854 RGB565** system telemetry dashboard with a **2× scaled live camera preview overlay** on a BK7258 **ST7701SN** display (no LVGL).

## Tri-Core Architecture

```
CPU0 (AP / Wi-Fi / CLI)         CPU1 (Media / Camera)          CPU2 (Rust + PocketJS + LCD)
┌───────────────────────────┐   ┌──────────────────────────┐   ┌──────────────────────────────────┐
│ sysmon_cpu0_hook.c        │   │ sysmon_cpu1_cam_tap.c    │   │ rust-app/ (bk7258-pocketjs)      │
│ - SRAM / PSRAM / Tasks    │   │ - 160x120 YUV422 tap     │   │ - PocketRuntime + QuickJS-NG     │
│ - Wi-Fi SSID / RSSI / IP  │   │ - writes shared PSRAM    │   │ - 2x RGB565 camera overlay       │
│ - writes SHM @ 0x606FF000 │──▶│   camera ring slot       │──▶│ - ST7701SN 480x854 double buffer │
│ - CLI: `sysmon`           │   └──────────────────────────┘   └──────────────────────────────────┘
└───────────────────────────┘
```

## Directory Layout

- `ui/` — PocketJS SolidJS dashboard (`app.tsx`, `main.tsx`, `pocket.host.json`, `pocket.host.config.ts`)
- `rust-app/` — CPU2 `#![no_std]` Rust staticlib (`libsysmon_cpu2_rs.a`) depending on the root `bk7258-pocketjs` crate
- `firmware/` — Minimal cross-core C shims & tri-core partition/Kconfig overlays:
  - `include/sysmon_ipc.h` — Shared PSRAM telemetry & camera frame ABI
  - `src/sysmon_cpu0_hook.c` — CPU0 telemetry collector & CPU2 boot hook
  - `src/sysmon_cpu1_cam_tap.c` — CPU1 camera frame tap into shared PSRAM
  - `config/tricore/` — BK7258 tri-core partition table & `bk7258_cp2` Kconfig
- `scripts/` — `build-tricore-media-transfer.sh` (stages into an isolated `$SDK/projects/media/media_transfer_sysmon_cpu2` build) and `pkb_to_header.py`

## Usage

### 1. Host Simulation (no hardware required)

From the repository root:

```bash
cargo run --example host_sim_demo
cargo test
```

### 2. Build Tri-Core Firmware for BK7258

```bash
SDK=/path/to/bk_avdk \
POCKETJS_DIR=/path/to/pocketjs \
QUICKJS_DIR=/path/to/quickjs-ng \
  ./examples/sysmon/scripts/build-tricore-media-transfer.sh --build --pack
```

Output firmware image: `/tmp/avdk-media_transfer_sysmon_cpu2-board.bin`.
Once booted, run `sysmon` on the UART console to inspect CPU0 telemetry snapshots and CPU2 render FPS/status.

# `bk7258-pocketjs`

[![CI](https://github.com/risent/bk7258-pocketjs/actions/workflows/ci.yml/badge.svg)](https://github.com/risent/bk7258-pocketjs/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

[中文文档 (Chinese)](README_zh.md) | [BK7258 CPU2 Integration Guide](docs/cpu2-integration.md)

A reusable `#![no_std]` Rust runtime and BSP crate for running **PocketJS** (SolidJS + QuickJS-NG + `#![no_std]` software RGB565 rasterizer) on the **Beken BK7258** tri-core ARM Cortex-M33 SoC (specifically isolated on **CPU2**) as well as on macOS/Linux host simulators (`cargo test`).

## Highlights

- **Zero-interference CPU2 isolation**: Runs QuickJS-NG, the PocketJS software rasterizer, and ST7701SN RGB565 LCD refresh entirely on **CPU2** (using PSRAM for heap and double framebuffers), leaving **CPU0** (Wi-Fi/MQTT/BLE/audio/networking) and **CPU1** (camera/H.264/media) untouched.
- **Double-buffered RGB565 display + live video overlay**: `Rgb565Display<S: PanelSink>` with dirty-rect blitting, `Bk7258DirectSink` (direct ST7701SN DMA flush on CPU2), `MemorySink` (host simulator), and a thread-safe `OverlayHandle` for lock-free seqlock RGB565 video compositing (1× / 2× scaling) from a dedicated high-FPS task.
- **Typed cross-core shared memory**: `ShmSlot<T: Copy>` wraps fixed PSRAM addresses with explicit D-cache maintenance on Cortex-M33 so CPU0/CPU1/CPU2 exchange telemetry structs safely.
- **ABI-isolated QuickJS-NG bridge**: `QuickJsGuest` + fluent `JsObject` builder hide 32-bit/64-bit `JSValue` layout differences and automatically configure `JS_SetGCThreshold` to keep PSRAM usage flat over long runs.
- **Host simulator out of the box**: Run unit tests, video overlay checks, and full 480×854 PocketJS rendering on macOS/Linux without flashing hardware.

## Architecture

```text
┌─────────────────────────────────────────────────────────────────────────┐
│                         Beken BK7258 (3x Cortex-M33)                    │
├───────────────────────┬───────────────────────┬─────────────────────────┤
│         CPU0          │         CPU1          │          CPU2           │
│  Wi-Fi / BLE / Net    │  Camera / H.264       │  bk7258-pocketjs        │
│  LCD PM/LDO power-on  │  DVP -> RGB565 SHM    │  ├─ QuickJS-NG (PSRAM)  │
│  Telemetry -> SHM     │                       │  ├─ PocketJS Rasterizer │
│                       │                       │  ├─ VideoOverlay (2x)   │
│                       │                       │  └─ ST7701SN 480x854    │
└───────────────────────┴───────────────────────┴─────────────────────────┘
```

## Crate Modules

| Module | Description |
| --- | --- |
| `alloc_hooks` | `PsramGlobalAlloc` + `pocket_host_alloc/free/realloc` routing PocketJS, QuickJS-NG, and framebuffers to CPU2 PSRAM. |
| `package` | `StaticPackage::new(&'static [u8])` zero-copy `.pkb` bundle loader. |
| `display` | `Rgb565Display<S: PanelSink>`, `OverlayHandle`, `Bk7258DirectSink` (`bk7258`), and `MemorySink` (`host-sim`). |
| `overlay` | `VideoOverlay` lock-free seqlock RGB565 compositor with Cortex-M33 D-cache maintenance and 1×/2× scaling. |
| `shm` | `ShmSlot<T: Copy>` generic cross-core shared PSRAM channel with D-cache flush. |
| `guest` | `QuickJsGuest` + type-safe `JsObject` property builder (compiled via `build.rs` when `POCKETJS_DIR` & `QUICKJS_DIR` are set). |
| `runtime` | `PocketRunner::boot(...)` end-to-end runtime lifecycle, tick loop, and FPS / render-latency metrics. |
| `bsp/` | Minimal Beken AVDK C shims (`bk7258_pocket_bsp.c`, `bk7258_qjs_bridge.c`, `bk7258_qjs_compat.h`, `bk7258_qjs_shims.c`). |

## Quick Start

### 1. Host Simulator (No Hardware Required)

```bash
# Run pure-Rust unit & integration tests (ShmSlot, VideoOverlay, OverlayHandle)
cargo test

# Run the standalone host example
cargo run --example host_sim_demo
```

To run the full end-to-end 480×854 QuickJS-NG + PocketJS render test on host, provide paths to your local PocketJS checkout (with `libpocket_archive.a` built), QuickJS-NG v0.14.0, and a compiled `.pkb` bundle:

```bash
export POCKETJS_DIR=/path/to/pocketjs
export QUICKJS_DIR=/path/to/quickjs-ng
export POCKETJS_TEST_PKB=/path/to/app.pkb

cargo test --features bundle-quickjs
```

### 2. Cross-Compile for BK7258 CPU2 (`#![no_std]`)

```bash
rustup target add thumbv8m.main-none-eabihf

# API/type check without external C trees
cargo check --no-default-features --features bk7258 --target thumbv8m.main-none-eabihf

# Full release build with QuickJS-NG + pocket-guest-quickjs bundled
export POCKETJS_DIR=/path/to/pocketjs
export QUICKJS_DIR=/path/to/quickjs-ng
CC_thumbv8m_main_none_eabihf=arm-none-eabi-gcc \
AR_thumbv8m_main_none_eabihf=arm-none-eabi-ar \
cargo build --release --no-default-features --features bk7258 --target thumbv8m.main-none-eabihf
```

See [docs/cpu2-integration.md](docs/cpu2-integration.md) for the complete BK7258 tri-core SRAM layout, CPU0 LCD power/clock setup, `#[global_allocator]` wiring, and Beken AVDK CMake integration.

## Cargo Features

| Feature | Default | Description |
| --- | --- | --- |
| `host-sim` | Yes | Enables `std` and `MemorySink` for host tests and simulators. |
| `bk7258` | No | Enables `#![no_std]` bare-metal mode with `Bk7258DirectSink`, PSRAM allocator hooks, and D-cache maintenance. |
| `bundle-quickjs` | No | Enables end-to-end QuickJS-NG + PocketJS integration tests when `POCKETJS_DIR` and `QUICKJS_DIR` are set. |

## License

## Complete Example: Tri-Core System Monitor (`examples/sysmon/`)

See [`examples/sysmon/`](examples/sysmon/README.md) for a full end-to-end tri-core BK7258 system monitor demo built on `bk7258-pocketjs`, including:
- TSX PocketJS dashboard (`ui/app.tsx`) with live CPU/heap/Wi-Fi telemetry & 2x camera preview overlay
- Cortex-M33 CPU2 Rust staticlib (`rust-app/`) + minimal CPU0/CPU1 C IPC shims (`firmware/`)
- AVDK tri-core build script (`scripts/build-tricore-media-transfer.sh`) — run `cargo run --example host_sim_demo` at repo root for host simulation

Licensed under the [MIT License](LICENSE).

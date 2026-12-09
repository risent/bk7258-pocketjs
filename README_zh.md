# `bk7258-pocketjs`

[![CI](https://github.com/risent/bk7258-pocketjs/actions/workflows/ci.yml/badge.svg)](https://github.com/risent/bk7258-pocketjs/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-blue.svg)](LICENSE)

[English README](README.md) | [BK7258 CPU2 集成指南](docs/cpu2-integration.md)

面向 **博通集成 BK7258**（三核 ARM Cortex-M33）的通用 `#![no_std]` Rust 运行时与 BSP Crate，用于在 **CPU2** 上独立运行 **PocketJS**（SolidJS + QuickJS-NG + `#![no_std]` 软件 RGB565 光栅器），同时原生支持在 macOS / Linux 宿主模拟器上进行 `cargo test` 回归验证。

## 核心特性

- **CPU2 独立隔离**：将 QuickJS-NG、PocketJS 软件光栅器与 ST7701SN 480×854 RGB565 刷新完全隔离在 **CPU2**（堆与双帧缓冲全部位于 PSRAM），零干扰 **CPU0**（Wi-Fi / BLE / MQTT / 语音 / 网络）与 **CPU1**（摄像头 / H.264 媒体管线）。
- **双缓冲 RGB565 显示 + 高帧率视频叠加**：`Rgb565Display<S: PanelSink>` 支持局部脏区刷新、内置 `Bk7258DirectSink`（CPU2 直驱 ST7701SN）与 `MemorySink`（宿主单测），并提供线程安全的 `OverlayHandle`，允许独立任务通过无锁 seqlock 将摄像头 RGB565 画面（1× / 2× 缩放）实时刷写到前缓冲。
- **跨核共享 PSRAM 通道**：`ShmSlot<T: Copy>` 封装固定地址的共享内存读写，并在 Cortex-M33 下自动执行 D-cache flush，确保 CPU0 / CPU1 / CPU2 间数据一致。
- **ABI 隔离的 QuickJS-NG 桥接层**：`QuickJsGuest` 与类型安全的 `JsObject` 构建器屏蔽 32/64 位 `JSValue` ABI 差异，并自动配置 `JS_SetGCThreshold` 保持长时间运行内存平稳。
- **开箱即用的宿主模拟器**：无需烧录硬件即可在本地运行单元测试、视频叠加验证与完整 480×854 PocketJS 渲染测试。

## 核心模块

- `alloc_hooks`：`PsramGlobalAlloc` + `pocket_host_alloc/free/realloc`（将 PocketJS / QuickJS-NG / 帧缓冲全部路由至 CPU2 PSRAM）。
- `package`：`StaticPackage::new(&'static [u8])` 零拷贝挂载 `.pkb`。
- `display`：`Rgb565Display<S: PanelSink>`、`OverlayHandle`、`Bk7258DirectSink`（实机）与 `MemorySink`（宿主）。
- `overlay`：`VideoOverlay` 无锁 seqlock RGB565 视频叠加层（1×/2× 缩放，内置 Cortex-M33 D-cache 维护）。
- `shm`：`ShmSlot<T: Copy>` 泛型多核共享 PSRAM 通道。
- `guest`：`QuickJsGuest` + 类型安全的 `JsObject` 构建器（通过 `build.rs` 自动编译 QuickJS-NG 与 `pocket-guest-quickjs`）。
- `runtime`：`PocketRunner::boot(...)` 一站式启动、帧循环与 FPS/渲染耗时统计。
- `bsp/`：最小 Beken AVDK C 垫片（`bk7258_pocket_bsp.c`、`bk7258_qjs_shims.c`、`bk7258_qjs_compat.h`、`bk7258_qjs_bridge.c`）。

## 快速开始

### 1. 宿主模拟器（无需硬件）

```bash
# 运行纯 Rust 单元测试与集成测试
cargo test

# 运行最小宿主示例
cargo run --example host_sim_demo
```

如需在宿主上运行完整的 480×854 QuickJS-NG + PocketJS 端到端渲染测试，请设置环境变量：

```bash
export POCKETJS_DIR=/path/to/pocketjs
export QUICKJS_DIR=/path/to/quickjs-ng
export POCKETJS_TEST_PKB=/path/to/app.pkb

cargo test --features bundle-quickjs
```

### 2. 交叉编译 BK7258 CPU2（`#![no_std]`）

```bash
rustup target add thumbv8m.main-none-eabihf

# 仅检查 Rust API（无需外部 C 源码）
cargo check --no-default-features --features bk7258 --target thumbv8m.main-none-eabihf

# 完整交叉编译（自动打包 QuickJS-NG 与 pocket-guest-quickjs）
export POCKETJS_DIR=/path/to/pocketjs
export QUICKJS_DIR=/path/to/quickjs-ng
CC_thumbv8m_main_none_eabihf=arm-none-eabi-gcc \
AR_thumbv8m_main_none_eabihf=arm-none-eabi-ar \
cargo build --release --no-default-features --features bk7258 --target thumbv8m.main-none-eabihf
```

更多关于 BK7258 三核 SRAM 划分、CPU0 LCD 电源/时钟初始化及 AVDK CMake 接入细节，请参阅 [docs/cpu2-integration.md](docs/cpu2-integration.md)。

## 开源协议

## 完整实战示例：三核系统监控面板（`examples/sysmon/`）

见 [`examples/sysmon/`](examples/sysmon/README.md)，包含基于 `bk7258-pocketjs` 的端到端三核系统监控 Demo：
- PocketJS TSX 界面（`ui/app.tsx`），实时展示三核 CPU/内存/Wi-Fi 遥测与 2x 摄像头实时预览叠加
- CPU2 Rust 静态库（`rust-app/`）与精简的 CPU0/CPU1 跨核 IPC 桥接（`firmware/`，仅 3 个 C/H 文件）
- AVDK 三核一键构建脚本（`scripts/build-tricore-media-transfer.sh`）；主机端模拟可直接运行根目录 `cargo run --example host_sim_demo`

基于 [MIT License](LICENSE) 开源。

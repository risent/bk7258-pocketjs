# BK7258 PocketJS System Monitor（附加测试功能，不进正式固件）

> **Standalone Example**: This directory (`examples/sysmon/`) builds into an isolated AVDK project (`PROJECT=sysmon_pocketjs` / `media_transfer_sysmon_cpu2`) without modifying SDK sources.
> **不修改**正式版固件（`device/v2-platform-bk7258/bk7258-app/`、`scripts/avdk-env-macos.sh`）与 Rust 产品静态库，
> 不会进入任何正式版或 OTA 镜像。

使用 [PocketJS](https://github.com/pocket-nexus/pocketjs)（SolidJS + `#![no_std]` Rust 软件光栅器 + QuickJS-NG v0.14.0）
在 BK7258 开发板的 **ST7701SN 480×854 RGB565** 显示屏上实时显示系统监控面板（无需 LVGL）。

## 架构

```
CPU0 (AP / Wi-Fi / CLI)                   CPU1 (Media / LCD / PocketJS)
┌─────────────────────────────┐           ┌──────────────────────────────────────┐
│ sysmon_cpu0.c               │ media_ipc │ sysmon_cpu1.c                        │
│ - media_app_lcd_pipeline_*  │ ──500ms─▶ │ - pocket_bk7258_hooks.c (PSRAM heap) │
│ - SRAM / PSRAM / Tasks      │           │ - pocket_bk7258_package.c (.rodata)  │
│ - Wi-Fi SSID / RSSI / IP    │           │ - pocket_bk7258_guest.c (QuickJS-NG  │
│ - CLI: `sysmon`             │           │     + globalThis.__bk7258Sysmon)     │
└─────────────────────────────┘           │ - pocket_bk7258_display.c            │
                                          │     (2x 480x854 RGB565 -> ST7701SN)  │
                                          │ - libpocket_archive.a (no_std Rust)  │
                                          └──────────────────────────────────────┘
```

## 显示内容

- **头部状态栏**：心跳指示灯、`DEV TEST` 标识、开发板名称、运行时间（`UP HH:MM:SS`）。
- **内存监控（CPU0 SRAM / CPU1 SRAM / Shared PSRAM）**：使用率百分比、三段阈值色条（绿 `<70%` / 黄 `70–85%` / 红 `≥85%`）、已用/总量/剩余/历史最低水位（MIN）。
- **内存趋势图（16 Samples）**：SRAM 与 PSRAM 滚动柱状趋势图。
- **Wi-Fi 链路**：连接状态、信号强度等级 + RSSI（dBm）、SSID、信道、IPv4 地址、信号强度条。
- **RTOS 与 PocketJS 运行指标**：CPU0/CPU1 任务数、IPC 序号、实时 FPS、单帧渲染耗时（ms）、QuickJS 堆占用、总帧数。

## 目录结构

- `ui/` — PocketJS SolidJS 源码（`app.tsx`, `main.tsx`, `pocket.host.json`, `pocket.host.config.ts`）
- `firmware/` — BK7258 双核 C 适配层与独立 AVDK 工程配置（`app_main.c`, `include/`, `src/`, `config/`）
- `host-sim/` — macOS 宿主模拟器与自测（复用同一套 QuickJS 桥接与 `sysmon.pkb`，渲染 480×854 RGB565 并输出 PNG 预览）
- `scripts/build-bk7258.sh` — 一键编译独立双核测试固件（CPU0 + CPU1）
- `scripts/build-tricore-media-transfer.sh` — 一键编译**三核模式**测试固件（CPU0/CPU1 保持原 V2 `media_transfer` 固件，CPU2 运行 PocketJS + ST7701SN）
- `scripts/run-host-sim.sh` — 一键在 macOS 宿主运行渲染自测

## 用法

### 1. macOS 宿主渲染自测（无需开发板）

```bash
POCKETJS_DIR=/path/to/pocketjs QUICKJS_DIR=/path/to/quickjs-ng \
  ./examples/sysmon/scripts/run-host-sim.sh
```

### 2. 编译三核测试固件（推荐：CPU0/CPU1 跑原 V2 固件，CPU2 跑 PocketJS 屏幕）

```bash
POCKETJS_DIR=/path/to/pocketjs QUICKJS_DIR=/path/to/quickjs-ng \
  ./examples/sysmon/scripts/build-tricore-media-transfer.sh --build --pack
```

产物位于 `/tmp/avdk-media_transfer_sysmon_cpu2-board.bin`：
- **CPU0**（384 KB SRAM `0x28000000`）：原 V2 固件（MQTT5/mTLS、BLE、语音、RTMP）+ 轻量 500 ms 共享 PSRAM（`0x606FF000`）指标发布与 `sysmon` CLI
- **CPU1**（192 KB SRAM `0x28060000`）：原 `media_transfer` 媒体核（摄像头、H.264 编码），完全不改动
- **CPU2**（64 KB SRAM `0x28090000` + 5 MiB PSRAM `0x60200000`）：PocketJS + QuickJS-NG + ST7701SN 480×854 RGB565 直驱

### 3. 编译独立双核测试固件（仅测试 PocketJS 面板）

```bash
POCKETJS_DIR=/path/to/pocketjs QUICKJS_DIR=/path/to/quickjs-ng \
  ./examples/sysmon/scripts/build-bk7258.sh --build --pack
```

### 4. 烧录到 BK7258 开发板

```bash
./scripts/bk7258-flash.sh --image /tmp/avdk-media_transfer_sysmon_cpu2-board.bin
```

串口命令行可执行 `sysmon` 查看当前 CPU0 采集快照与 CPU2 渲染帧率/状态。

#!/usr/bin/env bash
# Build the tri-core BK7258 test firmware:
#   CPU0: original media_transfer (V2 MQTT/BLE/voice/RTMP) + lightweight 500ms SHM publisher
#   CPU1: 100% UNTOUCHED original media_transfer (camera / H.264 / media)
#   CPU2: PocketJS no_std runtime + QuickJS-NG + ST7701SN 480x854 RGB565 system monitor
#
# Non-release diagnostic build: stages into an isolated SDK project
# ($SDK/projects/media/media_transfer_sysmon_cpu2) and NEVER modifies release files.
#
# Usage:
#   ./scripts/build-tricore-media-transfer.sh --build --pack
set -euo pipefail

export PATH="$HOME/.bun/bin:$HOME/.cargo/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MOD_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$MOD_DIR/../.." && pwd)"
ARMINO="${ARMINO:-$HOME/armino}"
SDK="${SDK:-$ARMINO/avdk_lab/bk_avdk-v2.0.1.37}"
TOOLCHAIN="${TOOLCHAIN:-$ARMINO/toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/bin}"
POCKETJS_DIR="${POCKETJS_DIR:-$ARMINO/pocketjs}"
QUICKJS_DIR="${QUICKJS_DIR:-$ARMINO/quickjs-ng}"
BOOTLOADER="${BOOTLOADER:-$ARMINO/backups/bl_vendor.bin}"
BOOTLOADER_SRC="$ARMINO/backups/bk7258-unit01-vendor-original.bin"
PROJECT="media/media_transfer_sysmon_cpu2"
PROJ_NAME="media_transfer_sysmon_cpu2"

DO_BUILD=0
DO_PACK=0
for arg in "$@"; do
  case "$arg" in
    --build) DO_BUILD=1 ;;
    --pack)  DO_PACK=1 ;;
    -h|--help) sed -n '2,12p' "$0"; exit 0 ;;
    *) echo "unknown arg: $arg" >&2; exit 2 ;;
  esac
done

say() { printf '\n\033[1m%s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '\n\033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

[[ -d "$SDK/projects/media/media_transfer" ]] || die "base media_transfer project missing in $SDK"
[[ -x "$TOOLCHAIN/arm-none-eabi-gcc" ]] || die "ARM toolchain missing: $TOOLCHAIN"
command -v bun >/dev/null || die "bun missing"
command -v cargo >/dev/null || die "cargo missing"

# 1. Ensure PocketJS & QuickJS-NG
say "1/5 external toolchains (PocketJS + QuickJS-NG)"
[[ -d "$POCKETJS_DIR/tools" ]] || git clone --depth 1 https://github.com/pocket-nexus/pocketjs.git "$POCKETJS_DIR"
[[ -d "$POCKETJS_DIR/node_modules" ]] || (cd "$POCKETJS_DIR" && bun install --frozen-lockfile)
[[ -f "$QUICKJS_DIR/quickjs.c" ]] || git clone --depth 1 --branch v0.14.0 https://github.com/quickjs-ng/quickjs.git "$QUICKJS_DIR"
ok "PocketJS: $POCKETJS_DIR"
ok "QuickJS-NG: $QUICKJS_DIR"

# 2. Compile PocketJS UI -> sysmon.pkb + sysmon_bundle.h
say "2/5 compile PocketJS SolidJS UI -> sysmon.pkb"
BUILD_TMP="$MOD_DIR/.build/tricore"
STAGE_UI="$POCKETJS_DIR/.pocket-build/bk7258-sysmon-ui"
rm -rf "$STAGE_UI" && mkdir -p "$STAGE_UI" "$BUILD_TMP/profile"
cp "$MOD_DIR/ui"/* "$STAGE_UI/"
(
  cd "$POCKETJS_DIR"
  bun tools/pocket.ts host export --config "$STAGE_UI/pocket.host.config.ts" --out "$BUILD_TMP/profile"
  bun tools/pocket.ts compile --config "$STAGE_UI/pocket.host.config.ts" --output "$BUILD_TMP/sysmon.pkb"
)
python3 "$SCRIPT_DIR/pkb_to_header.py" "$BUILD_TMP/sysmon.pkb" "$BUILD_TMP/sysmon_bundle.h"
ok "bundle: $(stat -f%z "$BUILD_TMP/sysmon.pkb") B"

# 3. Build libpocket_archive.a + libsysmon_cpu2_rs.a (bk7258-pocketjs crate) for Cortex-M33
say "3/5 build Rust staticlibs (libpocket_archive.a + bk7258-pocketjs crate)"
(
  cd "$POCKETJS_DIR"
  rustup target list --installed | grep -qx thumbv8m.main-none-eabihf || \
    rustup target add thumbv8m.main-none-eabihf
  CARGO_PROFILE_RELEASE_OPT_LEVEL=z CARGO_PROFILE_RELEASE_PANIC=abort \
    cargo rustc --lib --crate-type staticlib --locked -p pocket-archive \
    --no-default-features --features software-renderer --release \
    --target thumbv8m.main-none-eabihf
)
RUST_LIB="$POCKETJS_DIR/target/thumbv8m.main-none-eabihf/release/libpocket_archive.a"
[[ -f "$RUST_LIB" ]] || die "missing $RUST_LIB"
ok "pocket-archive: $RUST_LIB"

(
  cd "$MOD_DIR/rust-app"
  POCKETJS_DIR="$POCKETJS_DIR" \
  QUICKJS_DIR="$QUICKJS_DIR" \
  CC_thumbv8m_main_none_eabihf="$TOOLCHAIN/arm-none-eabi-gcc" \
  AR_thumbv8m_main_none_eabihf="$TOOLCHAIN/arm-none-eabi-ar" \
    cargo build --release --target thumbv8m.main-none-eabihf
)
SYSMON_RS_LIB="$MOD_DIR/rust-app/target/thumbv8m.main-none-eabihf/release/libsysmon_cpu2_rs.a"
[[ -f "$SYSMON_RS_LIB" ]] || die "missing $SYSMON_RS_LIB"
ok "bk7258-pocketjs app: $SYSMON_RS_LIB"

# 4. Clone media_transfer into an isolated project and add CPU2 PocketJS
say "4/5 stage isolated tri-core project: $SDK/projects/$PROJECT"
PROJ_DIR="$SDK/projects/$PROJECT"
MAIN_DIR="$PROJ_DIR/main"
rm -rf "$PROJ_DIR"
cp -R "$SDK/projects/media/media_transfer" "$PROJ_DIR"

mkdir -p "$MAIN_DIR/include" "$MAIN_DIR/lib"

# Stage CPU0 hook, CPU1 camera tap, and minimal CPU2 C BSP from bk7258-pocketjs crate
CRATE_BSP="$REPO_ROOT/bsp"
cp "$MOD_DIR/firmware/include/sysmon_ipc.h" "$MAIN_DIR/include/"
cp "$CRATE_BSP/bk7258_qjs_compat.h" "$MAIN_DIR/include/"
cp "$MOD_DIR/firmware/src/sysmon_cpu0_hook.c" \
   "$MOD_DIR/firmware/src/sysmon_cpu1_cam_tap.c" \
   "$CRATE_BSP/bk7258_pocket_bsp.c" \
   "$CRATE_BSP/bk7258_qjs_shims.c" \
   "$MAIN_DIR/src/"

cp "$RUST_LIB" "$MAIN_DIR/lib/libpocket_archive.a"
cp "$SYSMON_RS_LIB" "$MAIN_DIR/lib/libsysmon_cpu2_rs.a"

# Stage tri-core partition table + CPU2 config
cp "$MOD_DIR/firmware/config/tricore/bk7258/configuration.json" "$PROJ_DIR/config/bk7258/configuration.json"
cp "$MOD_DIR/firmware/config/tricore/bk7258/bk7258_partitions.csv" "$PROJ_DIR/config/bk7258/bk7258_partitions.csv"
cp "$MOD_DIR/firmware/config/tricore/bk7258/partitions.csv" "$PROJ_DIR/config/bk7258/partitions.csv"
cp "$MOD_DIR/firmware/config/tricore/bk7258_cp2/config" "$PROJ_DIR/config/bk7258_cp2/config"

# Split 640 KB physical SRAM cleanly across all 3 cores:
#   CPU0: 0x60000 (384 KB, 0x28000000..0x2805FFFF, untouched)
#   CPU1: 0x30000 (192 KB, 0x28060000..0x2808FFFF)
#   CPU2: 0x10000 ( 64 KB, 0x28090000..0x2809FFFF)
# Total = 0xA0000 (640 KB physical SRAM; previously CPU0+CPU1=0xA0000 put CPU2 at 0x280A0000 -> BusFault!).
python3 - "$PROJ_DIR/config/bk7258/config" "$PROJ_DIR/config/bk7258_cp1/config" "$MAIN_DIR/vendor_flash.c" <<'PY'
import sys
for cfg in sys.argv[1:3]:
    s = open(cfg).read()
    s = s.replace("CONFIG_CPU1_APP_RAM_SIZE=0x40000", "CONFIG_CPU1_APP_RAM_SIZE=0x30000")
    s = s.replace("CONFIG_CPU2_APP_RAM_SIZE=0x20000", "CONFIG_CPU2_APP_RAM_SIZE=0x10000")
    open(cfg, "w").write(s)

vf = sys.argv[3]
s = open(vf).read()
s = s.replace(".partition_length = 0x77000,", ".partition_length = 0x1fe000,", 1)
s = s.replace(".partition_start_addr = 0x4c8000,", ".partition_start_addr = 0x64f000,", 1)
s = s.replace(".partition_length = 0x31f000,", ".partition_length = 0x198000,", 1)
open(vf, "w").write(s)
PY

# Copy LCD RGB pinmux header for CPU2
LV_CFG="$SDK/projects/lvgl/widgets/config"
[[ -f "$LV_CFG/bk7258_cp1/usr_gpio_cfg.h" ]] && cp "$LV_CFG/bk7258_cp1/usr_gpio_cfg.h" "$PROJ_DIR/config/bk7258_cp2/usr_gpio_cfg.h"

# Patch ONLY the staged copy's app_main.c (CPU0 boots CPU2 + SHM; CPU2 runs PocketJS; CPU1 untouched)
python3 - "$MAIN_DIR/app_main.c" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
s = '#include "sysmon_ipc.h"\n' + s
if "v2_rtmp_push_start();" in s:
    s = s.replace(
        "v2_rtmp_push_start();",
        "v2_rtmp_push_start();\n\tsysmon_cpu0_tricore_start(); /* CPU2 PocketJS hook */",
        1,
    )
elif "user_app_main(" in s and "sysmon_cpu0_tricore_start();" not in s:
    s = s.replace("media_app_init();", "media_app_init();\n\tsysmon_cpu0_tricore_start();", 1)
if "media_service_init();" in s:
    s = s.replace(
        "media_service_init();",
        "#if CONFIG_SYS_CPU2\n\tsysmon_cpu2_start();\n#else\n\tmedia_service_init();\n#endif",
        1,
    )
open(p, "w").write(s)
PY

# Optional telemetry hooks: only patched when the corresponding modules exist in the base AVDK project
python3 - "$MAIN_DIR/src" <<'PY'
import os, sys
src_dir = sys.argv[1]

# 1. v2_mqtt_tls.c: read-only MQTT5 stats getter (optional)
p = os.path.join(src_dir, "v2_mqtt_tls.c")
if os.path.exists(p):
    s = open(p).read()
    s += """
void sysmon_v2_mqtt_stats(uint8_t *connected, uint8_t *tls, uint8_t *inflight,
                          uint32_t *pub_sent, uint32_t *fail)
{
    if (connected) *connected = dv2_mqtt_connected() ? 1u : 0u;
    if (tls) *tls = s_tls_up ? 1u : 0u;
    if (inflight) *inflight = (uint8_t)dv2_mqtt_inflight();
    if (pub_sent) *pub_sent = (uint32_t)s_pub_sent;
    if (fail) *fail = (uint32_t)s_fail;
}
"""
    open(p, "w").write(s)

# 2. rtmp_push.c: keep camera awake when sysmon preview is enabled + read-only RTMP/cam stats (optional)
p = os.path.join(src_dir, "rtmp_push.c")
if os.path.exists(p):
    s = open(p).read()
    if "bool v2_pub_wants_picture(void)" in s:
        s = s.replace(
            "bool v2_pub_wants_picture(void)\n{\n\treturn ",
            "extern int sysmon_cam_preview_enabled(void);\nbool v2_pub_wants_picture(void)\n{\n\treturn sysmon_cam_preview_enabled() != 0 || ",
            1,
        )
    s += """
void sysmon_v2_rtmp_stats(uint8_t *cam_up, int8_t *cam_state, uint8_t *connected,
                          uint32_t *sent_frames, uint32_t *sent_bytes,
                          uint32_t *lost_bytes, uint32_t *ring_used,
                          uint8_t *rec_active)
{
    if (cam_up) *cam_up = s_camera_up ? 1u : 0u;
    if (cam_state) *cam_state = (int8_t)s_camera_state;
    if (connected) *connected = s_connected ? 1u : 0u;
    if (sent_frames) *sent_frames = (uint32_t)s_sent_frames;
    if (sent_bytes) *sent_bytes = (uint32_t)s_sent_bytes;
    if (lost_bytes) *lost_bytes = (uint32_t)s_ring.lost_bytes;
    if (ring_used) *ring_used = (uint32_t)v2_ring_used(&s_ring);
    if (rec_active) *rec_active = v2_recorder_is_active() ? 1u : 0u;
}
"""
    open(p, "w").write(s)

# 3. v2_motion_worker.c: read-only edge motion stats getter (optional)
p = os.path.join(src_dir, "v2_motion_worker.c")
if os.path.exists(p):
    s = open(p).read()
    s += """
void sysmon_v2_motion_stats(uint8_t *active, uint32_t *episodes, uint32_t *frames)
{
    if (s_mot != NULL) {
        if (active) *active = s_mot->active ? 1u : 0u;
        if (episodes) *episodes = (uint32_t)s_mot->episodes_total;
        if (frames) *frames = (uint32_t)s_mot->frames_seen;
    } else {
        if (active) *active = 0u;
        if (episodes) *episodes = 0u;
        if (frames) *frames = 0u;
    }
}
"""
    open(p, "w").write(s)

# 4. v2_ble_prov.c: read-only BLE provisioning stats getter (optional)
p = os.path.join(src_dir, "v2_ble_prov.c")
if os.path.exists(p):
    s = open(p).read()
    s += """
void sysmon_v2_ble_stats(uint8_t *adv, uint8_t *locked)
{
    if (adv) *adv = s_adv_ok ? 1u : 0u;
    if (locked) *locked = s_prov_locked ? 1u : 0u;
}
"""
    open(p, "w").write(s)
PY

# Patch ONLY the staged copy's main/CMakeLists.txt (adds CPU0 hook + CPU1 cam tap + CPU2 PocketJS)
python3 - "$MAIN_DIR/CMakeLists.txt" <<'PY'
import sys
p = sys.argv[1]
s = open(p).read()
assert "set(incs ." in s, "unexpected CMakeLists.txt"
s = s.replace(
    "set(incs .\n    include",
    "set(incs .\n    include\n    generated\n    ${CMAKE_CURRENT_LIST_DIR}/../../../../components/display_service/include",
    1,
)
if "src/v2_rust_hooks.c\n\t)" in s:
    s = s.replace(
        "src/v2_rust_hooks.c\n\t)",
        "src/v2_rust_hooks.c\n\t\tsrc/sysmon_cpu0_hook.c\n\t)",
        1,
    )
else:
    s = s.replace("app_main.c", "app_main.c\n\tsrc/sysmon_cpu0_hook.c", 1)
cpu2_block = """
if (CONFIG_SYS_CPU1)
    list(APPEND srcs src/sysmon_cpu1_cam_tap.c)
endif()

if (CONFIG_SYS_CPU2)
    set(incs
        .
        include
        ${CMAKE_CURRENT_LIST_DIR}/../../../../components/multimedia/include
        ${CMAKE_CURRENT_LIST_DIR}/../../../../components/display_service/include
    )
    list(APPEND srcs
        src/bk7258_pocket_bsp.c
        src/bk7258_qjs_shims.c
    )
endif()
"""
s = s.replace("set(priv_req ", cpu2_block + "\nset(priv_req ", 1)
s = s.replace(
    "set(priv_req bk_init media_service lwip_intf_v2_1 bk_cli net_transfer multimedia media)",
    "if (CONFIG_SYS_CPU2)\n    set(priv_req bk_init bk_cli multimedia display_service bk_peripheral)\nelse()\n    set(priv_req bk_init media_service lwip_intf_v2_1 bk_cli net_transfer multimedia media)\nendif()",
    1,
)
cpu2_link = """
if (CONFIG_SYS_CPU1)
    target_link_options(${COMPONENT_LIB} PUBLIC "-Wl,--wrap=bk_yuv_buf_register_isr")
endif()

if (CONFIG_SYS_CPU2)
    target_compile_options(${COMPONENT_LIB} PRIVATE
        -std=gnu11
        -include ${CMAKE_CURRENT_LIST_DIR}/include/bk7258_qjs_compat.h
        -Wno-unused-parameter
    )
    # Link Rust bk7258-pocketjs app + pocket-archive (grouped for mutual host/runtime symbols)
    target_link_libraries(${COMPONENT_LIB} PRIVATE
        "-Wl,--start-group"
        "${CMAKE_CURRENT_LIST_DIR}/lib/libsysmon_cpu2_rs.a"
        "${CMAKE_CURRENT_LIST_DIR}/lib/libpocket_archive.a"
        "-Wl,--end-group"
    )
endif()
"""
# Only link DV2_STATICLIB on CPU0 (not CPU2)
s = s.replace(
    'if (EXISTS "${DV2_STATICLIB}")',
    'if (CONFIG_SYS_CPU0 AND EXISTS "${DV2_STATICLIB}")',
    1,
)
s = s + "\n" + cpu2_link
open(p, "w").write(s)
PY
ok "staged $PROJ_DIR (CPU1 untouched)"

# 5. Build CPU2 -> CPU1 -> CPU0 and pack
say "5/5 build tri-core BK7258 image (CPU2 -> CPU1 -> CPU0)"
if [[ $DO_BUILD == 1 ]]; then
  export TOOLCHAIN_DIR="$TOOLCHAIN"
  export ARMINO_PATH="$SDK/bk_idk"
  [[ -d "$HOME/.pyenv/shims" ]] && export PATH="$HOME/.pyenv/shims:$PATH"
  export PATH="$TOOLCHAIN:$PATH:/usr/local/bin:/opt/homebrew/bin"

  (cd "$SDK" && make bk7258_cp2 PROJECT="$PROJECT" 2>&1 | tee /tmp/avdk-tricore-cp2.log | tail -20)
  grep -qE "^make: \*\*\*" /tmp/avdk-tricore-cp2.log && die "CPU2 build failed — /tmp/avdk-tricore-cp2.log"

  (cd "$SDK" && make bk7258_cp1 PROJECT="$PROJECT" 2>&1 | tee /tmp/avdk-tricore-cp1.log | tail -20)
  grep -qE "^make: \*\*\*" /tmp/avdk-tricore-cp1.log && die "CPU1 build failed — /tmp/avdk-tricore-cp1.log"

  (cd "$SDK" && make bk7258 PROJECT="$PROJECT" 2>&1 | tee /tmp/avdk-tricore-cp0.log | tail -25)
  grep -qE "^make: \*\*\*" /tmp/avdk-tricore-cp0.log && die "CPU0 build failed — /tmp/avdk-tricore-cp0.log"

  IMG="$SDK/build/$PROJ_NAME/bk7258/all-app.bin"
  [[ -f "$IMG" ]] || die "missing $IMG"
  SIZE=$(stat -f%z "$IMG")
  (( SIZE > 2000000 )) || die "all-app.bin is ${SIZE} B — packer failed"
  ok "all-app.bin: $IMG ($SIZE B)"

  if [[ $DO_PACK == 1 ]]; then
    if [[ ! -f "$BOOTLOADER" ]]; then
      [[ -f "$BOOTLOADER_SRC" ]] || die "board bootloader missing: $BOOTLOADER"
      dd if="$BOOTLOADER_SRC" of="$BOOTLOADER" bs=1024 count=68 2>/dev/null
    fi
    OUT="/tmp/avdk-${PROJ_NAME}-board.bin"
    cp "$IMG" "$OUT" && dd if="$BOOTLOADER" of="$OUT" bs=1024 count=68 conv=notrunc 2>/dev/null
    ok "packed with vendor bootloader: $OUT ($(stat -f%z "$OUT") B)"
  fi
fi

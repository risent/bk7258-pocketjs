#!/usr/bin/env bash
# Build the standalone BK7258 PocketJS System Monitor test firmware.
# Non-release diagnostic image — never modifies release media_transfer firmware.
#
# Usage:
#   ./scripts/build-bk7258.sh              # stage sources + bundle + Rust staticlib only
#   ./scripts/build-bk7258.sh --build      # + make bk7258 PROJECT=sysmon_pocketjs
#   ./scripts/build-bk7258.sh --build --pack  # + prepend vendor bootloader -> /tmp/avdk-sysmon_pocketjs-board.bin
#
# Environment overrides:
#   POCKETJS_DIR   path to pocket-nexus/pocketjs checkout (auto-cloned to $HOME/armino/pocketjs if absent)
#   QUICKJS_DIR    path to quickjs-ng v0.14.0 checkout (auto-cloned to $HOME/armino/quickjs-ng if absent)
#   SDK            path to bk_avdk-v2.0.1.37 (default: $HOME/armino/avdk_lab/bk_avdk-v2.0.1.37)
#   TOOLCHAIN      path to arm-none-eabi-gcc bin dir
set -euo pipefail

export PATH="$HOME/.bun/bin:$HOME/.cargo/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MOD_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ARMINO="${ARMINO:-$HOME/armino}"
SDK="${SDK:-$ARMINO/avdk_lab/bk_avdk-v2.0.1.37}"
TOOLCHAIN="${TOOLCHAIN:-$ARMINO/toolchain/arm-gnu-toolchain-13.3.rel1-darwin-arm64-arm-none-eabi/bin}"
POCKETJS_DIR="${POCKETJS_DIR:-$ARMINO/pocketjs}"
QUICKJS_DIR="${QUICKJS_DIR:-$ARMINO/quickjs-ng}"
BOOTLOADER="${BOOTLOADER:-$ARMINO/backups/bl_vendor.bin}"
BOOTLOADER_SRC="$ARMINO/backups/bk7258-unit01-vendor-original.bin"
PROJECT="sysmon_pocketjs"

DO_BUILD=0
DO_PACK=0
for arg in "$@"; do
  case "$arg" in
    --build) DO_BUILD=1 ;;
    --pack)  DO_PACK=1 ;;
    -h|--help) sed -n '2,15p' "$0"; exit 0 ;;
    *) echo "unknown arg: $arg" >&2; exit 2 ;;
  esac
done

say() { printf '\n\033[1m%s\033[0m\n' "$*"; }
ok()  { printf '  \033[32m✓\033[0m %s\n' "$*"; }
die() { printf '\n\033[31m✗ %s\033[0m\n' "$*" >&2; exit 1; }

[[ -d "$SDK/bk_idk" ]] || die "AVDK SDK missing: $SDK"
[[ -x "$TOOLCHAIN/arm-none-eabi-gcc" ]] || die "ARM toolchain missing: $TOOLCHAIN"
command -v bun >/dev/null || die "bun missing (install from https://bun.sh)"
command -v cargo >/dev/null || die "cargo missing"

# 1. Ensure PocketJS and QuickJS-NG sources exist
say "1/5 external toolchains (PocketJS + QuickJS-NG)"
if [[ ! -d "$POCKETJS_DIR/tools" ]]; then
  git clone --depth 1 https://github.com/pocket-nexus/pocketjs.git "$POCKETJS_DIR"
fi
if [[ ! -d "$POCKETJS_DIR/node_modules" ]]; then
  (cd "$POCKETJS_DIR" && bun install --frozen-lockfile)
fi
ok "PocketJS: $POCKETJS_DIR"

if [[ ! -f "$QUICKJS_DIR/quickjs.c" ]]; then
  git clone --depth 1 --branch v0.14.0 https://github.com/quickjs-ng/quickjs.git "$QUICKJS_DIR"
fi
ok "QuickJS-NG: $QUICKJS_DIR"

# 2. Export host contract & compile sysmon.pkb
say "2/5 compile PocketJS SolidJS UI -> sysmon.pkb"
BUILD_TMP="$MOD_DIR/.build"
STAGE_UI="$POCKETJS_DIR/.pocket-build/bk7258-sysmon-ui"
rm -rf "$STAGE_UI" && mkdir -p "$STAGE_UI" "$BUILD_TMP/profile"
cp "$MOD_DIR/ui"/* "$STAGE_UI/"
(
  cd "$POCKETJS_DIR"
  bun tools/pocket.ts host export --config "$STAGE_UI/pocket.host.config.ts" --out "$BUILD_TMP/profile"
  bun tools/pocket.ts compile --config "$STAGE_UI/pocket.host.config.ts" --output "$BUILD_TMP/sysmon.pkb"
)
python3 "$SCRIPT_DIR/pkb_to_header.py" "$BUILD_TMP/sysmon.pkb" "$BUILD_TMP/sysmon_bundle.h"
ok "bundle: $BUILD_TMP/sysmon.pkb ($(stat -f%z "$BUILD_TMP/sysmon.pkb") B)"

# 3. Build PocketJS no_std Rust staticlib for Cortex-M33 hard-float
say "3/5 build libpocket_archive.a (thumbv8m.main-none-eabihf)"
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
ok "staticlib: $RUST_LIB ($(stat -f%z "$RUST_LIB") B)"

# 4. Stage standalone AVDK project into $SDK/projects/sysmon_pocketjs
say "4/5 stage standalone AVDK project: $SDK/projects/$PROJECT"
PROJ_DIR="$SDK/projects/$PROJECT"
MAIN_DIR="$PROJ_DIR/main"
mkdir -p "$MAIN_DIR/include" "$MAIN_DIR/src" "$MAIN_DIR/generated" "$MAIN_DIR/lib" \
         "$MAIN_DIR/third_party/pocketjs/contracts/generated" \
         "$MAIN_DIR/third_party/pocketjs/guest-quickjs/include" \
         "$MAIN_DIR/third_party/pocketjs/guest-quickjs/src" \
         "$MAIN_DIR/third_party/quickjs-ng" \
         "$PROJ_DIR/config/bk7258" "$PROJ_DIR/config/bk7258_cp1"

cp "$MOD_DIR/firmware/project_CMakeLists.txt" "$PROJ_DIR/CMakeLists.txt"
cp "$MOD_DIR/firmware/main_CMakeLists.txt" "$MAIN_DIR/CMakeLists.txt"
cp "$MOD_DIR/firmware/app_main.c" "$MAIN_DIR/app_main.c"
cp "$MOD_DIR/firmware/include/"*.h "$MAIN_DIR/include/"
cp "$MOD_DIR/firmware/src/"*.c "$MAIN_DIR/src/"
cp "$MOD_DIR/firmware/config/bk7258/config" "$PROJ_DIR/config/bk7258/config"
cp "$MOD_DIR/firmware/config/bk7258/configuration.json" "$PROJ_DIR/config/bk7258/configuration.json"
cp "$MOD_DIR/firmware/config/bk7258/partitions.csv" "$PROJ_DIR/config/bk7258/partitions.csv"
cp "$MOD_DIR/firmware/config/bk7258/bk7258_partitions.csv" "$PROJ_DIR/config/bk7258/bk7258_partitions.csv"
cp "$MOD_DIR/firmware/config/bk7258_cp1/config" "$PROJ_DIR/config/bk7258_cp1/config"

# Copy LCD RGB pinmux headers from projects/lvgl/widgets so ST7701SN GPIO matches EVB
LV_CFG="$SDK/projects/lvgl/widgets/config"
[[ -f "$LV_CFG/bk7258/usr_gpio_cfg.h" ]] && cp "$LV_CFG/bk7258/usr_gpio_cfg.h" "$PROJ_DIR/config/bk7258/usr_gpio_cfg.h"
[[ -f "$LV_CFG/bk7258_cp1/usr_gpio_cfg.h" ]] && cp "$LV_CFG/bk7258_cp1/usr_gpio_cfg.h" "$PROJ_DIR/config/bk7258_cp1/usr_gpio_cfg.h"

# Copy vendor flash partition table from media_transfer so bootloader layout matches
VF_SRC="$SDK/projects/media/media_transfer/main"
[[ -f "$VF_SRC/vendor_flash.c" ]] && cp "$VF_SRC/vendor_flash.c" "$MAIN_DIR/vendor_flash.c"
[[ -f "$VF_SRC/vendor_flash_partition.h" ]] && cp "$VF_SRC/vendor_flash_partition.h" "$MAIN_DIR/vendor_flash_partition.h"

# Copy generated headers, PocketJS C-ABI + QuickJS-NG sources, and Rust staticlib
cp "$BUILD_TMP/profile/pocket_profile.h" "$MAIN_DIR/generated/pocket_profile.h"
cp "$BUILD_TMP/sysmon_bundle.h" "$MAIN_DIR/generated/sysmon_bundle.h"
cp "$POCKETJS_DIR/contracts/generated/"*.h "$MAIN_DIR/third_party/pocketjs/contracts/generated/"
cp "$POCKETJS_DIR/engine/guest-quickjs/include/"*.h "$MAIN_DIR/third_party/pocketjs/guest-quickjs/include/"
cp "$POCKETJS_DIR/engine/guest-quickjs/src/"*.{c,h} "$MAIN_DIR/third_party/pocketjs/guest-quickjs/src/"
cp "$QUICKJS_DIR/"*.h "$QUICKJS_DIR/"{quickjs.c,dtoa.c,libregexp.c,libunicode.c} \
   "$MAIN_DIR/third_party/quickjs-ng/"
cp "$RUST_LIB" "$MAIN_DIR/lib/libpocket_archive.a"
ok "staged $PROJ_DIR"

# 5. Build BK7258 dual-core image
say "5/5 build BK7258 image"
if [[ $DO_BUILD == 1 ]]; then
  export TOOLCHAIN_DIR="$TOOLCHAIN"
  export ARMINO_PATH="$SDK/bk_idk"
  [[ -d "$HOME/.pyenv/shims" ]] && export PATH="$HOME/.pyenv/shims:$PATH"
  export PATH="$TOOLCHAIN:$PATH:/usr/local/bin:/opt/homebrew/bin"
  (cd "$SDK" && make bk7258_cp1 PROJECT="$PROJECT" 2>&1 | tee /tmp/avdk-sysmon-cp1-build.log | tail -25)
  grep -qE "^make: \*\*\*" /tmp/avdk-sysmon-cp1-build.log && die "CPU1 build failed — see /tmp/avdk-sysmon-cp1-build.log"
  (cd "$SDK" && make bk7258 PROJECT="$PROJECT" 2>&1 | tee /tmp/avdk-sysmon-build.log | tail -25)
  grep -qE "^make: \*\*\*" /tmp/avdk-sysmon-build.log && die "build failed — see /tmp/avdk-sysmon-build.log"
  IMG="$SDK/build/$PROJECT/bk7258/all-app.bin"
  [[ -f "$IMG" ]] || die "missing $IMG"
  SIZE=$(stat -f%z "$IMG")
  (( SIZE > 1000000 )) || die "all-app.bin is ${SIZE} B — docker packer failed"
  ok "all-app.bin: $IMG ($SIZE B)"
  if [[ $DO_PACK == 1 ]]; then
    if [[ ! -f "$BOOTLOADER" ]]; then
      [[ -f "$BOOTLOADER_SRC" ]] || die "board bootloader missing: $BOOTLOADER"
      dd if="$BOOTLOADER_SRC" of="$BOOTLOADER" bs=1024 count=68 2>/dev/null
    fi
    OUT="/tmp/avdk-${PROJECT}-board.bin"
    cp "$IMG" "$OUT" && dd if="$BOOTLOADER" of="$OUT" bs=1024 count=68 conv=notrunc 2>/dev/null
    ok "packed with vendor bootloader: $OUT ($(stat -f%z "$OUT") B)"
    echo "  flash: ./scripts/bk7258-flash.sh --image $OUT"
  fi
else
  ok "staged only — re-run with --build [--pack] to compile all-app.bin"
fi

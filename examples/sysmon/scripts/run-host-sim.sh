#!/usr/bin/env bash
# Build and run the macOS host simulator for BK7258 PocketJS System Monitor.
# Verifies SolidJS compilation, QuickJS-NG bridge, and 480x854 RGB565 rendering.
set -euo pipefail

export PATH="$HOME/.bun/bin:$HOME/.cargo/bin:$PATH"

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
MOD_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
ARMINO="${ARMINO:-$HOME/armino}"
POCKETJS_DIR="${POCKETJS_DIR:-$ARMINO/pocketjs}"
QUICKJS_DIR="${QUICKJS_DIR:-$ARMINO/quickjs-ng}"
OUT_DIR="${OUT_DIR:-$MOD_DIR/.build/host-sim}"

[[ -d "$POCKETJS_DIR/tools" ]] || { echo "POCKETJS_DIR missing: $POCKETJS_DIR" >&2; exit 1; }
[[ -f "$QUICKJS_DIR/quickjs.c" ]] || { echo "QUICKJS_DIR missing: $QUICKJS_DIR" >&2; exit 1; }

STAGE_UI="$POCKETJS_DIR/.pocket-build/bk7258-sysmon-ui"
rm -rf "$STAGE_UI" && mkdir -p "$STAGE_UI" "$OUT_DIR/profile"
cp "$MOD_DIR/ui"/* "$STAGE_UI/"

(
  cd "$POCKETJS_DIR"
  bun tools/pocket.ts host export --config "$STAGE_UI/pocket.host.config.ts" --out "$OUT_DIR/profile"
  bun tools/pocket.ts compile --config "$STAGE_UI/pocket.host.config.ts" --output "$OUT_DIR/sysmon.pkb"
  cargo rustc --lib --crate-type staticlib --locked -p pocket-archive \
    --features std,software-renderer --release
)

python3 "$SCRIPT_DIR/pkb_to_header.py" "$OUT_DIR/sysmon.pkb" "$OUT_DIR/sysmon_bundle.h"

cc -O2 -std=gnu11 -DBK7258_HOST_SIM -D_GNU_SOURCE -DCONFIG_VERSION=\"0.14.0\" \
  -I"$MOD_DIR/firmware/include" \
  -I"$OUT_DIR" \
  -I"$OUT_DIR/profile" \
  -I"$POCKETJS_DIR/contracts/generated" \
  -I"$POCKETJS_DIR/engine/guest-quickjs/include" \
  -I"$POCKETJS_DIR/engine/guest-quickjs/src" \
  -I"$QUICKJS_DIR" \
  "$MOD_DIR/host-sim/sim_main.c" \
  "$MOD_DIR/firmware/src/pocket_bk7258_guest.c" \
  "$MOD_DIR/firmware/src/pocket_bk7258_package.c" \
  "$POCKETJS_DIR/engine/guest-quickjs/src/guest.c" \
  "$QUICKJS_DIR/quickjs.c" \
  "$QUICKJS_DIR/dtoa.c" \
  "$QUICKJS_DIR/libregexp.c" \
  "$QUICKJS_DIR/libunicode.c" \
  "$POCKETJS_DIR/target/release/libpocket_archive.a" \
  -lm -lpthread -o "$OUT_DIR/sysmon_sim"

"$OUT_DIR/sysmon_sim" "$OUT_DIR/sysmon_frame.ppm"
if command -v sips >/dev/null; then
  sips -s format png "$OUT_DIR/sysmon_frame.ppm" --out "$OUT_DIR/sysmon_frame.png" >/dev/null
  echo "PNG preview: $OUT_DIR/sysmon_frame.png"
fi

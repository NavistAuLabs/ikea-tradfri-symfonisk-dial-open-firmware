#!/usr/bin/env bash
# Flash an image to the dial via ESP-Prog SWD (tools/efr32-swd.cfg).
# Dumps the current 256 KiB main flash to build/ as a fresh pre-flash backup first,
# then programs + verifies the new image and resets it running.
#   usage: tools/flash.sh <image.s37|.hex|.bin>
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${1:?usage: tools/flash.sh <image.s37|.hex|.bin>}"
[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }
mkdir -p "$ROOT/build"
BK="$ROOT/build/pre-flash-backup-$(date +%Y%m%d-%H%M%S).bin"
echo ">> backing up current flash to $BK, then programming $IMG"
openocd -f "$ROOT/tools/efr32-swd.cfg" \
  -c "dump_image $BK 0x00000000 0x00040000" \
  -c "program $IMG verify" \
  -c "reset run" \
  -c "shutdown"
echo ">> done. pre-flash backup: $BK"

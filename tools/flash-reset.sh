#!/usr/bin/env bash
# Flash a CONNECTED dial (joined / radio-active) via the "app-vector erase" recipe.
#
# Plain SWD halt fails while the EFR32 radio is active (intrinsic to the chip's
# radio-active state on this rig). This recipe gets a reliable radio-OFF state in
# two phases:
#
#   Phase 1 -- connect-under-reset over the ACBUS6->RESETn hotwire (see
#     tools/efr32-swd-reset.cfg): hold the core in reset (radio off), connect,
#     re-power the AP (dap init -- a pin reset clears CDBGPWRUPREQ), halt in the
#     brief post-reset window, then erase ONLY the app's vector sector (0x4000,
#     sector 8; 2KB pages). A single-sector erase is fast (~30 ms) and reliable.
#     On the next reset the Gecko bootloader (0x0-0x3FFF, untouched) finds no
#     valid app and parks in itself, where the radio NEVER initialises -> a
#     stable, deterministic radio-OFF state. NEVER erase sector 0: since the
#     bootloader landed (07-13) that is its first stage, and `program` of the
#     app image does not restore it -> permanent lockup (paid for 2026-10-07).
#
#   Phase 2 -- from that radio-off park, a plain halt + full program + verify
#     is reliable. `program` only writes the image sectors, so NVM3/creds at the
#     top of flash are PRESERVED -> a joined dial rejoins without re-pairing.
#
# Requires the ACBUS6 (FT2232 pin 33) -> EFR32 RESETn hotwire. For a radio-quiet
# (NO_NETWORK / idle) dial, plain tools/flash.sh is simpler and enough.
#
#   usage: tools/flash-reset.sh <image.s37|.hex|.bin>
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
IMG="${1:?usage: tools/flash-reset.sh <image.s37|.hex|.bin>}"
[ -f "$IMG" ] || { echo "no such image: $IMG" >&2; exit 1; }
mkdir -p "$ROOT/build"
BK="$ROOT/build/pre-flash-backup-$(date +%Y%m%d-%H%M%S).bin"

echo ">> Phase 1: connect-under-reset, erase app vector sector -> bootloader park (radio off)"
openocd -f "$ROOT/tools/efr32-swd-reset.cfg" \
  -c "init" \
  -c "adapter assert srst" \
  -c "sleep 150" \
  -c "adapter deassert srst" \
  -c "sleep 40" \
  -c "dap init" \
  -c "efm32.cpu arp_examine" \
  -c "halt" \
  -c "flash probe 0" \
  -c "flash erase_sector 0 8 8" \
  -c "reset run" \
  -c "shutdown"

sleep 1

echo ">> Phase 2: from radio-off bootloader park, backup + full program + verify"
openocd -f "$ROOT/tools/efr32-swd.cfg" \
  -c "halt" \
  -c "dump_image $BK 0x00000000 0x00040000" \
  -c "program $IMG verify" \
  -c "reset run" \
  -c "shutdown"
echo ">> done. pre-flash backup (post app-vector-sector erase): $BK"

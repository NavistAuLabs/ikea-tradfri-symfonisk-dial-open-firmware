#!/usr/bin/env bash
# Generate + build the dial's Gecko bootloader (firmware/bootloader/bootloader.slcp)
# and package the flashable image. Output:
#   build/bootloader/artifact/dial-bootloader-combined.s37   (first stage + CRC'd main)
# Flash it at 0x0 alongside the app (app links at 0x4000 — see firmware/build.sh).
#
# Post-generate config edits (slc generates board-less DEFAULTS; these carry the
# hardware truth and are applied idempotently — the generated config dir is
# gitignored, so THIS SCRIPT is the durable home for the values):
#   - SPI pins: USART1 MOSI=PD15 loc23 / MISO=PD14 loc21 / SCLK=PD13 loc19,
#     CS=PB11 manual GPIO — decoded from the stock bootloader's own init
#     (the stock flash dump @0x938, ROUTELOC0=0x13001715; docs/reference/hardware.md).
#   - Chip table: ONLY the ISSI IS25LQ020B (the ICC-A-1's 2 Mbit part) enabled.
#     The SDK default enables two OTHER chips and leaves ours at 0 — the JEDEC
#     probe then fails, storage info reads all-zero, and the app's
#     ota-storage-eeprom init ASSERT-LOOPS the whole device (paid 2026-07-13).
#
# Post-build runs Simplicity Commander (vendored: tools/commander-cli, from
# tools/SimplicityCommander-Mac.zip) because slc's POST_BUILD_EXE needs Studio.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
OUT="build/bootloader"
CMD="$ROOT/tools/commander-cli/Commander-cli.app/Contents/MacOS/commander-cli"
[ -x "$CMD" ] || { echo "ERROR: commander-cli missing — unzip tools/SimplicityCommander-Mac.zip (Commander-cli_osx_*.zip) to tools/commander-cli" >&2; exit 1; }

echo ">> generating $OUT from firmware/bootloader/bootloader.slcp"
tools/slc.sh generate \
  -p firmware/bootloader/bootloader.slcp \
  -d "$OUT" \
  --with EFR32MG1P132F256GM32 \
  -tlcn gcc -o makefile -np

echo ">> patching SDK: verifyErased yields to app-side armor (idempotent)"
# The flash programs UNRELIABLY on this unit (weak/refused programs — see
# the pre-PF3 finding "SPI flash programming is PHYSICALLY UNRELIABLE", docs/reference/hardware.md). Repair is
# NOR-legal reprogram-accumulation (failed bits are 1s pulled toward 0),
# but the driver's verifyErased refuses any write over non-FF territory
# (NEEDS_ERASE) which bricks the retry. The app-side wrap armor
# full-verifies EVERY write (dial_custom.c), so the guard is redundant on
# this product — make it permissive. SDK is gitignored: self-heals on
# clean clone, this script is the durable home.
python3 - <<'PYEOF'
p = "sdk/gecko_sdk/platform/bootloader/storage/spiflash/btl_storage_spiflash.c"
s = open(p).read()
OLD = """static bool verifyErased(uint32_t address, uint32_t len)
{
  waitUntilNotBusy();"""
NEW = """static bool verifyErased(uint32_t address, uint32_t len)
{
  // dial-fw: disabled (build-bootloader.sh) — app-side write armor verifies
  // every write and relies on NOR reprogram-accumulation for repair.
  (void)address; (void)len;
  waitUntilNotBusy();
  return true;
#if 0
  waitUntilNotBusy();"""
if "dial-fw: disabled" not in s:
    assert OLD in s, "verifyErased shape changed — repatch by hand"
    s = s.replace(OLD, NEW, 1)
    # close the #if 0 at the function's end: the original body ends with
    # "  spi_setCsInactive();\n  return true;\n}" — first occurrence after
    # our insertion point.
    idx = s.index("dial-fw: disabled")
    tail = s[idx:]
    end = "  spi_setCsInactive();\n  return true;\n}"
    assert end in tail, "verifyErased tail changed — repatch by hand"
    tail = tail.replace(end, end[:-1] + "#endif\n}", 1)
    s = s[:idx] + tail
    open(p, "w").write(s)
    print("  verifyErased: permissive (armor owns verification)")
else:
    print("  verifyErased already patched")
PYEOF

echo ">> applying hardware config (SPI pins + IS25LQ020B chip table)"
python3 - "$OUT" <<'EOF'
import re, sys
out = sys.argv[1]

p = f"{out}/config/btl_spi_controller_usart_driver_cfg.h"
s = open(p).read()
if "gpioPortD" not in s:
    start = s.index('// $[USART_SL_USART_EXTFLASH]')
    end = s.index('// [USART_SL_USART_EXTFLASH]$')
    block = """// $[USART_SL_USART_EXTFLASH]
// ICC-A-1 IS25LQ020B wiring — stock bootloader's own init, disasm-verified
// (docs/reference/hardware.md, 2026-07-13). CS is manual GPIO in this driver (no CSPEN), same as stock.
#define SL_USART_EXTFLASH_PERIPHERAL                   USART1
#define SL_USART_EXTFLASH_PERIPHERAL_NO                1
#define SL_USART_EXTFLASH_TX_PORT                      gpioPortD
#define SL_USART_EXTFLASH_TX_PIN                       15
#define SL_USART_EXTFLASH_TX_LOC                       23
#define SL_USART_EXTFLASH_RX_PORT                      gpioPortD
#define SL_USART_EXTFLASH_RX_PIN                       14
#define SL_USART_EXTFLASH_RX_LOC                       21
#define SL_USART_EXTFLASH_CLK_PORT                     gpioPortD
#define SL_USART_EXTFLASH_CLK_PIN                      13
#define SL_USART_EXTFLASH_CLK_LOC                      19
#define SL_USART_EXTFLASH_CS_PORT                      gpioPortB
#define SL_USART_EXTFLASH_CS_PIN                       11
#define SL_USART_EXTFLASH_CS_LOC                       0
"""
    open(p, 'w').write(s[:start] + block + s[end:])
    print("  SPI pins written")
else:
    print("  SPI pins already present")

# SPI clock: STOCK PARITY. The stock bootloader programs USART1 CLKDIV=0x900
# = HFPERCLK/20 ~= 0.95 MHz (disasm @0x998, 2026-07-13). The SDK default
# 6.4 MHz is 6.7x faster than what the OEM validated on this board, and at
# that speed the bus is marginal: writes/erases with long MOSI-low runs
# (zero-heavy payloads - GBL headers, zero padding) get silently dropped or
# garbled by the chip (measured: 38B of zeros never lands, counting pattern
# lands; partial garbage with phantom 1-bits on 16B zero writes). Every OTA
# download failed on exactly this class until the clock came down.
# Flash POWER: PF3 is the ICC-A-1's external-flash supply switch (docs/explanation/lessons.md
# M17). The stock bootloader drives it high in storage_customInit and
# disables it in storage_customShutdown (dump 0x1b52/0x1b5e). The SDK stub
# (btl_callbacks_stub.c) does exactly that for SL_EXTFLASH_HOLD_PORT/PIN, so
# defining the "hold" pin as PF3 gives stock parity without an SDK patch.
s = open(p).read()
if not re.search(r"^#define SL_EXTFLASH_HOLD_PORT", s, re.M):
    start = s.index('// $[GPIO_SL_EXTFLASH_HOLD]')
    end = s.index('// [GPIO_SL_EXTFLASH_HOLD]$')
    block = """// $[GPIO_SL_EXTFLASH_HOLD]
// ICC-A-1: PF3 = flash POWER (not a HOLD pin) — see build-bootloader.sh.
#define SL_EXTFLASH_HOLD_PORT                          gpioPortF
#define SL_EXTFLASH_HOLD_PIN                           3
"""
    open(p, 'w').write(s[:start] + block + s[end:])
    print("  flash power: PF3 via storage_customInit/Shutdown")
else:
    print("  flash power PF3 already present")

s = open(p).read()
s2 = re.sub(r"(#define SL_USART_EXTFLASH_FREQUENCY\s+)\d+", r"\g<1>1000000", s)
open(p, 'w').write(s2)
print("  SPI clock: 1 MHz (stock parity)" if s2 != s else "  SPI clock already 1 MHz")

p = f"{out}/config/btl_spiflash_storage_cfg.h"
s = open(p).read()
def setflag(s, name, val):
    return re.sub(rf"(#define {name}\s+)\d", rf"\g<1>{val}", s)
s = setflag(s, "BTL_STORAGE_SPIFLASH_ISSI_IS25LQ020B", 1)
# Replacement for the failing IS25LQ020B: MX25R8035FZUIH1 (8-USON 2x3 —
# caliper-confirmed on the decapped module 2026-07-14, pins on the 2mm
# side; standard USON-8 SPI NOR pinout matches U19). All candidates stay
# enabled: the JEDEC probe picks whichever chip is populated, so this
# bootloader works before AND after the rework. Slot config unchanged
# (first 256KB of whichever part).
s = setflag(s, "BTL_STORAGE_SPIFLASH_MACRONIX_MX25R6435F", 1)
s = setflag(s, "BTL_STORAGE_SPIFLASH_MACRONIX_MX25R8035F", 1)
s = setflag(s, "BTL_STORAGE_SPIFLASH_ADESTO_AT25SF041", 0)
s = setflag(s, "BTL_STORAGE_SPIFLASH_ISSI_IS25LQ040B", 0)
open(p, 'w').write(s)
print("  chip table: IS25LQ020B + MX25R6435F + MX25R8035F")
EOF

echo ">> building"
make -C "$OUT" -f dial-bootloader.Makefile -j8 ARM_GCC_DIR="$(mise where gcc-arm-none-eabi)" 2>&1 | grep -v "^Building\|^Linking" | tail -3 || true
[ -f "$OUT/build/debug/dial-bootloader.out" ] || { echo "BUILD FAILED" >&2; exit 1; }

echo ">> post-build (convert / crc / combine)"
mkdir -p "$OUT/artifact"
"$CMD" convert "$OUT/build/debug/dial-bootloader.out" -o "$OUT/artifact/dial-bootloader.s37" >/dev/null
"$CMD" convert "$OUT/artifact/dial-bootloader.s37" --crc -o "$OUT/artifact/dial-bootloader-crc.s37" >/dev/null
"$CMD" convert "$OUT/autogen/first_stage.s37" "$OUT/artifact/dial-bootloader-crc.s37" \
  -o "$OUT/artifact/dial-bootloader-combined.s37" >/dev/null
ls -la "$OUT/artifact/dial-bootloader-combined.s37"

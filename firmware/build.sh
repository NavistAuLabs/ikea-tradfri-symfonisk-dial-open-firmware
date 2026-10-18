#!/usr/bin/env bash
# Generate + build the dial encoder firmware from firmware/dial/dial.slcp.
#
# Reuses the proven board-less recipe:
#   - target part EFR32MG1P132F256GM32, no Silabs board definition
#   - iostream_rtt (the dial has no VCOM and SWO is unwired)
#   - strip LED/button/CLI stack + the app bootloader so it (a) fits 256 KB and
#     (b) links at FLASH ORIGIN=0x0 -> boots standalone, no bootloader needed
#
# Output: build/dial/dial.s37  (flash with tools/flash.sh build/dial/dial.s37)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

export STUDIO_ADAPTER_PACK_PATH="$ROOT/tools/zap-apack"   # ZAP (ZCL codegen)

# Idempotently inject project-specific ZCL cluster extensions into the SDK's
# sample-extensions.xml before ZAP codegen runs.  The SDK (sdk/) is gitignored
# so these extensions would otherwise evaporate on a clean clone.
# Source of truth: tools/zcl/*.xml  — injector: tools/apply-zcl-extensions.py
python3 "$ROOT/tools/apply-zcl-extensions.py" "$ROOT"

# SDK patch (idempotent, same spirit as the ZCL injection): slot_manager ships
# slot-manager-cli.c UNCONDITIONALLY, but it needs sl_cli.h — absent in our
# CLI-less build. Wrap it in the catalog guard Silabs forgot. The SDK is
# gitignored, so this self-heals on a clean clone.
python3 - "$ROOT" <<'PYEOF'
import sys
p = sys.argv[1] + "/sdk/gecko_sdk/util/plugin/slot-manager/slot-manager-cli.c"
s = open(p).read()
GUARD = "#include \"sl_component_catalog.h\"\n#if defined(SL_CATALOG_CLI_PRESENT)\n"
if not s.startswith(GUARD):
    open(p, "w").write(GUARD + s + "\n#endif // SL_CATALOG_CLI_PRESENT\n")
    print(">> patched slot-manager-cli.c with CLI catalog guard")
PYEOF

OUT="build/dial"
# slc generate PRESERVES files already in the gen dir (sources AND config) on
# regen. For sources we overlay after generate; for the .zap it must be fresh
# BEFORE generate (ZAP codegen runs during generate). Remove the stale copy so
# slc re-copies our edited firmware/dial/config/zcl/zcl_config.zap.
rm -f "$OUT/config/zcl/zcl_config.zap"
# Same preserve-trap for config headers driven by the .slcp `configuration:` block:
# slc keeps the stale generated copy on regen, so a changed override (e.g. the
# device type END->SLEEPY) silently does NOT apply. Remove the ones we override
# from the .slcp so they regenerate from the current values. (zigbee_device_config.h
# = SLI_ZIGBEE_PRIMARY_NETWORK_DEVICE_TYPE et al.)
rm -f "$OUT/config/zigbee_device_config.h"
rm -f "$OUT/config/end-device-support-config.h"  # slcp-overridden (long poll)
rm -f "$OUT/config/ota-client-policy-config.h"   # slcp-overridden (image type/version)
rm -f "$OUT/config/ota-storage-simple-eeprom-config.h"  # slcp-overridden (slot mode)
rm -f "$OUT/config/app_properties_config.h"          # slcp-overridden (GBL app version)
echo ">> generating $OUT from firmware/dial/dial.slcp"
# OTA campaign 2026-07-13: zigbee_application_bootloader is BACK IN (no longer
# in --without): the app now links at 0x4000 under the Gecko bootloader
# (build/bootloader dial-bootloader-combined.s37 at 0x0). Flash BOTH.
tools/slc.sh generate \
  -p firmware/dial/dial.slcp \
  -d "$OUT" \
  --with EFR32MG1P132F256GM32,iostream_rtt \
  --without simple_led,simple_button,cli,zigbee_core_cli,zigbee_zcl_cli,zigbee_debug_print \
  -tlcn gcc -o makefile -np

# OTA forensics (campaign step 1b): interpose every app->bootloader storage
# call with the dial_custom.c __wrap_* ring loggers (storage-write forensic
# ring; read with tools/hil/slothooks.py ring). dial.project.mak is generated
# (and slc PRESERVES it on regen), so inject idempotently here.
if ! grep -q -- "--wrap=bootloader_writeRawStorage" "$OUT/dial.project.mak"; then
  printf '\n# dial-fw OTA forensics (injected by firmware/build.sh)\nLD_FLAGS += -Wl,--wrap=bootloader_init -Wl,--wrap=bootloader_writeRawStorage -Wl,--wrap=bootloader_eraseRawStorage -Wl,--wrap=bootloader_writeStorage\n' >> "$OUT/dial.project.mak"
  echo ">> injected storage-forensics --wrap flags into dial.project.mak"
fi
# Dead-flash survival (dial_custom.c): OTA storage driver gates.
if ! grep -q -- "--wrap=bootloader_getStorageSlotInfo" "$OUT/dial.project.mak"; then
  printf '\n# dial-fw dead-flash survival (injected by firmware/build.sh)\nLD_FLAGS += -Wl,--wrap=emberAfOtaStorageDriverInitCallback -Wl,--wrap=emberAfOtaStorageDriverInvalidateImageCallback -Wl,--wrap=bootloader_getStorageSlotInfo\n' >> "$OUT/dial.project.mak"
  echo ">> injected dead-flash --wrap flags into dial.project.mak"
fi

# Overlay our authored sources into the gen dir. slc generate copies them on
# FIRST generation but then PRESERVES whatever is already there on regen — so
# edits to our .c/.h would silently not propagate (make would build the stale
# copy). Force-copy them every build. (Also covers the header, which slc never
# copies since it's reachable only via `include:`.)
cp firmware/dial/*.c firmware/dial/*.h "$OUT/"

echo ">> building"
# Pass the compiler explicitly: the generated Makefile's ARM_GCC_DIR_<OS> comes
# from slc's stored toolchain config, which came out empty on a Linux CI run.
make -C "$OUT" -f dial.Makefile -j8 ARM_GCC_DIR="$(mise where gcc-arm-none-eabi)"

echo ">> artifacts:"
ls -la "$OUT"/build/debug/*.s37 "$OUT"/build/debug/*.out 2>/dev/null || ls -la "$OUT"/build/*/*.s37 2>/dev/null

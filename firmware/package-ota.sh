#!/usr/bin/env bash
# Package the built app (build/dial/build/debug/dial.s37) as a zigbee2mqtt
# OTA artifact: GBL -> Zigbee OTA file + local index json.
#   build/ota/dial-v<semver>.ota
#   build/ota/index.json        (z2m ota.zigbee_ota_override_index_location)
# Version = root VERSION (semver); fileVersion = major<<24|minor<<16|patch<<8,
# which dial.slcp's FIRMWARE_VERSION must equal (pinned by test_t0_version.py).
# imageType is read from firmware/dial/dial.slcp.
# Run firmware/build.sh first; flash-or-OTA the result.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
CMD="$ROOT/tools/commander-cli/Commander-cli.app/Contents/MacOS/commander-cli"
[ -x "$CMD" ] || { echo "ERROR: commander-cli missing (see build-bootloader.sh header)" >&2; exit 1; }
S37=build/dial/build/debug/dial.s37
[ -f "$S37" ] || { echo "ERROR: no app image — run firmware/build.sh" >&2; exit 1; }

SEMVER=$(tr -d '[:space:]' < VERSION)
IFS=. read -r MAJ MIN PAT <<<"$SEMVER"
VER=$(( (MAJ<<24) | (MIN<<16) | (PAT<<8) ))
ITYPE=$(awk '/EMBER_AF_PLUGIN_OTA_CLIENT_POLICY_IMAGE_TYPE_ID/{getline; gsub(/[^0-9]/,"",$2); print $2}' firmware/dial/dial.slcp)
MANUF=4098   # 0x1002 — EMBER_AF_MANUFACTURER_CODE (zap default), what the OTA
             # client actually queries with (ota-client-policy.c uses the zap
             # code — verified against the generated zap-config.h 2026-07-13;
             # the 0xFC00 cluster uses the same code). The private imageType is
             # the collision guard; IKEA's public images use 0x117C.
[ -n "$VER" ] && [ -n "$ITYPE" ] || { echo "ERROR: version/imageType not found in dial.slcp" >&2; exit 1; }

# Guard: the s37 must be the build of THIS version (stale-image trap) — the
# policy config value is baked into the image; grep the generated header.
GENVER=$(grep -o "POLICY_FIRMWARE_VERSION   *[0-9]*" build/dial/config/ota-client-policy-config.h | grep -o "[0-9]*$")
[ "$GENVER" = "$VER" ] || { echo "ERROR: built image is version $GENVER but dial.slcp says $VER — rebuild first" >&2; exit 1; }

mkdir -p build/ota
GBL=build/ota/dial-v$SEMVER.gbl
OTA=build/ota/dial-v$SEMVER.ota
"$CMD" gbl create "$GBL" --app "$S37" --device EFR32MG1P132F256GM32 >/dev/null
"$CMD" ota create --type zigbee --upgrade-image "$GBL" \
  --firmware-version "$VER" --manufacturer-id "$MANUF" --image-type "$ITYPE" \
  --string "SYMFONISK Dial v$SEMVER" \
  -o "$OTA" >/dev/null
SIZE=$(stat -c%s "$OTA" 2>/dev/null || stat -f%z "$OTA")
# No modelId: the dial's Basic modelId follows its mode (E1744 in emulate,
# "SYMFONISK Dial Custom" in custom) and OTA must work in both. The private
# manuf+imageType pair the OTA client queries with is the match key.
python3 tools/make-ota-index.py "$OTA" --local -o build/ota/index.json
echo "packaged: $OTA (v$SEMVER = fileVersion $VER, manuf $MANUF, imageType $ITYPE, $SIZE bytes)"
echo "index:    build/ota/index.json"

# First-install image: bootloader (0x0) + app (0x4000) in one file, for SWD.
BL=build/bootloader/artifact/dial-bootloader-combined.s37
if [ -f "$BL" ]; then
  "$CMD" convert "$BL" "$S37" -o "build/ota/dial-swd-v$SEMVER.s37" >/dev/null
  echo "swd:      build/ota/dial-swd-v$SEMVER.s37"
fi


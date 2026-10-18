#!/usr/bin/env bash
# Package the built app as an OTA image that a STOCK IKEA dial will request:
# IKEA's OTA identity (manuf 0x117C, imageType 0x11CA — read from the stock
# app's version-info routine, a stock-firmware dump @0x2a1ee) with a
# file version above the dial's. The stock Gecko bootloader (1.4.2) enforces
# neither signature nor encryption (main table capabilities 0x100f0), so an
# unsigned GBL of our app is installable. After the takeover the dial runs our
# firmware and queries with OUR identity (package-ota.sh) from then on.
#
# The index entry is capped with maxFileVersion below 24.4.5 so units
# already on 24.4.5 never match — only older-firmware units are offered it.
# z2m answers unsolicited OTA queries with "no image"; nothing installs until
# an update is triggered for a specific device.
#   usage: firmware/package-ota-takeover.sh   (after firmware/build.sh)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
CMD="$ROOT/tools/commander-cli/Commander-cli.app/Contents/MacOS/commander-cli"
S37=build/dial/build/debug/dial.s37
[ -f "$S37" ] || { echo "ERROR: no app image — run firmware/build.sh" >&2; exit 1; }

IKEA_MANUF=4476          # 0x117C
IKEA_ITYPE=4554          # 0x11CA
TAKEOVER_VER=$((0x24040006))
MAX_FROM=$((${TAKEOVER_MAX_FROM:-0x24040004})) # default: only dials below 24.4.5

mkdir -p build/ota
GBL=build/ota/dial-takeover.gbl
OTA=build/ota/dial-takeover.ota
"$CMD" gbl create "$GBL" --app "$S37" --device EFR32MG1P132F256GM32 >/dev/null
"$CMD" ota create --type zigbee --upgrade-image "$GBL" \
  --firmware-version "$TAKEOVER_VER" --manufacturer-id "$IKEA_MANUF" \
  --image-type "$IKEA_ITYPE" --string "SYMFONISK Dial Custom takeover" \
  -o "$OTA" >/dev/null
SIZE=$(stat -c%s "$OTA" 2>/dev/null || stat -f%z "$OTA")
python3 - "$SIZE" "$TAKEOVER_VER" "$IKEA_MANUF" "$IKEA_ITYPE" "$MAX_FROM" <<'EOF'
import json, os, sys
size, ver, manuf, itype, maxfrom = map(int, sys.argv[1:])
p = "build/ota/index.json"
idx = [e for e in json.load(open(p)) if e.get("imageType") != itype] if os.path.exists(p) else []
idx.append({"url": "ota/dial-takeover.ota", "force": False, "fileVersion": ver,
            "fileSize": size, "manufacturerCode": manuf, "imageType": itype,
            "modelId": "SYMFONISK Sound Controller", "maxFileVersion": maxfrom})
json.dump(idx, open(p, "w"), indent=2)
open(p, "a").write("\n")
EOF
echo "packaged: $OTA (IKEA identity, version $(printf 0x%08x $TAKEOVER_VER), $SIZE bytes) -> build/ota/"

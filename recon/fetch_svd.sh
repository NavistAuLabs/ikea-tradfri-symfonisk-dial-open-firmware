#!/usr/bin/env bash
# Fetch the exact-part SVD for EFR32MG1P132F256GM32 (the dial's SoC).
# Authoritative source of register offsets + IRQ numbers; avoids the multi-GB SDK.
set -euo pipefail
DIR="$(cd "$(dirname "$0")" && pwd)/vendor"
mkdir -p "$DIR"
URL="https://raw.githubusercontent.com/cmsis-svd/cmsis-svd-data/main/data/SiliconLabs/Series1/EFR32MG1P/EFR32MG1P132F256GM32.svd"
curl -fsSL --max-time 60 "$URL" -o "$DIR/EFR32MG1P132F256GM32.svd"
echo "saved $DIR/EFR32MG1P132F256GM32.svd ($(wc -c < "$DIR/EFR32MG1P132F256GM32.svd") bytes)"

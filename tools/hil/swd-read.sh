#!/usr/bin/env bash
# Halt-read one or more firmware globals over SWD, then resume.
# Usage: swd-read.sh <sym1> [sym2 ...]
# Resolves each symbol's address from the ELF, reads a 32-bit word (mdw), resumes.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ELF="$ROOT/build/dial/build/debug/dial.out"
NM="arm-none-eabi-nm"

cmds=()
for sym in "$@"; do
  addr=$("$NM" "$ELF" | awk -v s="$sym" '$3==s {print $1}' | head -1)
  if [ -z "$addr" ]; then echo "SYMBOL NOT FOUND: $sym" >&2; continue; fi
  cmds+=(-c "echo \"$sym @0x$addr:\"" -c "mdw 0x$addr 1")
done

openocd -f "$ROOT/tools/efr32-swd.cfg" "${cmds[@]}" -c "resume" -c "shutdown" 2>&1 \
  | grep -E '@0x|0x[0-9a-f]{8}: ' || true

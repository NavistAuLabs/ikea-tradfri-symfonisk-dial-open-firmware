#!/usr/bin/env bash
# SWD-arm the firmware's inject_rotation feeder (bench bootstrap; no radio needed).
# Resolves symbol addresses from the CURRENT ELF — reflash before use.
# usage: swd-inject.sh <counts> <duration_ms> [delay_s]
#   delay_s: cold-start rig — arming wakes the dial; the delay (burned at the idle
#   backstop cadence, so approximate) lets it fall back to sleep before feeding.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
ELF="$ROOT/build/dial/build/debug/dial.out"
COUNTS=$1; MS=$2; DELAY_S=${3:-0}
TICKS=$(( MS / 15 )); [ $TICKS -lt 1 ] && TICKS=1
PER_X16=$(( COUNTS * 16 / TICKS ))
# millis-deadline delay (2026-07-09): exact regardless of tick cadence — the
# old tick countdown burned at warm 15ms cadence, so "cold" ran warm.
DELAY_MS=$(( DELAY_S * 1000 ))
addr() { nm "$ELF" | awk -v s="$1" '$3==s{print "0x"$1}'; }
A_PER=$(addr s_inj_per_tick_x16); A_ACC=$(addr s_inj_acc_x16)
A_CNT=$(addr s_inj_counts_rem);   A_TCK=$(addr s_inj_ticks_rem)
A_DLY=$(addr s_inj_delay_ms)
A_FST=$(addr g_inj_feed_start_ms); A_DMR=$(addr g_inj_deadline_mirror)
A_DDL=$(addr s_inj_deadline_ms)
[ -n "$A_PER" ] && [ -n "$A_CNT" ] && [ -n "$A_TCK" ] && [ -n "$A_DLY" ] || { echo "symbol resolution failed" >&2; exit 1; }
C16=$(( COUNTS & 0xFFFF )); P32=$(( PER_X16 & 0xFFFFFFFF ))
# Capture output AND exit status separately: the old `... | grep || echo armed`
# pipeline printed "armed:" whenever grep matched nothing — INCLUDING when
# openocd itself died (pipefail made the || catch the openocd failure).
out=$(openocd -f "$ROOT/tools/efr32-swd.cfg" \
  -c "init" -c "halt" \
  -c "mww $A_PER $P32" -c "mww $A_ACC 0" \
  -c "mwh $A_CNT $C16" -c "mww $A_DLY $DELAY_MS" \
  -c "mww $A_FST 0" -c "mww $A_DMR 0" -c "mww $A_DDL 0" \
  -c "mwh $A_TCK $TICKS" \
  -c "resume" -c "shutdown" 2>&1) || st=$?
st=${st:-0}
bad=$(grep -iE "error|fail" <<<"$out" | grep -v "libusb_detach_kernel_driver" || true)
if [ "$st" -ne 0 ] || [ -n "$bad" ]; then
  printf '%s\n' "$out" >&2
  echo "ARM FAILED (openocd exit $st)" >&2
  exit 1
fi
echo "armed: ${COUNTS} counts / ${MS}ms, delay ~${DELAY_S}s (per_x16=${PER_X16})"

#!/usr/bin/env python3
"""waketrace — read the firmware's wake-latency ring (B3.2 hand-path truth).

Each completed pair = (first nonzero count after >=2s silence, first rotation
frame submission that followed), both in DIAL millis — same clock, so the
LFRCO skew (docs/reference/hardware.md) cancels; the difference is the true app-path wake latency.
HALT-reads over SWD: never run during a feel test or alongside other OpenOCD.

Usage: waketrace.py            # dump completed pairs, newest last
"""
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ELF = REPO / "build/dial/build/debug/dial.out"
LEN = 8


def addr(sym):
    out = subprocess.run(["arm-none-eabi-nm", str(ELF)],
                         capture_output=True, text=True, check=True).stdout
    for line in out.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == sym:
            return int(parts[0], 16)
    sys.exit(f"symbol not found: {sym}")


def main():
    a_cnt = addr("g_wake_first_count_ms")
    a_snd = addr("g_wake_first_send_ms")
    a_wr = addr("g_wake_trace_wr")
    cmds = ["-c", "init", "-c", "halt"]
    for base in (a_cnt, a_snd, a_wr):
        n = LEN if base != a_wr else 1
        cmds += ["-c", f"mdw 0x{base:08x} {n}"]
    cmds += ["-c", "resume", "-c", "shutdown"]
    out = subprocess.run(["openocd", "-f", str(REPO / "tools/efr32-swd.cfg")]
                         + cmds, capture_output=True, text=True).stderr
    words = {}
    for line in out.splitlines():
        if ": " in line and line.strip().startswith("0x"):
            a, rest = line.split(":", 1)
            vals = [int(x, 16) for x in rest.split()]
            base = int(a.strip(), 16)
            for i, v in enumerate(vals):
                words[base + 4 * i] = v
    wr = words.get(a_wr)
    if wr is None:
        sys.exit(f"read failed:\n{out}")
    counts = [words.get(a_cnt + 4 * i, 0) for i in range(LEN)]
    sends = [words.get(a_snd + 4 * i, 0) for i in range(LEN)]
    n = min(wr, LEN)
    print(f"completed wakes: {wr} (showing last {n}, oldest first)")
    lats = []
    for k in range(wr - n, wr):
        i = k % LEN
        if sends[i] == 0 or counts[i] == 0:
            continue
        lat = (sends[i] - counts[i]) & 0xFFFFFFFF
        lats.append(lat)
        print(f"  wake #{k}: first_count={counts[i]} first_send={sends[i]} "
              f"latency={lat}ms")
    if lats:
        lats.sort()
        print(f"latencies ms: {lats}  median {lats[len(lats)//2]}")


if __name__ == "__main__":
    main()

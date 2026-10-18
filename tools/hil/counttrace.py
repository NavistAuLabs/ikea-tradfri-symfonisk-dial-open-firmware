#!/usr/bin/env python3
"""Count-trace reader: dump + analyze the firmware's g_count_trace ring
(1024 int8 per-input-tick encoder deltas, dial_action.c) over SWD.

The ring is the input-layer ground truth the injector cannot produce (real
detent bounce, grab rock, hand cadence — docs/reference/hardware.md). Reads
are HALT-reads: never run during a feel test / alongside another OpenOCD
session (docs/reference/hardware.md), and the ELF must match flash.

Usage:
  counttrace.py            # read over SWD, print analysis
  counttrace.py --raw F    # analyze a saved `mdb` dump instead (offline)
  counttrace.py --save F   # also write the ordered int8 samples as JSON
                           # (corpus material for firmware/dial/test/)

Encoder sign: CW = NEGATIVE counts (OVSQUAD, 125e9cc). Idle backstop ticks
append zeros at ~2/s — read soon after a session or it is overwritten.
"""
import argparse, json, re, subprocess, sys, os

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ELF = os.path.join(ROOT, "build/dial/build/debug/dial.out")
CFG = os.path.join(ROOT, "tools/efr32-swd.cfg")
LEN = 1024


def sym_addr(name):
    out = subprocess.run(["arm-none-eabi-nm", ELF], capture_output=True, text=True, check=True)
    for line in out.stdout.splitlines():
        parts = line.split()
        if len(parts) == 3 and parts[2] == name:
            return int(parts[0], 16)
    sys.exit(f"symbol not found: {name}")


def swd_read():
    a_tr, a_wr = sym_addr("g_count_trace"), sym_addr("g_count_trace_wr")
    r = subprocess.run(
        ["openocd", "-f", CFG,
         "-c", f"mdw 0x{a_wr:08x} 1", "-c", f"mdb 0x{a_tr:08x} {LEN}",
         "-c", "resume", "-c", "shutdown"],
        capture_output=True, text=True, timeout=30)
    return parse_dump(r.stdout + r.stderr, a_tr, a_wr)


def parse_dump(text, a_tr=None, a_wr=None):
    wr = None
    data = {}
    block_starts = []
    for m in re.finditer(r"0x([0-9a-f]{8}):((?: [0-9a-f]{2}){1,32})", text):
        addr = int(m.group(1), 16)
        pairs = m.group(2).split()
        if len(pairs) >= 16:            # a real mdb byte line, not an mdw word
            block_starts.append(addr)
        for i, b in enumerate(pairs):
            data[addr + i] = int(b, 16)
    for m in re.finditer(r"0x([0-9a-f]{8}): ([0-9a-f]{8})\b", text):
        if a_wr is None or int(m.group(1), 16) == a_wr:
            wr = int(m.group(2), 16)
    if a_tr is None:
        a_tr = min(block_starts) if block_starts else 0
    raw = [data.get(a_tr + i, 0) for i in range(LEN)]
    signed = [b - 256 if b > 127 else b for b in raw]
    if wr is None:
        sys.exit("write index not found in dump")
    # ring order: oldest = wr % LEN
    start = wr % LEN
    ordered = signed[start:] + signed[:start]
    return wr, ordered


def analyze(wr, ordered):
    n = len(ordered)
    # trailing idle zeros = post-session backstop ticks
    tail0 = 0
    for v in reversed(ordered):
        if v != 0:
            break
        tail0 += 1
    live = ordered[: n - tail0]
    nz = [v for v in live if v != 0]
    print(f"writes total {wr}; ring {n}; trailing idle zeros {tail0}; "
          f"live window {len(live)} ticks, {len(nz)} nonzero")
    if not nz:
        return
    neg = sum(-v for v in nz if v < 0)
    pos = sum(v for v in nz if v > 0)
    print(f"CW counts (neg): {neg}   CCW counts (pos): {pos}   net |{neg - pos}|")
    from collections import Counter
    print("per-tick magnitude histogram:", dict(sorted(Counter(nz).items())))
    # bounce runs: sign runs within the live window (zeros break nothing —
    # they are time, not motion)
    runs = []
    cur_sign, cur_sum = 0, 0
    for v in nz:
        s = 1 if v > 0 else -1
        if s == cur_sign:
            cur_sum += v
        else:
            if cur_sign != 0:
                runs.append(cur_sum)
            cur_sign, cur_sum = s, v
    runs.append(cur_sum)
    print(f"sign runs ({len(runs)}):", runs)
    dominant = -1 if neg >= pos else 1
    wrongway = [r for r in runs if (r > 0) == (dominant < 0)]
    if wrongway:
        print(f"counter-rotation events: {len(wrongway)}, magnitudes "
              f"{sorted(abs(x) for x in wrongway)} (max {max(abs(x) for x in wrongway)})")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--raw", help="analyze a saved openocd dump instead of SWD")
    ap.add_argument("--save", help="write ordered signed samples as JSON")
    a = ap.parse_args()
    if a.raw:
        wr, ordered = parse_dump(open(a.raw).read())
    else:
        wr, ordered = swd_read()
    if a.save:
        json.dump({"wr": wr, "samples": ordered}, open(a.save, "w"))
        print(f"saved -> {a.save}")
    analyze(wr, ordered)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""slothooks — drive the firmware's SWD slot-forensics hooks (OTA campaign).

The hooks live in dial_custom.c (g_slotver_* / g_slotread_* / g_slotwrite_*)
and run in the input tick; this driver pokes them over openocd and reads
results back. Built for the OTA storage-write investigation (
2026-07-13: downloads land byte-perfect minus ~40B holes at 4KB sector
starts; app-context SPI access shows DPD-class unreliability).

HARD-WON RULES (each was paid for on 2026-07-13):
  - ALWAYS sentinel-fill the shared buffer before a read and VERIFY the
    hook's state flag reached DONE before trusting the buffer — a hook that
    silently didn't run leaves STALE bytes that masquerade as flash content
    (this poisoned an hour of forensics: "vanished writes" that were stale
    reads).
  - A write status of 0 does NOT prove the bytes landed while the DPD class
    is open — read back through a verified read.
  - writes to non-erased bytes are refused ATOMICALLY (NEEDS_ERASE) — write
    exactly the erased extent, never pad into written territory.
  - After heavy hook traffic the storage stack can wedge (device detection
    fails, all writes refused; survives app reset) — power-cycle territory.
  - Never run alongside another OpenOCD session or during OTA downloads.

Usage:
  slothooks.py verify                 # run bootloader validation on slot 0
  slothooks.py read <off> [n]         # verified read (default 16 bytes)
  slothooks.py write <off> <hexbytes> # write (target must be erased)
  slothooks.py erase <sector_off>     # 4KB sector erase (len=0xEEEE magic)
  slothooks.py erasechip              # FULL-CHIP erase (len=0xCCCC magic)
  slothooks.py writeslot <off> <hex>  # UNCHUNKED write (slot path, no armor)
  slothooks.py sr                     # raw status read: SR(05h) | FR(48h)<<8
  slothooks.py flashreset             # flash software reset (66h + 99h)
  slothooks.py resume                 # erase/program resume (7Ah + 30h)
  slothooks.py diff <file> <off> [n]  # read slot @off, diff vs file @off
  slothooks.py ring                   # dump the storage-write forensic ring
  slothooks.py ring clear             # zero the ring indices + counters
"""
import struct
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
ELF = REPO / "build/dial/build/debug/dial.out"
CFG = REPO / "tools/efr32-swd.cfg"


def addrs():
    out = subprocess.run(["arm-none-eabi-nm", str(ELF)], capture_output=True,
                         text=True, check=True).stdout
    table = {}
    for line in out.splitlines():
        p = line.split()
        if len(p) == 3 and p[2].startswith(("g_slotver_", "g_slotread_",
                                            "g_slotwrite_", "g_sring_")):
            table[p[2]] = int(p[0], 16)
    return table


A = None


def oo(*cmds, timeout=90):
    args = ["openocd", "-f", str(CFG), "-c", "init", "-c", "halt"]
    for c in cmds:
        args += ["-c", c]
    args += ["-c", "resume", "-c", "shutdown"]
    r = subprocess.run(args, capture_output=True, text=True, timeout=timeout)
    return r.stderr


def r32(sym):
    a = A[sym]
    out = oo(f"mdw 0x{a:08x} 1")
    for line in out.splitlines():
        if line.strip().startswith(f"0x{a:08x}"):
            return int(line.split(":")[1].split()[0], 16)
    sys.exit(f"read of {sym} failed:\n{out}")


def verified_read(off, n=16):
    buf = A["g_slotread_buf"]
    oo(*([f"mwb 0x{buf + i:08x} 0xEE" for i in range(n)]
         + [f"mww 0x{A['g_slotread_state']:08x} 0",
            f"mww 0x{A['g_slotread_off']:08x} {off}",
            f"mww 0x{A['g_slotread_go']:08x} 1"]))
    for _ in range(12):
        time.sleep(2)
        if r32("g_slotread_state") == 2:
            break
    else:
        sys.exit("read hook never ran (12 polls) — device wedged/asleep?")
    out = oo(f"mdb 0x{buf:08x} {n}")
    data = []
    for line in out.splitlines():
        if line.strip().startswith("0x2"):
            data += [int(x, 16) for x in line.split(":")[1].split()]
    return bytes(data[:n])


def write(off, data, unchunked=False):
    buf = A["g_slotread_buf"]
    if len(data) > 64:
        sys.exit("max 64 bytes per write")
    length = len(data) | (0x4000 if unchunked else 0)
    oo(*[f"mwb 0x{buf + i:08x} 0x{b:02x}" for i, b in enumerate(data)])
    oo(f"mww 0x{A['g_slotwrite_status']:08x} 0x7777",
       f"mww 0x{A['g_slotwrite_off']:08x} {off}",
       f"mww 0x{A['g_slotwrite_len']:08x} {length}",
       f"mww 0x{A['g_slotwrite_go']:08x} 1")
    time.sleep(3)
    return r32("g_slotwrite_status")


def read_block(addr, n):
    out = oo(f"mdb 0x{addr:08x} {n}")
    data = []
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("0x2") and ":" in s:
            data += [int(x, 16) for x in s.split(":")[1].split()]
    if len(data) < n:
        sys.exit(f"short memory dump: {len(data)}/{n} bytes @0x{addr:08x}")
    return bytes(data[:n])


# --- storage-write forensic ring (dial_custom.c sring_*) -------------------
SRING_EV_SIZE = 12
SRING_HEAD_N = 96
SRING_ANOM_N = 160
SRING_OPS = {1: "writeRaw", 2: "eraseRaw", 3: "init", 4: "writeSlot"}
SRING_FLAGS = {0x10: "busy-at-entry", 0x20: "READBACK-DIFF", 0x40: "readback-skip"}


def sring_decode(raw, count):
    """Decode `count` consecutive 12-byte sring_ev_t records (little-endian).

    Returns dicts: ms, off, len, op (name), flags (list), st (unpacked to the
    approximate BOOTLOADER_ERROR code: 0x41 -> 0x0401; 0 = OK).
    """
    evs = []
    for i in range(count):
        ms, off, ln, opfl, st = struct.unpack_from("<IIHBB", raw, i * SRING_EV_SIZE)
        evs.append({
            "ms": ms, "off": off, "len": ln,
            "op": SRING_OPS.get(opfl & 0x0F, f"op{opfl & 0x0F}"),
            "flags": [n for b, n in SRING_FLAGS.items() if opfl & b],
            "st": ((st >> 4) << 8) | (st & 0x0F),
        })
    return evs


def sring_print(evs, t0):
    for e in evs:
        flags = (" " + ",".join(e["flags"])) if e["flags"] else ""
        st = "OK" if e["st"] == 0 else f"st~0x{e['st']:04x}"
        print(f"  +{e['ms'] - t0:>8}ms {e['op']:<9} off 0x{e['off']:06x} "
              f"len {e['len']:>5} {st}{flags}")


def ring_cmd(clear=False):
    if clear:
        oo(*[f"mww 0x{A[s]:08x} 0" for s in
             ("g_sring_head_n", "g_sring_anom_i", "g_sring_w_total",
              "g_sring_e_total", "g_sring_i_total", "g_sring_diff_total",
              "g_sring_busy_total", "g_sring_retry_total",
              "g_sring_heal_total", "g_sring_giveup_total",
              "g_sring_last_err")])
        print("ring cleared (head_n, anom_i, counters zeroed)")
        return
    head_n = r32("g_sring_head_n")
    anom_i = r32("g_sring_anom_i")
    totals = {s: r32(f"g_sring_{s}") for s in
              ("w_total", "e_total", "i_total", "diff_total", "busy_total",
               "retry_total", "heal_total", "giveup_total")}
    last_err = r32("g_sring_last_err")
    print(f"writes {totals['w_total']}  erases {totals['e_total']}  "
          f"inits {totals['i_total']}  readback-diffs {totals['diff_total']}  "
          f"busy-at-entry {totals['busy_total']}  "
          f"retries {totals['retry_total']}  heals {totals['heal_total']}  "
          f"giveups {totals['giveup_total']}  "
          f"last_err 0x{last_err:x}")
    head_n_clamped = min(head_n, SRING_HEAD_N)
    head = sring_decode(
        read_block(A["g_sring_head"], head_n_clamped * SRING_EV_SIZE),
        head_n_clamped) if head_n_clamped else []
    t0 = head[0]["ms"] if head else 0
    print(f"head log ({head_n_clamped} events, t0 = boot-relative ms {t0}):")
    sring_print(head, t0)
    n = min(anom_i, SRING_ANOM_N)
    if n:
        raw = read_block(A["g_sring_anom"], SRING_ANOM_N * SRING_EV_SIZE)
        evs = sring_decode(raw, SRING_ANOM_N)
        if anom_i <= SRING_ANOM_N:
            evs = evs[:anom_i]
        else:  # ring wrapped: oldest entry sits at the write index
            start = anom_i % SRING_ANOM_N
            evs = evs[start:] + evs[:start]
            print(f"anomaly ring WRAPPED: {anom_i - SRING_ANOM_N} oldest dropped")
        print(f"anomaly ring ({len(evs)} of {anom_i} total):")
        sring_print(evs, t0)
    else:
        print("anomaly ring: empty")


def main():
    global A
    A = addrs()
    if not A:
        sys.exit("no hook symbols in ELF — build with the forensic hooks")
    cmd = sys.argv[1] if len(sys.argv) > 1 else "help"
    if cmd == "verify":
        oo(f"mww 0x{A['g_slotver_state']:08x} 0",
           f"mww 0x{A['g_slotver_go']:08x} 1")
        while r32("g_slotver_state") != 2:
            time.sleep(4)
        print(f"validation status 0x{r32('g_slotver_status'):x} "
              f"iters {r32('g_slotver_iters')} (0=valid image)")
    elif cmd == "read":
        off = int(sys.argv[2], 0)
        n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 16
        print(verified_read(off, n).hex(" "))
    elif cmd == "write":
        off = int(sys.argv[2], 0)
        data = bytes.fromhex(sys.argv[3])
        st = write(off, data)
        back = verified_read(off, len(data))
        print(f"status 0x{st:x}; readback {'MATCHES' if back == data else 'DIFFERS: ' + back.hex(' ')}")
    elif cmd == "erase":
        off = int(sys.argv[2], 0)
        oo(f"mww 0x{A['g_slotwrite_status']:08x} 0x7777",
           f"mww 0x{A['g_slotwrite_off']:08x} {off}",
           f"mww 0x{A['g_slotwrite_len']:08x} 0xEEEE",
           f"mww 0x{A['g_slotwrite_go']:08x} 1")
        time.sleep(4)
        print(f"erase status 0x{r32('g_slotwrite_status'):x}")
    elif cmd == "erasechip":
        oo(f"mww 0x{A['g_slotwrite_status']:08x} 0x7777",
           f"mww 0x{A['g_slotwrite_off']:08x} 0",
           f"mww 0x{A['g_slotwrite_len']:08x} 0xCCCC",
           f"mww 0x{A['g_slotwrite_go']:08x} 1")
        time.sleep(8)  # full-chip erase spec max ~2s + margin
        print(f"chip-erase status 0x{r32('g_slotwrite_status'):x}")
    elif cmd in ("sr", "flashreset", "resume"):
        magic = {"sr": 0x5050, "flashreset": 0x9999, "resume": 0x7A7A}[cmd]
        oo(f"mww 0x{A['g_slotwrite_status']:08x} 0x7777",
           f"mww 0x{A['g_slotwrite_len']:08x} 0x{magic:04x}",
           f"mww 0x{A['g_slotwrite_go']:08x} 1")
        time.sleep(2)
        v = r32("g_slotwrite_status")
        if cmd == "sr":
            print(f"SR=0x{v & 0xFF:02x} FR=0x{(v >> 8) & 0xFF:02x}  "
                  f"(SR: WIP={v & 1} WEL={(v >> 1) & 1} BP={(v >> 2) & 0xF} "
                  f"QE={(v >> 6) & 1} SRWD={(v >> 7) & 1})")
        else:
            print(f"{cmd} issued (status 0x{v:x})")
    elif cmd == "writeslot":
        off = int(sys.argv[2], 0)
        data = bytes.fromhex(sys.argv[3])
        st = write(off, data, unchunked=True)
        back = verified_read(off, len(data))
        print(f"status 0x{st:x}; readback {'MATCHES' if back == data else 'DIFFERS: ' + back.hex(' ')}")
    elif cmd == "diff":
        ref = open(sys.argv[2], "rb").read()
        off = int(sys.argv[3], 0)
        n = int(sys.argv[4], 0) if len(sys.argv) > 4 else 16
        got = verified_read(off, n)
        want = ref[off:off + n]
        print("slot:", got.hex(" "))
        print("file:", want.hex(" "))
        print("MATCH" if got == want else "DIFFERS")
    elif cmd == "ring":
        ring_cmd(clear=(len(sys.argv) > 2 and sys.argv[2] == "clear"))
    else:
        print(__doc__)


if __name__ == "__main__":
    main()

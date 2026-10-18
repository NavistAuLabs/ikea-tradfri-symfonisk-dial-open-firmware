#!/usr/bin/env python3
"""Live PCNT fast-spin diagnostic over OpenOCD (target halted).

Actions:
  settop   : set TOP=0xFFFF so CNT accumulates; clear IF; print CTRL/CNT baseline
  snap     : print CNT, STATUS.DIR, IF (raw + decoded), then clear IF
  filtoff  : clear CTRL.FILT (bit3); print CTRL
  filton   : set   CTRL.FILT (bit3); print CTRL
  restore  : reset run (reboots fw -> PCNT re-inits to stock TOP=0 config)

Usage: uv run python recon/live_pcnt_diag.py <action>
"""
import socket, sys

CTRL, CMD, STATUS, CNT = 0x4004e000, 0x4004e004, 0x4004e008, 0x4004e00c
TOP, IF, IFC, SYNCBUSY = 0x4004e010, 0x4004e018, 0x4004e020, 0x4004e044
SEP = b"\x1a"
s = socket.create_connection(("127.0.0.1", 6666), timeout=5)
buf = b""

def cmd(t):
    global buf
    s.sendall(t.encode() + SEP)
    while SEP not in buf:
        c = s.recv(4096)
        if not c:
            raise RuntimeError("closed")
        buf += c
    line, _, buf = buf.partition(SEP)
    return line.decode(errors="replace").strip()

def rd(a):
    return int(cmd(f"read_memory 0x{a:08x} 32 1").split()[0], 0)

def wr(a, v):
    cmd(f"mww 0x{a:08x} 0x{v:08x}")

def sync():
    for _ in range(1000):
        if rd(SYNCBUSY) == 0:
            return

def snap(tag=""):
    cnt, st, iff = rd(CNT), rd(STATUS), rd(IF)
    dirbit = st & 1
    flags = []
    for b, n in ((0, "UF"), (1, "OF"), (2, "DIRCNG"), (3, "AUXOF")):
        if iff & (1 << b):
            flags.append(n)
    print(f"{tag:10} CNT=0x{cnt:04x} ({cnt:5d})  DIR={'down' if dirbit else 'up'}  "
          f"IF=0x{iff:x} [{','.join(flags) or '-'}]")
    return cnt

action = sys.argv[1] if len(sys.argv) > 1 else "snap"
cmd("halt")
if action == "settop":
    TOPB = 0x4004e014
    wr(TOPB, 0xFFFF); sync()   # TOPB loads into TOP on the next over/underflow
    wr(IFC, 0xF)
    print(f"CTRL=0x{rd(CTRL):08x}  TOP=0x{rd(TOP):04x}  TOPB=0x{rd(TOPB):04x}  "
          f"(TOP updates to 0xffff after one edge)")
    snap("baseline")
elif action == "snap":
    snap("snap")
    wr(IFC, 0xF)  # clear flags so next round is fresh
elif action == "filtoff":
    wr(CTRL, rd(CTRL) & ~0x8); sync()
    print(f"FILT off -> CTRL=0x{rd(CTRL):08x}")
elif action == "filton":
    wr(CTRL, rd(CTRL) | 0x8); sync()
    print(f"FILT on -> CTRL=0x{rd(CTRL):08x}")
elif action == "restore":
    cmd("reset run")
    print("reset run issued — fw rebooted, PCNT re-init to stock")
else:
    print("unknown action", action)

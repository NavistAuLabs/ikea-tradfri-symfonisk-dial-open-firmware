#!/usr/bin/env python3
"""Read GPIO external-interrupt config live (target halted) to decide whether
the encoder (PA0/PA1) is interrupt-driven or polled."""
import socket
SEP = b"\x1a"
s = socket.create_connection(("127.0.0.1", 6666), timeout=5)
buf = b""

def cmd(text):
    global buf
    s.sendall(text.encode() + SEP)
    while SEP not in buf:
        c = s.recv(4096)
        if not c:
            raise RuntimeError("closed")
        buf += c
    line, _, buf = buf.partition(SEP)
    return line.decode(errors="replace").strip()

def rd(addr):
    return int(cmd(f"read_memory 0x{addr:08x} 32 1").split()[0], 0)

cmd("halt")
REGS = {
    "EXTIPSELL":   0x4000a400,
    "EXTIPSELH":   0x4000a404,
    "EXTIPINSELL": 0x4000a408,
    "EXTIPINSELH": 0x4000a40c,
    "EXTIRISE":    0x4000a410,
    "EXTIFALL":    0x4000a414,
    "EXTILEVEL":   0x4000a418,
    "IF":          0x4000a41c,
    "IEN":         0x4000a428,
    "PA_DIN":      0x4000a01c,
    "PB_DIN":      0x4000a04c,
    "PA_MODEL":    0x4000a004,   # pin mode for PA0..PA7 (4 bits each)
    "PB_MODEH":    0x4000a038,   # pin mode for PB8..PB15 (PB13 button)
}
vals = {n: rd(a) for n, a in REGS.items()}
for n, v in vals.items():
    print(f"{n:12} = 0x{v:08x}  (0b{v:032b})")

print("\n-- decode external interrupt lines (port for each EXTI line) --")
ports = "ABCDEFGH"
pselL, pselH = vals["EXTIPSELL"], vals["EXTIPSELH"]
pinL, pinH = vals["EXTIPINSELL"], vals["EXTIPINSELH"]
rise, fall, ien = vals["EXTIRISE"], vals["EXTIFALL"], vals["IEN"]
for line in range(16):
    if line < 8:
        port_sel = (pselL >> (line*4)) & 0xF
        pin_grp  = (pinL  >> (line*4)) & 0x3
    else:
        port_sel = (pselH >> ((line-8)*4)) & 0xF
        pin_grp  = (pinH  >> ((line-8)*4)) & 0x3
    en = (ien >> line) & 1
    r = (rise >> line) & 1
    f = (fall >> line) & 1
    # pin within group: lines 0-3 -> pins 0-3, 4-7 -> 4-7, etc; group base = (line & ~3)
    pin = (line & ~3) + pin_grp
    if en or r or f:
        pl = ports[port_sel] if port_sel < len(ports) else f"?{port_sel}"
        print(f"EXTI{line:<2} port=P{pl} pin={pin}  IEN={en} RISE={r} FALL={f}")

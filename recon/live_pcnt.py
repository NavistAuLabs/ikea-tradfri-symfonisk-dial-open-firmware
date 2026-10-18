#!/usr/bin/env python3
"""Settle it: is PCNT0 actually configured/counting the encoder? Read live.

Parses PCNT0 register map from the SVD (authoritative offsets), then reads every
PCNT0 register over SWD (target halted). Also reads the CMU clock-enable regs and
the GPIO PCNT route, to tell whether PCNT0 is even clocked/routed.
"""
import socket, xml.etree.ElementTree as ET
from pathlib import Path

# --- PCNT0 + relevant register addresses from the SVD ---
svd = Path("recon/vendor/EFR32MG1P132F256GM32.svd")
root = ET.parse(svd).getroot()
addrs = {}            # "PCNT0.CTRL" -> abs addr
cmu = {}
gpio_route = {}
for p in root.iter("peripheral"):
    name = p.findtext("name")
    base = int(p.findtext("baseAddress"), 0)
    regs = p.find("registers")
    if regs is None:
        continue
    if name == "PCNT0":
        for r in regs.findall("register"):
            addrs[f"PCNT0.{r.findtext('name')}"] = base + int(r.findtext("addressOffset"), 0)
    elif name == "CMU":
        for r in regs.findall("register"):
            rn = r.findtext("name")
            if rn in ("HFBUSCLKEN0", "HFPERCLKEN0", "LFACLKEN0", "STATUS"):
                cmu[f"CMU.{rn}"] = base + int(r.findtext("addressOffset"), 0)
    elif name == "GPIO":
        for r in regs.findall("register"):
            rn = r.findtext("name")
            if rn and ("PCNT" in rn or "ROUTE" in rn):
                gpio_route[f"GPIO.{rn}"] = base + int(r.findtext("addressOffset"), 0)

# --- read them live ---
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

cmd("halt")
print("=== PCNT0 registers ===")
for n in sorted(addrs):
    print(f"{n:18} @0x{addrs[n]:08x} = 0x{rd(addrs[n]):08x}")
print("\n=== CMU clock-enable (is PCNT0 even clocked?) ===")
for n in sorted(cmu):
    print(f"{n:18} @0x{cmu[n]:08x} = 0x{rd(cmu[n]):08x}")
print("\n=== GPIO PCNT route regs ===")
for n in sorted(gpio_route):
    print(f"{n:18} @0x{gpio_route[n]:08x} = 0x{rd(gpio_route[n]):08x}")

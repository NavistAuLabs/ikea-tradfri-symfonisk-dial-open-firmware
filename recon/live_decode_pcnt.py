#!/usr/bin/env python3
"""Authoritatively decode the live PCNT0 config using SVD field defs.

Live values already read:
  PCNT0.CTRL=0x300b  ROUTELOC0=0x0  INPUT=0x0  STATUS=0x1  IF=0xf  IEN=0x3  TOP=0
Confirms (a) CTRL.MODE enum, (b) what S0IN/S1IN LOC0 route to (expect PA0/PA1).
"""
import xml.etree.ElementTree as ET
from pathlib import Path

svd = Path("recon/vendor/EFR32MG1P132F256GM32.svd")
root = ET.parse(svd).getroot()

LIVE = {"CTRL": 0x300b, "ROUTELOC0": 0x0, "INPUT": 0x0, "STATUS": 0x1,
        "IF": 0xf, "IEN": 0x3}

def fields(peri, reg):
    for p in root.iter("peripheral"):
        if p.findtext("name") != peri:
            continue
        for r in p.iter("register"):
            if r.findtext("name") != reg:
                continue
            for f in r.iter("field"):
                name = f.findtext("name")
                off = int(f.findtext("bitOffset"))
                width = int(f.findtext("bitWidth"))
                enums = {}
                for ev in f.iter("enumeratedValue"):
                    en = ev.findtext("name")
                    val = ev.findtext("value")
                    if val is not None:
                        enums[int(val, 0)] = en
                yield name, off, width, enums

def decode(reg, live):
    print(f"\n=== PCNT0.{reg} = 0x{live:08x} ===")
    for name, off, width, enums in fields("PCNT0", reg):
        v = (live >> off) & ((1 << width) - 1)
        tag = f" = {enums[v]}" if v in enums else ""
        if v or enums:
            print(f"  [{off+width-1}:{off}] {name:14} = {v}{tag}")

for reg in ("CTRL", "ROUTELOC0", "INPUT", "STATUS", "IF", "IEN"):
    decode(reg, LIVE[reg])

# also list ALL enumerated values for the two LOC fields so we see what LOC0 means
print("\n=== PCNT0.ROUTELOC0 S0IN/S1IN location options (LOC0 = pin used) ===")
for name, off, width, enums in fields("PCNT0", "ROUTELOC0"):
    print(f"  field {name} [{off+width-1}:{off}]:")
    for k in sorted(enums):
        print(f"     {k}: {enums[k]}")

#!/usr/bin/env python3
"""Parse the EFR32MG1P SVD into the handful of constants recon needs.

Emits recon/efr32_regs.json with:
  gpio_din:   {port_letter: abs_addr}  for every P?_DIN
  gpio_model: {port_letter: abs_addr}  for every P?_MODEL
  gpio_modeh: {port_letter: abs_addr}  for every P?_MODEH
  gpio_irq:   {"GPIO_EVEN": n, "GPIO_ODD": n}
  pcnt_base:  {peripheral_name: base_addr}   e.g. {"PCNT0": 0x...}
All addresses authoritative from the vendor SVD — nothing hardcoded.
"""
import json, re, sys, xml.etree.ElementTree as ET
from pathlib import Path

SVD = Path(__file__).parent / "vendor" / "EFR32MG1P132F256GM32.svd"

def reg_iter(periph):
    """Yield (name, abs_offset_within_peripheral) for all registers,
    descending into <cluster> and adding the cluster addressOffset."""
    def walk(node, base):
        for cl in node.findall("cluster"):
            off = int(cl.findtext("addressOffset"), 0)
            walk(cl, base + off)
        for reg in node.findall("register"):
            off = int(reg.findtext("addressOffset"), 0)
            yield reg.findtext("name"), base + off
        regs = node.find("registers")
        if regs is not None:
            yield from walk(regs, base)
    yield from walk(periph, 0)

def main():
    root = ET.parse(SVD).getroot()
    out = {"gpio_din": {}, "gpio_model": {}, "gpio_modeh": {},
           "gpio_irq": {}, "pcnt_base": {}}
    for p in root.iter("peripheral"):
        name = p.findtext("name")
        base = int(p.findtext("baseAddress"), 0)
        if name == "GPIO":
            for rn, off in reg_iter(p):
                m = re.fullmatch(r"P([A-F])_(DIN|MODEL|MODEH)", rn or "")
                if m:
                    port, kind = m.group(1), m.group(2).lower()
                    out[f"gpio_{kind}"][port] = base + off
            for it in p.findall("interrupt"):
                out["gpio_irq"][it.findtext("name")] = int(it.findtext("value"))
        if name and name.startswith("PCNT"):
            out["pcnt_base"][name] = base
    assert out["gpio_din"], "no P?_DIN registers parsed — SVD shape changed"
    assert {"GPIO_EVEN", "GPIO_ODD"} <= set(out["gpio_irq"]), out["gpio_irq"]
    serializable = {
        "gpio_din":   {p: hex(a) for p, a in out["gpio_din"].items()},
        "gpio_model": {p: hex(a) for p, a in out["gpio_model"].items()},
        "gpio_modeh": {p: hex(a) for p, a in out["gpio_modeh"].items()},
        "gpio_irq":   out["gpio_irq"],
        "pcnt_base":  {n: hex(a) for n, a in out["pcnt_base"].items()},
    }
    dst = Path(__file__).parent / "efr32_regs.json"
    text = json.dumps(serializable, indent=2)
    dst.write_text(text)
    print(text)

if __name__ == "__main__":
    main()

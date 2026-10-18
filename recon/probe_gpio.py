#!/usr/bin/env python3
"""Prong 1: identify encoder A/B + button GPIOs empirically.

Connects to OpenOCD's Tcl-RPC (:6666), resumes the (already-booted) stock
firmware so the encoder pins keep their configured input mode, then polls every
GPIO port's DIN register. Prints each DIN *bit change* as
  HH:MM:SS  P<port><pin>  old->new
so hand-rotating the dial reveals the two quadrature pins, and pressing the
button reveals the button pin. DIN reflects live pad state via background AHB
access — no halt/SWO/trace needed.

Usage:
  uv run python recon/probe_gpio.py            # poll until Ctrl-C / SIGTERM
"""
import json, socket, sys, time
from pathlib import Path

RPC = ("127.0.0.1", 6666)
SEP = b"\x1a"  # OpenOCD Tcl-RPC command terminator
SWD_PINS = {("F", 0), ("F", 1), ("F", 2)}  # SWCLK/SWDIO/SWO — ignore


class Ocd:
    def __init__(self):
        self.s = socket.create_connection(RPC, timeout=5)
        self.buf = b""

    def cmd(self, text):
        self.s.sendall(text.encode() + SEP)
        while SEP not in self.buf:
            chunk = self.s.recv(4096)
            if not chunk:
                raise RuntimeError("OpenOCD closed connection")
            self.buf += chunk
        line, _, self.buf = self.buf.partition(SEP)
        return line.decode(errors="replace").strip()

    def read32(self, addr, retries=0):
        for _ in range(retries + 1):
            out = self.cmd(f"read_memory 0x{addr:08x} 32 1")
            try:
                return int(out.split()[0], 0)  # 0x-prefixed hex
            except ValueError:
                # transient AHB failure — our firmware EM2-sleeps between
                # ticks (stock never slept); retry or skip the sample
                import time as _t
                _t.sleep(0.05)
        return None


def main():
    regs = json.loads((Path(__file__).parent / "efr32_regs.json").read_text())
    din = {port: int(a, 16) for port, a in regs["gpio_din"].items()}
    ocd = Ocd()
    print("OpenOCD:", ocd.cmd("version"), flush=True)
    # Read DIN while HALTED: this adapter returns garbage for memory reads while
    # the core runs (no reliable background AHB access). DIN is live hardware and
    # still tracks the physical pads when halted, since the fw already configured
    # the encoder pins as inputs before we attached.
    ocd.cmd("halt")
    time.sleep(0.1)
    prev = {port: ocd.read32(a) for port, a in din.items()}
    print("baseline DIN:", {p: f"0x{v:04x}" for p, v in prev.items()}, flush=True)
    print("== turn the dial SLOWLY clockwise, then press the button. Ctrl-C to stop ==",
          flush=True)
    last_beat = time.time()
    while True:
        for port, a in din.items():
            v = ocd.read32(a, retries=20)
            if v is None:
                continue
            changed = v ^ prev[port]
            if changed:
                for bit in range(16):
                    if changed & (1 << bit):
                        if (port, bit) in SWD_PINS:
                            continue
                        old = (prev[port] >> bit) & 1
                        new = (v >> bit) & 1
                        ts = time.strftime("%H:%M:%S")
                        print(f"{ts}  P{port}{bit:<2}  {old}->{new}", flush=True)
                prev[port] = v
        now = time.time()
        if now - last_beat >= 5:
            print(f"-- alive {time.strftime('%H:%M:%S')} (no changes) --", flush=True)
            last_beat = now


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nstopped", flush=True)

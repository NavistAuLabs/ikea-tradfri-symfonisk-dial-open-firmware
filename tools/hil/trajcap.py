#!/usr/bin/env python3
"""Trajectory capture: drive one injected gesture, record the lamp's brightness
timeline (HA state_changed over websocket), print the feel envelope:
first-response latency, sustain rate, travel, stop tail.
Usage: trajcap.py <counts> <duration_ms> [--label X]
Requires: glide with 10Hz progress publishes (custom path) or blueprint writes
(emulate path) — both publish at ~10Hz, so envelopes are comparable."""
import argparse, asyncio, json, subprocess, sys, time
import os
import websockets
from feelscore import HA_TOKEN, HA_WS, require

LIGHT=os.environ.get("BENCH_LIGHT","")

async def main():
    ap=argparse.ArgumentParser()
    ap.add_argument("counts",type=int); ap.add_argument("duration_ms",type=int)
    ap.add_argument("--label",default="")
    a=ap.parse_args()
    require("HA_URL","HA_TOKEN","BENCH_LIGHT")
    tok=HA_TOKEN
    async with websockets.connect(HA_WS,max_size=None) as ws:
        await ws.recv()
        await ws.send(json.dumps({"type":"auth","access_token":tok})); await ws.recv()
        await ws.send(json.dumps({"id":1,"type":"subscribe_events","event_type":"state_changed"}))
        await ws.recv()
        # fire the gesture (SWD arm; returns fast)
        subprocess.run(["./tools/hil/swd-inject.sh",str(a.counts),str(a.duration_ms)],
                       capture_output=True,cwd=".")
        t0=time.monotonic()  # injection starts at openocd resume == subprocess end
        samples=[]
        end_by=t0+ a.duration_ms/1000 + 4.0
        while time.monotonic()<end_by:
            try:
                raw=await asyncio.wait_for(ws.recv(), timeout=max(0.1,end_by-time.monotonic()))
            except asyncio.TimeoutError: break
            m=json.loads(raw)
            if m.get("type")!="event": continue
            d=m["event"]["data"]
            if d.get("entity_id")!=LIGHT: continue
            ns=d.get("new_state") or {}
            b=(ns.get("attributes") or {}).get("brightness")
            if b is not None: samples.append((time.monotonic()-t0,b))
    if not samples:
        print(f"{a.label}: NO SAMPLES"); sys.exit(1)
    t_first=samples[0][0]
    t_last=samples[-1][0]
    travel=samples[-1][1]-samples[0][1]
    inj_end=a.duration_ms/1000
    stop_tail=t_last-inj_end
    # sustain rate: middle 60% of the motion
    mid=[s for s in samples if t_first+0.1<=s[0]<=t_last-0.1]
    rate=None
    if len(mid)>=2 and (mid[-1][0]-mid[0][0])>0.2:
        rate=(mid[-1][1]-mid[0][1])/(mid[-1][0]-mid[0][0])
    print(f"{a.label}: first-response {t_first*1000:.0f}ms | travel {travel:+d} | "
          f"sustain {rate:+.0f}u/s | settled {stop_tail*1000:+.0f}ms after motion end | {len(samples)} samples"
          if rate is not None else
          f"{a.label}: first-response {t_first*1000:.0f}ms | travel {travel:+d} | settled {stop_tail*1000:+.0f}ms | {len(samples)} samples")

asyncio.run(main())

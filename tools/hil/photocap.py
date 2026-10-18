#!/usr/bin/env python3
"""Three-stream hand-session capture: dial wire + forwarder calls + lamp photons.

The B3.0 observability rig (plan of record). HA's recorder does not
serve the lamp entity (measured 2026-07-11), so lamp truth must be captured
LIVE. Three concurrent streams into one timestamped JSON:

  wire:  MQTT dial topic (rotation frames, healed deltas)        [mosquitto_sub]
  calls: HA call_service events (esphome.*glide_step, light.*)   [HA websocket]
  lamp:  HA state_changed for the lamp (glide's ~10Hz publishes) [same websocket]

Usage:
  photocap.py capture --out session.json          # runs until SIGINT
  photocap.py report session.json [--gap-ms 800]  # aligned per-gesture story

Report attributes each gesture: wire delta sum/sign runs vs forwarded call
sum vs lamp trajectory (start/end/min/max brightness, wrong-way excursions).
A wire-clean gesture with a wobbling lamp convicts forwarder/glide; a
wobbling wire convicts dial/radio. The 60Hz on-device glide is only visible
at its 10Hz publish rate (10Hz HA-state sampling — fine for attribution).
"""
import argparse, asyncio, json, signal, subprocess, sys, time

from feelscore import (HA_TOKEN, HA_WS, MQTT_HOST, MQTT_PASS, MQTT_TOPIC, MQTT_USER,
                       require)
import os

MQTT = ["mosquitto_sub", "-h", MQTT_HOST, "-u", MQTT_USER, "-P", MQTT_PASS,
        "-t", MQTT_TOPIC, "-F", "%U %p"]
LIGHT = os.environ.get("BENCH_LIGHT", "")


async def capture(out_path):
    import websockets
    events = []
    stop = asyncio.Event()

    def on_sig(*_):
        stop.set()
    signal.signal(signal.SIGINT, on_sig)
    signal.signal(signal.SIGTERM, on_sig)

    async def mqtt_stream():
        proc = await asyncio.create_subprocess_exec(
            *MQTT, stdout=asyncio.subprocess.PIPE)
        try:
            while not stop.is_set():
                try:
                    # timeout-guarded: a quiet topic must not block the stop
                    # flag (first rig test hung exactly here)
                    line = await asyncio.wait_for(proc.stdout.readline(),
                                                  timeout=0.5)
                except asyncio.TimeoutError:
                    continue
                if not line:
                    break
                try:
                    ts_s, payload = line.decode().strip().split(" ", 1)
                    d = json.loads(payload)
                except ValueError:
                    continue
                if d.get("action") == "rotation_level":
                    events.append({"t": float(ts_s), "src": "wire",
                                   "delta": d.get("action_delta"),
                                   "pos": d.get("action_position"),
                                   "seq": d.get("action_seq")})
        finally:
            proc.terminate()

    async def ha_stream():
        tok = HA_TOKEN
        async with websockets.connect(HA_WS, max_size=None) as ws:
            await ws.recv()
            await ws.send(json.dumps({"type": "auth", "access_token": tok}))
            await ws.recv()
            await ws.send(json.dumps({"id": 1, "type": "subscribe_events",
                                      "event_type": "state_changed"}))
            await ws.recv()
            await ws.send(json.dumps({"id": 2, "type": "subscribe_events",
                                      "event_type": "call_service"}))
            await ws.recv()
            print("photocap: all three streams armed", file=sys.stderr)
            while not stop.is_set():
                try:
                    raw = await asyncio.wait_for(ws.recv(), timeout=0.5)
                except asyncio.TimeoutError:
                    continue
                m = json.loads(raw)
                if m.get("type") != "event":
                    continue
                ev = m["event"]
                t = time.time()   # HA time_fired is ISO; wall clock is fine
                                  # for cross-stream alignment at ~10ms scale
                if ev["event_type"] == "state_changed":
                    d = ev["data"]
                    if d.get("entity_id") != LIGHT:
                        continue
                    ns = d.get("new_state") or {}
                    events.append({"t": t, "src": "lamp",
                                   "state": ns.get("state"),
                                   "bri": (ns.get("attributes") or {}).get("brightness")})
                else:
                    d = ev["data"]
                    dom, svc = d.get("domain"), str(d.get("service", ""))
                    sd = d.get("service_data", {})
                    if dom == "esphome" and svc.endswith("glide_step"):
                        events.append({"t": t, "src": "call", "svc": "glide_step",
                                       "delta": sd.get("delta")})
                    elif dom == "light" and LIGHT in str(sd.get("entity_id", "")):
                        events.append({"t": t, "src": "call", "svc": f"light.{svc}",
                                       "data": {k: v for k, v in sd.items()
                                                if k != "entity_id"}})

    async def flusher():
        # rolling persistence: a standing rig must never lose a session to a
        # kill/crash — partial file rewritten every 5s
        while not stop.is_set():
            await asyncio.sleep(5)
            json.dump({"captured_at": time.time(), "partial": True, "events":
                       sorted(events, key=lambda e: e["t"])}, open(out_path, "w"))

    await asyncio.gather(mqtt_stream(), ha_stream(), flusher())
    json.dump({"captured_at": time.time(), "partial": False, "events":
               sorted(events, key=lambda e: e["t"])}, open(out_path, "w"))
    print(f"photocap: {len(events)} events -> {out_path}", file=sys.stderr)


def report(path, gap_ms):
    d = json.load(open(path))
    evs = d["events"]
    wire = [e for e in evs if e["src"] == "wire" and e.get("delta") is not None]
    if not wire:
        print("no wire frames")
        return
    # gestures segmented on wire silence
    gests, cur = [], []
    for e in wire:
        if cur and e["t"] - cur[-1]["t"] > gap_ms / 1000.0:
            gests.append(cur)
            cur = []
        cur.append(e)
    gests.append(cur)
    for gi, g in enumerate(gests, 1):
        t0, t1 = g[0]["t"], g[-1]["t"] + 1.5   # settle tail
        deltas = [e["delta"] for e in g]
        wsum = sum(deltas)
        wrev = sum(1 for j in range(1, len(deltas))
                   if deltas[j] * deltas[j - 1] < 0)
        calls = [e for e in evs if e["src"] == "call" and t0 - 0.2 <= e["t"] <= t1]
        csum = sum(e.get("delta") or 0 for e in calls if e.get("svc") == "glide_step")
        other_calls = [e for e in calls if e.get("svc") != "glide_step"]
        lamp = [e for e in evs if e["src"] == "lamp" and t0 - 0.5 <= e["t"] <= t1
                and e.get("bri") is not None]
        line = (f"g{gi}: {len(g)}f {g[-1]['t']-g[0]['t']:.1f}s "
                f"wire{wsum:+d} ({wrev} rev) -> calls{csum:+.0f}/{len(calls)}")
        if other_calls:
            line += f" +{[c['svc'] for c in other_calls]}"
        if lamp:
            bris = [e["bri"] for e in lamp]
            # wrong-way lamp motion vs the gesture's dominant direction
            dom = 1 if wsum >= 0 else -1
            wrong = sum(max(0, dom * (bris[j - 1] - bris[j]))
                        for j in range(1, len(bris)))
            line += (f"  lamp {bris[0]}->{bris[-1]} "
                     f"[min {min(bris)} max {max(bris)}] wrongway {wrong}")
        else:
            line += "  lamp: NO SAMPLES"
        print(line)


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("capture")
    c.add_argument("--out", required=True)
    r = sub.add_parser("report")
    r.add_argument("session")
    r.add_argument("--gap-ms", type=int, default=800)
    a = ap.parse_args()
    if a.cmd == "capture":
        require("MQTT_HOST", "MQTT_USER", "MQTT_PASS", "DIAL_TOPIC", "HA_URL", "HA_TOKEN", "BENCH_LIGHT")
        asyncio.run(capture(a.out))
    else:
        report(a.session, a.gap_ms)


if __name__ == "__main__":
    main()

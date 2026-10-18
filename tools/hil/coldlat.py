#!/usr/bin/env python3
"""coldlat — true-cold wake latency sampler (B3.2 campaign rig).

Repeats the millis-deadline cold injection (swd-inject.sh delay variant) N
times and reports the deadline->first-MQTT latency distribution, plus the
on-device share from the firmware's SWD mirrors (g_inj_deadline_mirror ->
g_inj_feed_start_ms, both dial-clock, exact).

Anchor caveat (systematic, constant across samples): host deadline is
(swd-inject.sh return time + delay); the firmware actually starts its delay
at openocd's `resume`, which precedes script return by the openocd teardown
(~0.1-0.3s). Absolute values therefore read slightly LOW by that constant;
the distribution SHAPE and sample-to-sample deltas are unaffected — which is
what the campaign needs (is ~1s deterministic retry-cycle or bimodal?).

Usage: coldlat.py [N] [delay_s] [counts] [duration_ms]
Defaults: 6 samples, 75s delay (>=60s cold idle), alternating +/-10 counts
/ 300ms (alternation keeps the lamp near its starting brightness).
"""
import json
import select
import statistics
import subprocess
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from feelscore import MQTT_HOST, MQTT_PASS, MQTT_TOPIC, MQTT_USER, require  # noqa: E402

REPO = Path(__file__).resolve().parents[2]


def arm(counts, ms, delay_s):
    out = subprocess.run(
        [str(REPO / "tools/hil/swd-inject.sh"), str(counts), str(ms), str(delay_s)],
        capture_output=True, text=True, timeout=30)
    if out.returncode != 0:
        sys.exit(f"arm failed:\n{out.stderr}")
    return time.time()


def read_syms(*syms):
    out = subprocess.run(
        [str(REPO / "tools/hil/swd-read.sh"), *syms],
        capture_output=True, text=True, timeout=30).stdout
    vals = {}
    sym = None
    for line in out.splitlines():
        if "@0x" in line:
            sym = line.split(" @0x")[0].strip().strip('"')
        elif ":" in line and sym:
            try:
                vals[sym] = int(line.split(":")[1].split()[0], 16)
            except (ValueError, IndexError):
                pass
            sym = None
    return vals


def read_lines(proc, until):
    """Yield (host_ts, line) from the mosquitto_sub stream until wall time
    `until`. select-based: never blocks past the deadline, and timestamps are
    read-time (which is why the caller must DRAIN stale lines first)."""
    while True:
        remaining = until - time.time()
        if remaining <= 0:
            return
        r, _, _ = select.select([proc.stdout], [], [], min(0.2, remaining))
        if r:
            line = proc.stdout.readline()
            if not line:
                return  # EOF
            yield time.time(), line


def first_frame_after(proc, t_deadline, timeout_s):
    """Drain everything buffered up to shortly before the deadline (stale
    frames would otherwise be stamped with read-time and read as instant
    delivery), then return the first rotation frame (host_ts, payload)."""
    for _ in read_lines(proc, t_deadline - 5):
        pass
    for ts, line in read_lines(proc, t_deadline + timeout_s):
        try:
            d = json.loads(line)
        except ValueError:
            continue
        if str(d.get("action", "")).startswith("rotation"):
            return ts, d
    return None


def main():
    require("MQTT_HOST", "MQTT_USER", "MQTT_PASS", "DIAL_TOPIC")
    n = int(sys.argv[1]) if len(sys.argv) > 1 else 6
    delay_s = int(sys.argv[2]) if len(sys.argv) > 2 else 75
    counts = int(sys.argv[3]) if len(sys.argv) > 3 else 10
    ms = int(sys.argv[4]) if len(sys.argv) > 4 else 300
    # optional 5th arg: probe_at_ms — comma-separated offsets; halt-read
    # app-path progress at deadline+each (PERTURBS the sample by ~150ms per
    # halt; use to localize the stall, not to measure latency)
    probes = ([int(x) for x in sys.argv[5].split(",")]
              if len(sys.argv) > 5 else [])

    sub = subprocess.Popen(
        ["mosquitto_sub", "-h", MQTT_HOST, "-u", MQTT_USER, "-P", MQTT_PASS,
         "-t", MQTT_TOPIC],
        stdout=subprocess.PIPE, text=True, bufsize=1)
    lat, ondev = [], []
    try:
        for i in range(n):
            c = counts if i % 2 == 0 else -counts
            t_arm = arm(c, ms, delay_s)
            t_deadline = t_arm + delay_s
            print(f"[{i+1}/{n}] armed {c:+d}c/{ms}ms, deadline in {delay_s}s "
                  f"(~{time.strftime('%H:%M:%S', time.localtime(t_deadline))})",
                  flush=True)
            for p in probes:
                # burn the delay watching the clock, then snapshot mid-window
                for _ in read_lines(sub, t_deadline + p / 1000.0):
                    pass
                snap = read_syms("g_act_calls", "g_lvl_steps", "g_rot_sends",
                                 "g_act_netstate")
                print(f"[probe +{p}ms] {snap}", flush=True)
            got = first_frame_after(sub, t_deadline, 15)
            if got is None:
                print(f"[{i+1}/{n}] NO FRAME within 15s of deadline — FAIL",
                      flush=True)
                lat.append(None)
                continue
            ts, d = got
            sample = ts - t_deadline
            m = read_syms("g_inj_deadline_mirror", "g_inj_feed_start_ms")
            od = None
            if m.get("g_inj_feed_start_ms") and m.get("g_inj_deadline_mirror"):
                od = m["g_inj_feed_start_ms"] - m["g_inj_deadline_mirror"]
                ondev.append(od)
            lat.append(sample)
            print(f"[{i+1}/{n}] latency {sample*1000:.0f}ms "
                  f"(on-device {od}ms) seq={d.get('action_seq')}", flush=True)
        good = [x for x in lat if x is not None]
        print("\n== distribution ==")
        print(f"samples: {len(good)}/{n} delivered")
        if good:
            print(f"ms: {' '.join(f'{x*1000:.0f}' for x in good)}")
            print(f"median {statistics.median(good)*1000:.0f}ms  "
                  f"min {min(good)*1000:.0f}  max {max(good)*1000:.0f}")
        if ondev:
            print(f"on-device share ms: {ondev} (median "
                  f"{statistics.median(ondev)})")
    finally:
        sub.terminate()


if __name__ == "__main__":
    main()

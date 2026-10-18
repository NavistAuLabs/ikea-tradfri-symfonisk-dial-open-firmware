#!/usr/bin/env python3
"""Hand-session evidence report from a standing MQTT capture.

Input: the standing capture the bench rules require during ANY hand work
(bench practice: standing captures) — `mosquitto_sub -F '%U %p'` lines on
the dial topic. Segments rotation_level frames into gestures, checks the
wire invariants at the capture layer (S5 dups, S6 healed-sum, seq gaps,
holes), and correlates each gesture against the lamp's recorded brightness
timeline (HA recorder history via tools/hil/ha.sh — state rows carry
last_updated stamped at event time, so post-hoc latency is honest at
recorder granularity; the 60Hz on-device glide is NOT visible here, only
its ~10Hz progress publishes).

Usage: standingreport.py <capture.log> [--light light.example_lamp]
       [--gap-ms 500]   # inter-frame silence that splits gestures (S3 budget)
"""
import argparse, json, os, subprocess, sys
from feelscore import require
from datetime import datetime, timezone

HA_SH = os.path.join(os.path.dirname(__file__), "ha.sh")

def parse_capture(path):
    rows = []          # (ts, payload dict)
    others = []        # non-rotation actions (toggle etc.)
    for ln in open(path):
        ln = ln.strip()
        if not ln:
            continue
        try:
            ts_s, payload = ln.split(" ", 1)
            ts = float(ts_s)
            d = json.loads(payload)
        except ValueError:
            continue
        a = d.get("action")
        if a == "rotation_level":
            rows.append((ts, d))
        elif a:
            others.append((ts, a, d))
    return rows, others

def segment(rows, gap_s):
    gests, cur = [], []
    for r in rows:
        if cur and r[0] - cur[-1][0] > gap_s:
            gests.append(cur)
            cur = []
        cur.append(r)
    if cur:
        gests.append(cur)
    return gests

def lamp_history(light, t0, t1):
    """Recorder rows (ts, brightness|None, state) for [t0, t1]."""
    iso = lambda t: datetime.fromtimestamp(t, tz=timezone.utc).isoformat().replace("+00:00", "Z")
    path = (f"history/period/{iso(t0)}?end_time={iso(t1)}"
            f"&filter_entity_id={light}&significant_changes_only=false")
    out = subprocess.run([HA_SH, "raw", "GET", path], capture_output=True, text=True)
    if out.returncode != 0:
        return None
    try:
        series = json.loads(out.stdout)[0]
    except (json.JSONDecodeError, IndexError):
        return None
    rows = []
    for s in series:
        ts = datetime.fromisoformat(s["last_updated"].replace("Z", "+00:00")).timestamp()
        rows.append((ts, (s.get("attributes") or {}).get("brightness"), s["state"]))
    return rows

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--light", default=os.environ.get("BENCH_LIGHT"))
    ap.add_argument("--gap-ms", type=int, default=500)
    ap.add_argument("--window-ms", type=int, default=100,
                    help="expected emit window (budgets.py KNOB_MANIFEST)")
    a = ap.parse_args()
    if not a.light:
        require("BENCH_LIGHT")

    rows, others = parse_capture(a.capture)
    if not rows:
        print("no rotation_level frames in capture")
        sys.exit(1)
    gests = segment(rows, a.gap_ms / 1000.0)
    lamp = lamp_history(a.light, rows[0][0] - 2.0, rows[-1][0] + 5.0)

    # capture-layer wire invariants across the whole session
    dups = 0
    for i in range(1, len(rows)):
        dt = rows[i][0] - rows[i - 1][0]
        same = (rows[i][1].get("action_seq") == rows[i - 1][1].get("action_seq")
                and rows[i][1].get("action_position") == rows[i - 1][1].get("action_position"))
        if same and dt < 0.2:
            dups += 1

    print(f"session: {len(rows)} rotation frames, {len(gests)} gestures, "
          f"span {rows[-1][0] - rows[0][0]:.1f}s")
    if others:
        summ = {}
        for _, act, _ in others:
            summ[act] = summ.get(act, 0) + 1
        print(f"other actions: {summ}")
    print(f"S5 capture-layer dups (<200ms, same seq+pos): {dups}")
    print()
    hdr = (f"{'#':>2} {'frames':>6} {'dur_s':>6} {'sum_d':>6} {'span':>6} "
           f"{'medgap':>6} {'maxgap':>6} {'revs':>4}  {'lamp':>9} {'lat_ms':>6} "
           f"{'tail_ms':>7} {'land':>5}")
    print(hdr)
    for i, g in enumerate(gests, 1):
        ts = [r[0] for r in g]
        deltas = [r[1].get("action_delta", 0) for r in g]
        poss = [r[1].get("action_position") for r in g]
        gaps = [ts[j] - ts[j - 1] for j in range(1, len(ts))]
        med = sorted(gaps)[len(gaps) // 2] * 1000 if gaps else 0.0
        mx = max(gaps) * 1000 if gaps else 0.0
        revs = sum(1 for j in range(1, len(deltas))
                   if deltas[j] * deltas[j - 1] < 0)
        # S6 at the capture layer: within a gesture, sum(deltas after the
        # first frame) must equal the position span exactly (the first
        # frame's delta heals travel from BEFORE the gesture window).
        span = ((poss[-1] - poss[0] + 0x8000) & 0xFFFF) - 0x8000 if len(poss) > 1 else 0
        s6 = "" if sum(deltas[1:]) == span else "  S6-MISMATCH"
        lamp_s = lat = tail = land = ""
        if lamp:
            pre = [r for r in lamp if r[0] < ts[0] and r[1] is not None]
            b0 = pre[-1][1] if pre else None
            moved = [r for r in lamp if ts[0] <= r[0] and r[1] is not None
                     and (b0 is None or r[1] != b0)]
            nxt = gests[i][0][0] if i < len(gests) else ts[-1] + 5.0
            inwin = [r for r in moved if r[0] < nxt]
            if inwin and b0 is not None:
                lat = f"{(inwin[0][0] - ts[0]) * 1000:.0f}"
                land = f"{inwin[-1][1]}"
                tail = f"{(inwin[-1][0] - ts[-1]) * 1000:.0f}"
                lamp_s = f"{b0}->{inwin[-1][1]}"
        # M15 detector: sustained frame rate above the emit-window budget means
        # the dial is emitting faster than one frame per window — the wake-tick
        # window-collapse class (2026-07-11), or a drifted window knob (S2 is
        # read-blind). +20% headroom over 1000/window for start-emit slack.
        rate = (len(g) - 1) / (ts[-1] - ts[0]) if ts[-1] > ts[0] else 0.0
        over = "  RATE-VIOLATION" if rate > 1.2 * 1000.0 / a.window_ms else ""
        print(f"{i:>2} {len(g):>6} {ts[-1] - ts[0]:>6.2f} {sum(deltas):>6} "
              f"{span:>6} {med:>6.0f} {mx:>6.0f} {revs:>4}  {lamp_s:>9} "
              f"{lat:>6} {tail:>7} {land:>5}{s6}{over}")
    if not lamp:
        print("\n(lamp history unavailable/empty — wire-only report; HA recorder "
              "does not serve this entity, arm a live capture for lamp truth)")

if __name__ == "__main__":
    main()

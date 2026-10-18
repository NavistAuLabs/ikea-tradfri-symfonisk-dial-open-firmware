#!/usr/bin/env python3
"""A/B comparator for feelscore captures across DIFFERENT event vocabularies (OEM
Move/Stop vs custom rotation/ramp/settle). Segments dial events into turns by silence
gaps and computes vocabulary-agnostic render-quality metrics from the shared HA
command stream. Usage: abcompare.py black.json white.json"""
import json
import statistics
import sys

TURN_GAP_MS = 1500


def load(path):
    d = json.load(open(path))
    mq = sorted((e for e in d["mqtt_events"] if e.get("action")), key=lambda e: e["ts_ms"])
    ha = sorted((e for e in d["ha_events"] if e.get("service") == "turn_on"),
                key=lambda e: e["ts_ms"])
    return mq, ha


def turns(mq):
    out, cur = [], []
    for e in mq:
        if cur and e["ts_ms"] - cur[-1]["ts_ms"] > TURN_GAP_MS:
            out.append(cur)
            cur = []
        cur.append(e)
    if cur:
        out.append(cur)
    return out


def analyse(path):
    mq, ha = load(path)
    rows = []
    for t in turns(mq):
        t0, t1 = t[0]["ts_ms"], t[-1]["ts_ms"]
        cmds = [e for e in ha if t0 - 100 <= e["ts_ms"] <= t1 + 3000]
        if not cmds:
            continue
        lat = cmds[0]["ts_ms"] - t0
        stop_lag = cmds[-1]["ts_ms"] - t1
        vals = [e["brightness"] for e in cmds if e.get("brightness") is not None]
        if len(vals) > 2:
            diffs = [b - a for a, b in zip(vals, vals[1:]) if b != a]
            flips = sum(1 for a, b in zip(diffs, diffs[1:]) if (a > 0) != (b > 0))
            travel = sum(abs(x) for x in diffs)
            net = abs(vals[-1] - vals[0])
        else:
            flips = travel = net = float("nan")
        dur = (t1 - t0) / 1000 or 0.001
        rows.append(dict(dur=dur, n_cmds=len(cmds), lat=lat, stop_lag=stop_lag,
                         flips=flips, waste=travel - net, net=net))
    return rows


def med(rows, k):
    v = [r[k] for r in rows if r[k] == r[k]]  # drop NaN
    return statistics.median(v) if v else float("nan")


def main():
    a, b = sys.argv[1], sys.argv[2]
    ra, rb = analyse(a), analyse(b)
    print(f"{'metric':28s} {'A:' + a.split('/')[-1]:>28s} {'B:' + b.split('/')[-1]:>28s}")
    print(f"{'turns detected':28s} {len(ra):>28d} {len(rb):>28d}")
    for k, label in [("lat", "start latency ms (med)"),
                     ("stop_lag", "stop lag ms (med)"),
                     ("n_cmds", "HA cmds per turn (med)"),
                     ("flips", "direction flips/turn (med)"),
                     ("waste", "wasted travel units (med)"),
                     ("net", "net travel units (med)"),
                     ("dur", "turn duration s (med)")]:
        print(f"{label:28s} {med(ra, k):>28.1f} {med(rb, k):>28.1f}")


if __name__ == "__main__":
    main()

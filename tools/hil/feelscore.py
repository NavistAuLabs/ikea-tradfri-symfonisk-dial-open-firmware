#!/usr/bin/env python3
"""
Objective dial-feel quantification harness.

Turns a free-form dial-turning session into a per-turn numeric scorecard, instead of
verbal "feels laggy" assessment. Two subcommands:

  feelscore.py capture --seconds N --out session.json
      Concurrently records the dial's MQTT motion/settle stream AND HA's outgoing
      light.turn_on command stream for N seconds, writes both event lists (ms
      timestamps) into one JSON file.

  feelscore.py report session.json
      Reconstructs the ESPHome brightness/CT ramp B(t) from the HA command trace,
      segments the MQTT position stream into turns, and prints a per-turn metrics
      table + PASS/FLAG summary.

Transport notes:
  - MQTT stream: `mosquitto_sub -F '%U %p'` subprocess (unix-ts-with-fraction + raw
    payload per line) against the z2m device topic. stdout is forced line-buffered
    (stdbuf/gstdbuf -oL, falling back to a real pty) — libc block-buffers stdout by
    default whenever it isn't a tty (true of a pipe), which can silently hold whole
    bursts of motion frames until the process exits. Present with
    homebrew coreutils; if truly unavailable anywhere, falls back further to a raw
    pipe with a loud WARNING (this project's mosquitto_sub 2.1.2 build empirically
    flushed per-line even unbuffered in local testing, but that isn't guaranteed
    across versions/platforms, hence the defensive wrap regardless).
  - HA command stream: HA websocket API (`websockets` package — confirmed importable
    at write time; this repo has no `aiohttp`), subscribed to `call_service` events,
    filtered to domain=light / entity_id=<workbench light>. `entity_id` is checked
    under both `service_data.entity_id` and `target.entity_id`, and as either a bare
    string or a list (source-verified against a live HA 2026.6.3 call: a direct
    `entity_id` key under `service_data` is what's actually used for a plain
    `light.turn_on(entity_id=..., ...)` call — both paths are kept for robustness
    against automations using `target:` syntax instead). Uses the event's own
    `time_fired` (HA server clock). This assumes the capture host, MQTT broker, and HA
    server are reasonably clock-synced (typical LAN NTP); latency numbers derived from
    cross-stream deltas (response_latency_ms) inherit that assumption.
  - HA token fetch (`op read`, ~4s) runs concurrently with, not before,
    MQTT capture startup — it used to gate the whole capture behind it, creating a
    multi-second blind window at the start of every capture where real dial motion
    would be missed entirely (the likely dominant cause of a since-fixed field failure
    where a 300s session caught 1 MQTT event despite z2m logging dozens).

ESPHome render model (source-verified, see the v3 dial-control-model spec,
section 1.4): each `light.turn_on(brightness=X, transition=T)` starts a LINEAR ramp
from the *live interpolated value* to X over T seconds. A new command mid-ramp
retargets smoothly from wherever the light actually is — never a jump. `report`
simulates this exactly at 10ms resolution from the recorded command trace.
"""
import argparse
import asyncio
import json
import os
import pty
import shutil
import subprocess
import sys
import time
from datetime import datetime

# Bench config comes from the environment (see tools/hil/bench.env.example). Values
# are read at import (empty if unset) so importing stays safe; scripts call
# require() at entry to fail loudly on anything missing.
MQTT_HOST = os.environ.get("MQTT_HOST", "")
MQTT_USER = os.environ.get("MQTT_USER", "")
MQTT_PASS = os.environ.get("MQTT_PASS", "")
MQTT_TOPIC = os.environ.get("DIAL_TOPIC", "")

HA_HTTP = os.environ.get("HA_URL", "").rstrip("/")
HA_WS = HA_HTTP.replace("http", "ws", 1) + "/api/websocket"
HA_TOKEN = os.environ.get("HA_TOKEN", "")
LIGHT = os.environ.get("BENCH_LIGHT_B", "")
DIAL_IEEE = os.environ.get("DIAL_IEEE", "")


def require(*names):
    missing = [n for n in names if not os.environ.get(n)]
    if missing:
        sys.exit(f"ERROR: set {', '.join(missing)} in the environment "
                 "(see tools/hil/bench.env.example)")

TURN_GAP_MS = 1500          # >1.5s silence between motion frames -> new turn
SETTLE_WINDOW_MS = 2000     # how long after last motion frame we look for a settle
STALL_MIN_MS = 150          # a hold shorter than this doesn't count as a stall
REVERSAL_MIN_UNITS = 2.0
SMOOTH_JUMP_UNITS_PER_S = 40.0
STEP_MS = 10                # B(t) simulation resolution

THRESHOLDS = dict(
    latency_ms=250.0,
    stall_pct=10.0,
    reversals=0,
    terminal_err=2.0,
    rubber_band=5.0,
    smoothness=2,
)

AXES = {
    "level": dict(motion="rotation_level", settle="rotation_level_settle", value_key="brightness"),
    "ct": dict(motion="rotation_ct", settle="rotation_ct_settle", value_key="color_temp_kelvin"),
}


# --------------------------------------------------------------------------------------
# secrets
# --------------------------------------------------------------------------------------

def get_ha_token():
    if not HA_TOKEN:
        raise RuntimeError("HA_TOKEN is not set")
    return HA_TOKEN


# --------------------------------------------------------------------------------------
# capture
# --------------------------------------------------------------------------------------

def _line_buffer_wrap():
    """Prefix to force mosquitto_sub's stdout into line-buffered mode. libc block-buffers
    stdout by default whenever isatty() is false (true of a pipe) — under a real burst
    (dial motion can hit ~20 frames/s) that can hold a whole run of frames in the stdio
    buffer until the process exits, i.e. exactly a session with real z2m traffic but a
    near-empty capture. Returns (prefix_argv_list_or_None, description)."""
    for name in ("stdbuf", "gstdbuf"):
        p = shutil.which(name)
        if p:
            return [p, "-oL"], f"stdbuf ({p})"
    return None, None


async def _mqtt_lines(deadline):
    """Yields raw decoded lines from mosquitto_sub until `deadline` (time.monotonic()).
    Prefers stdbuf/gstdbuf -oL; falls back to a real pty (isatty()==True defeats libc's
    block-buffering-when-piped default) if neither binary is found. Logs which path is
    used so a broken environment is visible immediately, not just an empty capture."""
    remaining = 0.0 if _STOP_REQUESTED else (deadline - time.monotonic())
    if remaining <= 0:
        return
    base = ["mosquitto_sub", "-h", MQTT_HOST, "-u", MQTT_USER, "-P", MQTT_PASS,
            "-t", MQTT_TOPIC, "-F", "%U %p", "-W", str(int(remaining) + 3)]
    prefix, desc = _line_buffer_wrap()

    if prefix is not None:
        print(f"mqtt: line-buffering via {desc}", file=sys.stderr)
        try:
            proc = await asyncio.create_subprocess_exec(
                *prefix, *base, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
        except FileNotFoundError as e:
            print(f"WARNING: mqtt subprocess not runnable: {e}", file=sys.stderr)
            return
        try:
            while True:
                remaining = 0.0 if _STOP_REQUESTED else (deadline - time.monotonic())
                if remaining <= 0:
                    break
                try:
                    line = await asyncio.wait_for(proc.stdout.readline(), timeout=remaining)
                except asyncio.TimeoutError:
                    break
                if not line:
                    break
                yield line.decode(errors="replace").rstrip("\r\n")
        finally:
            if proc.returncode is None:
                proc.terminate()
                try:
                    await asyncio.wait_for(proc.wait(), timeout=2)
                except asyncio.TimeoutError:
                    proc.kill()
        return

    print("WARNING: neither stdbuf nor gstdbuf found on PATH — falling back to a real pty "
          "to force line-buffered mosquitto_sub output.", file=sys.stderr)
    try:
        master_fd, slave_fd = pty.openpty()
    except OSError as e:
        print(f"WARNING: pty.openpty() failed ({e}) — falling back to a RAW pipe, "
              f"stdout may be block-buffered and events may be delayed/lost.", file=sys.stderr)
        try:
            proc = await asyncio.create_subprocess_exec(
                *base, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
        except FileNotFoundError as e2:
            print(f"WARNING: mqtt subprocess not runnable: {e2}", file=sys.stderr)
            return
        try:
            while True:
                remaining = 0.0 if _STOP_REQUESTED else (deadline - time.monotonic())
                if remaining <= 0:
                    break
                try:
                    line = await asyncio.wait_for(proc.stdout.readline(), timeout=remaining)
                except asyncio.TimeoutError:
                    break
                if not line:
                    break
                yield line.decode(errors="replace").rstrip("\r\n")
        finally:
            if proc.returncode is None:
                proc.terminate()
                try:
                    await asyncio.wait_for(proc.wait(), timeout=2)
                except asyncio.TimeoutError:
                    proc.kill()
        return

    try:
        proc = await asyncio.create_subprocess_exec(
            *base, stdout=slave_fd, stderr=asyncio.subprocess.DEVNULL)
    except FileNotFoundError as e:
        os.close(master_fd)
        os.close(slave_fd)
        print(f"WARNING: mqtt subprocess not runnable: {e}", file=sys.stderr)
        return
    os.close(slave_fd)
    os.set_blocking(master_fd, False)
    loop = asyncio.get_running_loop()
    queue = asyncio.Queue()
    buf = bytearray()

    def _readable():
        try:
            chunk = os.read(master_fd, 4096)
        except OSError:
            chunk = b""
        if not chunk:
            loop.remove_reader(master_fd)
            queue.put_nowait(None)
            return
        buf.extend(chunk)
        while True:
            idx = buf.find(b"\n")
            if idx == -1:
                break
            queue.put_nowait(bytes(buf[:idx]))
            del buf[:idx + 1]

    loop.add_reader(master_fd, _readable)
    try:
        while True:
            remaining = 0.0 if _STOP_REQUESTED else (deadline - time.monotonic())
            if remaining <= 0:
                break
            try:
                item = await asyncio.wait_for(queue.get(), timeout=remaining)
            except asyncio.TimeoutError:
                break
            if item is None:
                break
            yield item.decode(errors="replace").rstrip("\r\n")
    finally:
        try:
            loop.remove_reader(master_fd)
        except (ValueError, OSError):
            pass
        os.close(master_fd)
        if proc.returncode is None:
            proc.terminate()
            try:
                await asyncio.wait_for(proc.wait(), timeout=2)
            except asyncio.TimeoutError:
                proc.kill()


async def capture_mqtt(deadline, events):
    async for line in _mqtt_lines(deadline):
        if not line:
            continue
        try:
            ts_str, payload = line.split(" ", 1)
            ts_ms = float(ts_str) * 1000.0
            data = json.loads(payload)
        except Exception:
            continue
        events.append({
            "ts_ms": ts_ms,
            "action": data.get("action"),
            "action_position": data.get("action_position"),
            "action_seq": data.get("action_seq"),
            # Addendum F wire fields (s14: needed to discriminate quantizer-vs-executor
            # lag — the stated rate was invisible to the scorecard until now).
            "action_rate": data.get("action_rate"),
            "action_ctr": data.get("action_ctr"),
            "action_flags": data.get("action_flags"),
        })


def _iso_to_ms(s):
    if not s:
        return None
    try:
        dt = datetime.fromisoformat(s.replace("Z", "+00:00"))
        return dt.timestamp() * 1000.0
    except Exception:
        return None


async def capture_ha_commands(deadline, events, token):
    import websockets
    try:
        async with websockets.connect(HA_WS, max_size=None, open_timeout=8) as ws:
            hello = json.loads(await ws.recv())
            if hello.get("type") != "auth_required":
                print(f"WARNING: unexpected HA ws hello: {hello}", file=sys.stderr)
            await ws.send(json.dumps({"type": "auth", "access_token": token}))
            auth_result = json.loads(await ws.recv())
            if auth_result.get("type") != "auth_ok":
                print(f"WARNING: HA ws auth FAILED: {auth_result}", file=sys.stderr)
                return
            await ws.send(json.dumps({"id": 1, "type": "subscribe_events", "event_type": "call_service"}))
            sub_result = json.loads(await ws.recv())
            if not sub_result.get("success", False):
                print(f"WARNING: HA ws subscribe FAILED: {sub_result}", file=sys.stderr)
                return
            print("ws subscribed ok", file=sys.stderr)
            while True:
                remaining = 0.0 if _STOP_REQUESTED else (deadline - time.monotonic())
                if remaining <= 0:
                    break
                try:
                    raw = await asyncio.wait_for(ws.recv(), timeout=remaining)
                except asyncio.TimeoutError:
                    break
                try:
                    msg = json.loads(raw)
                except Exception:
                    continue
                if msg.get("type") != "event":
                    continue
                ev = msg.get("event", {})
                data = ev.get("data", {})
                dom = data.get("domain")
                if dom == "esphome" and str(data.get("service", "")).endswith("glide_step"):
                    ts_ms = _iso_to_ms(ev.get("time_fired"))
                    if ts_ms is not None:
                        sd = data.get("service_data") or {}
                        events.append({"ts_ms": ts_ms, "service": "glide_step",
                                       "brightness": None,
                                       "delta": sd.get("delta"),
                                       "transition": (sd.get("duration_ms") or 0) / 1000.0})
                    continue
                if dom != "light":
                    continue
                svc_data = data.get("service_data") or {}
                target = data.get("target") or {}
                entity_ids = svc_data.get("entity_id")
                if entity_ids is None:
                    entity_ids = target.get("entity_id")
                if entity_ids is None:
                    entity_ids = []
                if isinstance(entity_ids, str):
                    entity_ids = [entity_ids]
                if LIGHT not in entity_ids:
                    continue
                ts_ms = _iso_to_ms(ev.get("time_fired"))
                if ts_ms is None:
                    continue
                events.append({
                    "ts_ms": ts_ms,
                    "service": data.get("service"),
                    "brightness": svc_data.get("brightness"),
                    "color_temp_kelvin": svc_data.get("color_temp_kelvin"),
                    "transition": svc_data.get("transition"),
                })
    except Exception as e:
        print(f"WARNING: HA command stream FAILED (exception, not silently empty): {e!r}", file=sys.stderr)
        raise


_STOP_REQUESTED = False

def _graceful_stop_handler(sig, frame):
    """SIGINT/SIGTERM = finish now and WRITE THE SESSION FILE (open-ended captures
    are stopped by signal when the human says done, rather than by a guessed window)."""
    global _STOP_REQUESTED
    _STOP_REQUESTED = True


async def run_capture(seconds, out_path, token=None):
    """Record the MQTT and HA streams for `seconds`. If `token` is given it is
    used instead of HA_TOKEN."""
    import signal as _sig
    _sig.signal(_sig.SIGINT, _graceful_stop_handler)
    _sig.signal(_sig.SIGTERM, _graceful_stop_handler)
    deadline = time.monotonic() + seconds
    mqtt_events = []
    ha_events = []
    stop = asyncio.Event()

    async def progress():
        t0 = time.monotonic()
        while not stop.is_set():
            el = time.monotonic() - t0
            print(f"\r[{el:5.1f}s/{seconds}s] mqtt={len(mqtt_events)} ha={len(ha_events)} .",
                  end="", flush=True)
            try:
                await asyncio.wait_for(stop.wait(), timeout=0.5)
            except asyncio.TimeoutError:
                pass

    async def ha_task():
        tok = token
        if tok is None:
            try:
                tok = await asyncio.to_thread(get_ha_token)
            except RuntimeError as e:
                print(f"WARNING: HA token fetch FAILED, HA stream will be empty: {e}", file=sys.stderr)
                return
        await capture_ha_commands(deadline, ha_events, tok)

    prog_task = asyncio.create_task(progress())
    results = await asyncio.gather(
        capture_mqtt(deadline, mqtt_events),
        ha_task(),
        return_exceptions=True,
    )
    stop.set()
    await prog_task
    print()
    for r in results:
        if isinstance(r, Exception):
            print(f"WARNING: capture task raised (not silently swallowed): {r!r}", file=sys.stderr)

    session = {
        "captured_at": time.time(),
        "seconds": seconds,
        "mqtt_topic": MQTT_TOPIC,
        "ha_light": LIGHT,
        "mqtt_events": mqtt_events,
        "ha_events": ha_events,
    }
    with open(out_path, "w") as f:
        json.dump(session, f, indent=2)
    print(f"wrote {out_path}: mqtt_events={len(mqtt_events)} ha_events={len(ha_events)}")
    if seconds >= 5:
        if not mqtt_events:
            print(f"WARNING: 0 MQTT events over {seconds:.0f}s — dial idle, or MQTT capture path broken.")
        if not ha_events:
            print(f"WARNING: 0 HA command events over {seconds:.0f}s — no rotation occurred, or HA ws stream broken (see stderr above).")
    return session


def cmd_capture(args):
    global MQTT_TOPIC
    if getattr(args, "topic", None):
        MQTT_TOPIC = args.topic
    require("MQTT_HOST", "MQTT_USER", "MQTT_PASS", "HA_URL", "HA_TOKEN", "BENCH_LIGHT_B")
    if not MQTT_TOPIC:
        require("DIAL_TOPIC")
    if args.seconds <= 0:
        sys.exit("ERROR: --seconds must be > 0")
    asyncio.run(run_capture(args.seconds, args.out))


# --------------------------------------------------------------------------------------
# report: parsing + reconstruction
# --------------------------------------------------------------------------------------

def wrap_delta16(a, b):
    """Wrap-aware signed delta between two int16 cumulative positions."""
    d = b - a
    if d > 32767:
        d -= 65536
    elif d < -32768:
        d += 65536
    return d


def unwrap_positions(events_sorted_by_ts):
    """events: list of dicts with 'action_position' (raw int16), sorted by ts_ms.
    Returns parallel list of unwrapped (monotone-domain) positions."""
    if not events_sorted_by_ts:
        return []
    out = [events_sorted_by_ts[0]["action_position"]]
    for i in range(1, len(events_sorted_by_ts)):
        prev_raw = events_sorted_by_ts[i - 1]["action_position"]
        cur_raw = events_sorted_by_ts[i]["action_position"]
        out.append(out[-1] + wrap_delta16(prev_raw, cur_raw))
    return out


def segment_turns(motion_events, gap_ms=TURN_GAP_MS):
    turns = []
    cur = []
    for ev in motion_events:
        if cur and (ev["ts_ms"] - cur[-1]["ts_ms"]) > gap_ms:
            turns.append(cur)
            cur = []
        cur.append(ev)
    if cur:
        turns.append(cur)
    return turns


def sim_ramp(commands, t_lo, t_hi, step_ms=STEP_MS):
    """commands: sorted list of (ts_ms, value, transition_s or None).
    Returns list of (t_ms, value, holding:bool) at step_ms resolution over [t_lo, t_hi],
    simulating ESPHome's continuous-retarget linear transition engine."""
    if not commands or t_hi < t_lo:
        return []
    idx = 0
    n = len(commands)
    seg_start_ts, seg_start_val = commands[0][0], commands[0][1]
    seg_target = commands[0][1]
    seg_dur = 0.0
    samples = []
    t = t_lo
    while t <= t_hi:
        while idx < n and commands[idx][0] <= t:
            ts, val, trans = commands[idx]
            if seg_dur <= 0:
                live = seg_target
            else:
                frac = min(1.0, max(0.0, (ts - seg_start_ts) / seg_dur))
                live = seg_start_val + (seg_target - seg_start_val) * frac
            seg_start_ts, seg_start_val = ts, live
            seg_target = val
            seg_dur = max(0.0, (trans or 0.0) * 1000.0)
            idx += 1
        if seg_dur <= 0:
            live, holding = seg_target, True
        else:
            frac = (t - seg_start_ts) / seg_dur
            holding = frac >= 1.0
            frac = min(1.0, max(0.0, frac))
            live = seg_start_val + (seg_target - seg_start_val) * frac
        samples.append((t, live, holding))
        t += step_ms
    return samples


def find_settle_for_turn(turn, next_turn_start_ts, settle_events, window_ms=SETTLE_WINDOW_MS):
    last_ts = turn[-1]["ts_ms"]
    hi = last_ts + window_ms
    if next_turn_start_ts is not None:
        hi = min(hi, next_turn_start_ts)
    for s in settle_events:
        if last_ts <= s["ts_ms"] <= hi:
            return s
    return None


def b_at(window, ts):
    for t, v, h in window:
        if t >= ts:
            return v
    return window[-1][1] if window else None


def compute_turn_metrics(turn, settle_events, commands, b_samples, next_turn_start_ts):
    first_ts = turn[0]["ts_ms"]
    last_ts = turn[-1]["ts_ms"]
    direction = 1 if (turn[-1]["pos_u"] - turn[0]["pos_u"]) >= 0 else -1

    tail_hi = last_ts + SETTLE_WINDOW_MS
    if next_turn_start_ts is not None:
        tail_hi = min(tail_hi, next_turn_start_ts)

    window = [s for s in b_samples if first_ts - 20 <= s[0] <= tail_hi]
    result = dict(dir="up" if direction > 0 else "down", frames=len(turn))

    if not window:
        result.update(latency_ms=None, stall_pct=None, reversals=0, rev_max=0.0,
                       terminal_err="no-b-data", b_final=None, rubber_band=None,
                       smoothness=None, commands_sent=0, lost=_est_lost(turn))
        return result

    baseline = b_at(window, first_ts)

    # 1. response latency
    latency_ms = None
    for t, v, h in window:
        if t < first_ts:
            continue
        if abs(v - baseline) >= 1.0:
            latency_ms = t - first_ts
            break

    # active span (first->last motion frame)
    active = [s for s in window if first_ts <= s[0] <= last_ts]
    active_span_ms = max(1.0, last_ts - first_ts)

    # 2. stall_pct: contiguous "holding" runs > STALL_MIN_MS
    stall_ms = 0.0
    run_start = None
    prev_t = first_ts
    for t, v, h in active:
        if h:
            if run_start is None:
                run_start = prev_t
        else:
            if run_start is not None:
                run_len = t - run_start
                if run_len > STALL_MIN_MS:
                    stall_ms += run_len
                run_start = None
        prev_t = t
    if run_start is not None:
        run_len = active[-1][0] - run_start
        if run_len > STALL_MIN_MS:
            stall_ms += run_len
    stall_pct = 100.0 * stall_ms / active_span_ms

    # 3. reversals: excursions of the running extremum against `direction`, >= REVERSAL_MIN_UNITS
    reversals = 0
    rev_max = 0.0
    if active:
        extremum = active[0][1]
        in_exc = False
        exc_extreme = None
        for t, v, h in active:
            if direction > 0:
                if v > extremum:
                    extremum = v
                dip = extremum - v
                if dip >= REVERSAL_MIN_UNITS:
                    in_exc = True
                    exc_extreme = v if exc_extreme is None else min(exc_extreme, v)
                elif in_exc:
                    mag = extremum - exc_extreme
                    reversals += 1
                    rev_max = max(rev_max, mag)
                    in_exc, exc_extreme = False, None
            else:
                if v < extremum:
                    extremum = v
                rise = v - extremum
                if rise >= REVERSAL_MIN_UNITS:
                    in_exc = True
                    exc_extreme = v if exc_extreme is None else max(exc_extreme, v)
                elif in_exc:
                    mag = exc_extreme - extremum
                    reversals += 1
                    rev_max = max(rev_max, mag)
                    in_exc, exc_extreme = False, None
        if in_exc:
            mag = (extremum - exc_extreme) if direction > 0 else (exc_extreme - extremum)
            reversals += 1
            rev_max = max(rev_max, mag)

    # 4. terminal_err
    settle = find_settle_for_turn(turn, next_turn_start_ts, settle_events)
    b_final = window[-1][1]
    if settle is not None:
        expected = None
        for ts, val, trans in commands:
            if ts >= settle["ts_ms"] - 5:
                expected = val
                break
        if expected is not None:
            terminal_err = abs(b_final - expected)
        else:
            terminal_err = "settle-no-cmd"
    else:
        terminal_err = "no-settle"

    # 5. rubber_band: max deviation from final resting value, after last motion frame
    final_rest = window[-1][1]
    post = [s for s in window if s[0] > last_ts]
    rubber_band = max((abs(v - final_rest) for t, v, h in post), default=0.0)

    # 6. smoothness: |velocity discontinuities| > SMOOTH_JUMP_UNITS_PER_S across the whole window
    vel = []
    for i in range(1, len(window)):
        dt = (window[i][0] - window[i - 1][0]) / 1000.0
        if dt <= 0:
            continue
        vel.append((window[i][1] - window[i - 1][1]) / dt)
    smoothness = sum(1 for i in range(1, len(vel)) if abs(vel[i] - vel[i - 1]) > SMOOTH_JUMP_UNITS_PER_S)

    commands_sent = sum(1 for ts, val, trans in commands if (first_ts - 20) <= ts <= tail_hi)

    result.update(
        latency_ms=latency_ms, stall_pct=stall_pct, reversals=reversals, rev_max=rev_max,
        terminal_err=terminal_err, b_final=b_final, rubber_band=rubber_band,
        smoothness=smoothness, commands_sent=commands_sent, lost=_est_lost(turn),
    )
    return result


def _est_lost(turn):
    """Estimated frames lost within a turn from action_seq gaps (assumed 0-255 wrapping
    ZCL TSN counter, computed within this axis's motion-frame stream only)."""
    seqs = [e.get("action_seq") for e in turn if e.get("action_seq") is not None]
    lost = 0
    for i in range(1, len(seqs)):
        d = (seqs[i] - seqs[i - 1]) % 256
        if d >= 1:
            lost += d - 1
    return lost


def process_axis(axis_name, cfg, mqtt_events, ha_events):
    motion = sorted([e for e in mqtt_events if e.get("action") == cfg["motion"]
                      and e.get("action_position") is not None], key=lambda e: e["ts_ms"])
    settle = sorted([e for e in mqtt_events if e.get("action") == cfg["settle"]],
                     key=lambda e: e["ts_ms"])
    value_key = cfg["value_key"]
    commands = sorted(
        [(e["ts_ms"], e[value_key], e.get("transition"))
         for e in ha_events if e.get(value_key) is not None and e.get("service") == "turn_on"],
        key=lambda c: c[0])

    if not motion:
        return dict(axis=axis_name, turns=[], commands=len(commands), no_turns=True)

    unwrapped = unwrap_positions(motion)
    for ev, up in zip(motion, unwrapped):
        ev["pos_u"] = up

    turns = segment_turns(motion)

    if commands:
        t_lo = commands[0][0] - 50
        last_trans_ms = (commands[-1][2] or 0.0) * 1000.0
        t_hi = commands[-1][0] + max(2000.0, last_trans_ms + 1000.0)
        b_samples = sim_ramp(commands, t_lo, t_hi)
    else:
        b_samples = []

    turn_results = []
    for i, turn in enumerate(turns):
        next_start = turns[i + 1][0]["ts_ms"] if i + 1 < len(turns) else None
        turn_results.append(compute_turn_metrics(turn, settle, commands, b_samples, next_start))

    return dict(axis=axis_name, turns=turn_results, commands=len(commands), no_turns=False,
                b_samples_empty=(not b_samples))


# --------------------------------------------------------------------------------------
# report: printing
# --------------------------------------------------------------------------------------

def fmt(v, spec="{:.1f}"):
    if v is None:
        return "-"
    if isinstance(v, str):
        return v
    return spec.format(v)


def turn_flags(t):
    flags = []
    if t.get("latency_ms") is None:
        flags.append("LATENCY?")
    elif t["latency_ms"] >= THRESHOLDS["latency_ms"]:
        flags.append("LATENCY")
    if t.get("stall_pct") is not None and t["stall_pct"] >= THRESHOLDS["stall_pct"]:
        flags.append("STALL")
    if t.get("reversals", 0) > THRESHOLDS["reversals"]:
        flags.append("REVERSAL")
    te = t.get("terminal_err")
    if isinstance(te, str):
        flags.append("TERM?")
    elif te is not None and te > THRESHOLDS["terminal_err"]:
        flags.append("TERM")
    rb = t.get("rubber_band")
    if rb is not None and rb > THRESHOLDS["rubber_band"]:
        flags.append("RUBBERBAND")
    sm = t.get("smoothness")
    if sm is not None and sm > THRESHOLDS["smoothness"]:
        flags.append("SMOOTH")
    return flags


def print_axis_report(axis_result):
    axis = axis_result["axis"]
    if axis_result["no_turns"]:
        print(f"=== axis: {axis} — no turns (no motion frames captured) ===")
        return
    turns = axis_result["turns"]
    print(f"=== axis: {axis}  ({len(turns)} turn(s), {axis_result['commands']} HA command(s) captured) ===")
    if axis_result.get("b_samples_empty"):
        print("  NOTE: no HA commands seen for this axis -> B(t) unreconstructable, all metrics blank.")
    hdr = f"{'#':>2} {'dir':>4} {'frm':>3} {'lost':>4} {'cmds':>4} {'lat_ms':>7} {'stall%':>7} " \
          f"{'rev(n/max)':>11} {'term_err':>9} {'b_final':>8} {'rband':>6} {'smth':>4}  flags"
    print(hdr)
    for i, t in enumerate(turns, 1):
        rev = f"{t.get('reversals',0)}/{fmt(t.get('rev_max'))}"
        flags = ",".join(turn_flags(t)) or "-"
        print(f"{i:>2} {t.get('dir','-'):>4} {t.get('frames',0):>3} {t.get('lost',0):>4} "
              f"{t.get('commands_sent',0):>4} {fmt(t.get('latency_ms'),'{:.0f}'):>7} "
              f"{fmt(t.get('stall_pct')):>7} {rev:>11} {fmt(t.get('terminal_err')):>9} "
              f"{fmt(t.get('b_final')):>8} {fmt(t.get('rubber_band')):>6} "
              f"{fmt(t.get('smoothness'),'{:.0f}'):>4}  {flags}")


def print_session_summary(axis_results):
    print("=== session summary ===")
    total_turns = 0
    metric_pass = {k: 0 for k in THRESHOLDS}
    metric_n = {k: 0 for k in THRESHOLDS}
    for ar in axis_results:
        if ar["no_turns"]:
            continue
        for t in ar["turns"]:
            total_turns += 1
            if t.get("latency_ms") is not None:
                metric_n["latency_ms"] += 1
                if t["latency_ms"] < THRESHOLDS["latency_ms"]:
                    metric_pass["latency_ms"] += 1
            if t.get("stall_pct") is not None:
                metric_n["stall_pct"] += 1
                if t["stall_pct"] < THRESHOLDS["stall_pct"]:
                    metric_pass["stall_pct"] += 1
            metric_n["reversals"] += 1
            if t.get("reversals", 0) <= THRESHOLDS["reversals"]:
                metric_pass["reversals"] += 1
            te = t.get("terminal_err")
            if isinstance(te, (int, float)):
                metric_n["terminal_err"] += 1
                if te <= THRESHOLDS["terminal_err"]:
                    metric_pass["terminal_err"] += 1
            if t.get("rubber_band") is not None:
                metric_n["rubber_band"] += 1
                if t["rubber_band"] <= THRESHOLDS["rubber_band"]:
                    metric_pass["rubber_band"] += 1
            if t.get("smoothness") is not None:
                metric_n["smoothness"] += 1
                if t["smoothness"] <= THRESHOLDS["smoothness"]:
                    metric_pass["smoothness"] += 1
    if total_turns == 0:
        print("no turns across any axis.")
        return
    print(f"{total_turns} turn(s) scored.")
    labels = dict(latency_ms=f"latency <{THRESHOLDS['latency_ms']:.0f}ms",
                  stall_pct=f"stall <{THRESHOLDS['stall_pct']:.0f}%",
                  reversals="reversals 0",
                  terminal_err=f"terminal_err <={THRESHOLDS['terminal_err']:.0f}",
                  rubber_band=f"rubber_band <={THRESHOLDS['rubber_band']:.0f}",
                  smoothness=f"smoothness <={THRESHOLDS['smoothness']:.0f}/turn")
    for k, label in labels.items():
        n = metric_n[k]
        p = metric_pass[k]
        verdict = "PASS" if n and p == n else ("FLAG" if n else "n/a")
        print(f"  [{verdict:4}] {label:24} {p}/{n} turns passing")


def cmd_report(args):
    if not os.path.exists(args.session):
        sys.exit(f"ERROR: no such file: {args.session}")
    with open(args.session) as f:
        session = json.load(f)
    mqtt_events = session.get("mqtt_events", [])
    ha_events = session.get("ha_events", [])
    print(f"session: {args.session}  mqtt_events={len(mqtt_events)}  ha_events={len(ha_events)}")
    if not mqtt_events:
        print("no turns (zero MQTT motion frames in this session).")
        return
    axis_results = []
    for axis_name, cfg in AXES.items():
        ar = process_axis(axis_name, cfg, mqtt_events, ha_events)
        axis_results.append(ar)
        print_axis_report(ar)
    print()
    print_session_summary(axis_results)


# --------------------------------------------------------------------------------------
# main
# --------------------------------------------------------------------------------------

def main():
    ap = argparse.ArgumentParser(description="Objective dial-feel quantification harness.")
    sub = ap.add_subparsers(dest="cmd", required=True)

    cap = sub.add_parser("capture", help="record MQTT + HA command streams concurrently")
    cap.add_argument("--seconds", type=float, required=True)
    cap.add_argument("--out", required=True)
    cap.add_argument("--topic", default=None,
                     help="override the dial MQTT topic (e.g. the OEM dial for A/B captures)")
    cap.set_defaults(func=cmd_capture)

    rep = sub.add_parser("report", help="score a captured session")
    rep.add_argument("session")
    rep.set_defaults(func=cmd_report)


    args = ap.parse_args()
    args.func(args)


if __name__ == "__main__":
    main()

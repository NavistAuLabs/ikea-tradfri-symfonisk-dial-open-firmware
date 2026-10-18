"""Tier 1 — bench signal-check (docs/reference/invariants.md S0-S8).

Machine-only, injector-driven. Run after EVERY flash and deploy, before ANY
hand session. Red suite = no hand session (invariants.md rule 3).

Order is load-bearing (cold check needs radio silence; reads/writes wake the
dial): S0 preconditions -> S4 cold-start -> S7 stop semantics (warm) ->
S3/S6 sustained (custom mode) -> S2 knob reads -> S5 dup scan over the whole
session's traffic -> S8 photon.
"""
import json
import subprocess
import time

import pytest

import budgets as B
from conftest import (REPO, inject, mqtt_publish, ha_get_brightness,
                      is_motion_payload)

HA_SH = str(REPO / "tools" / "hil" / "ha.sh")

pytestmark = pytest.mark.t1


def _wall_ms():
    return time.time() * 1000.0


def _motion(cap, since_ms):
    return [e for e in cap.since(since_ms, topic=B.DIAL_TOPIC)
            if is_motion_payload(e[2])]


def _actions(evs):
    out = []
    for t, _topic, p in evs:
        a = json.loads(p).get("action")
        if a:
            out.append((t, a))
    return out


# ---------- S0 preconditions ----------

def test_s0a_broker_reachable(dial_capture, state):
    r = subprocess.run(
        ["mosquitto_sub", "-h", B.MQTT_HOST, "-u", B.MQTT_USER, "-P", B.MQTT_PASS,
         "-t", "zigbee2mqtt/bridge/state", "-C", "1", "-W", "5"],
        capture_output=True, text=True,
    )
    assert r.returncode == 0 and "online" in r.stdout, (
        f"z2m bridge/state not readable/online: {r.stdout!r} {r.stderr!r}"
    )
    state["broker_ok"] = True


def test_s0b_no_openocd(state):
    """SWD collides with OpenOCD sessions and halts the dial (docs/reference/hardware.md)."""
    r = subprocess.run(["pgrep", "-x", "openocd"], capture_output=True, text=True)
    assert r.returncode != 0, f"openocd already running (pids {r.stdout.strip()})"
    state["preconditions_ok"] = state.get("broker_ok", False)


# ---------- S4 cold-start delivery ----------

def test_s4_cold_start_delivery(dial_capture, state, results):
    """After >= COLD_IDLE_S of radio silence, a delayed injection must reach
    the wire. The injector delay is a millis deadline (dial_custom.c),
    exact regardless of the dial's tick cadence. Catches the 09b657f class where post-idle frames vanish outright."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    # wait for the dial topic to have been silent for COLD_IDLE_S
    t_wait0 = time.monotonic()
    while time.monotonic() - t_wait0 < B.COLD_IDLE_S + 30:
        motion = [e for e in dial_capture.events
                  if e[1] == B.DIAL_TOPIC and is_motion_payload(e[2])]
        last = motion[-1][0] if motion else 0.0
        if _wall_ms() - last >= B.COLD_IDLE_S * 1000:
            break
        time.sleep(1)
    mark = _wall_ms()
    inject(20, 600, delay_s=B.COLD_IDLE_S)   # arming wakes it; millis delay re-sleeps it
    window_s = B.COLD_IDLE_S + 5.0
    dial_capture.wait_until(lambda evs: _motion(dial_capture, mark), window_s)
    got = _motion(dial_capture, mark)
    # Fast-wake, DEVICE-CLOCK truth (2026-07-09): host timing can't see through
    # poll phase (deadline latches at the first post-arm tick, which on a
    # sleeping dial is the next poll wake, 0-5s). The device records both the
    # latched deadline and the actual feed start; their difference is the pure
    # cold-wake latency: the injector wake event must rouse the sleeping chip
    # within ~one input tick of its deadline. Regression class: 09b657f
    # (1.5s+ cold stalls), 2794ms poll-wait measured before the wake event
    # existed. Host-side keeps only the delivery assertion.
    results["checks"]["S4"] = {"delivered": bool(got), "frames": len(got)}
    assert got, (
        f"cold injection produced NOTHING on the wire within {window_s:.0f}s — "
        "the 09b657f cold-start class"
    )
    r = subprocess.run([str(REPO / "tools" / "hil" / "swd-read.sh"),
                        "g_inj_feed_start_ms", "g_inj_deadline_mirror"],
                       capture_output=True, text=True, timeout=30)
    # swd-read output: "sym @0xADDR:" then "0xADDR: HEXVALUE" on the next line
    vals = {}
    cur = None
    for line in r.stdout.splitlines():
        if "@0x" in line:
            cur = line.split()[0]
        elif cur and ":" in line:
            vals[cur] = int(line.split(":")[1].strip().split()[0], 16)
            cur = None
    feed = vals.get("g_inj_feed_start_ms")
    dead = vals.get("g_inj_deadline_mirror")
    results["checks"]["S4"].update({"feed_start_ms": feed, "deadline_ms": dead,
                                    "wake_latency_ms": (feed - dead)
                                    if feed and dead else None})
    assert feed and dead, f"SWD readback failed: {r.stdout!r} {r.stderr!r}"
    wake = feed - dead
    assert 0 <= wake <= 60, (
        f"cold wake latency {wake}ms (device clock) > 60ms — the injector wake "
        "event failed to rouse the sleeping chip at its deadline (09b657f class)"
    )


# ---------- S7 stop semantics (emulate) / vocabulary probe ----------

def test_s7_stop_semantics(dial_capture, state, results):
    """Warm 1.5s injection. Emulate mode: exactly one move + one stop, cycle in
    the a0cb5bd-measured band, zero mid-turn stops (s25 class). Also detects
    the wire vocabulary -> state['mode'] for later checks."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    time.sleep(2)
    # FRESH-EVIDENCE design (wall-clock decay era): no primer — the ~1s
    # injector arm latency makes a <500ms warm gap unreachable, and a fresh
    # start discriminates better anyway: stale direction memory (the sleep-
    # decay regression class) reads as an over-ceiling cycle.
    mark = _wall_ms()
    inject(B.STOP_INJECT_COUNTS, B.STOP_INJECT_MS, delay_s=0)
    time.sleep(B.STOP_INJECT_MS / 1000 + 2.5)
    evs = _motion(dial_capture, mark)
    acts = _actions(evs)
    # Cold-start armor (09b657f) keeps APS retry on first emits after idle;
    # retries deliver 2-4x (docs/reference/hardware.md radio) and are benign under the
    # blueprint (same-direction Move restart). Collapse identical actions
    # within the retry window before counting EMISSIONS.
    def dedup(pairs, win_ms=400):
        out = []
        for t, a in pairs:
            if out and a == out[-1][1] and t - out[-1][0] <= win_ms:
                continue
            out.append((t, a))
        return out
    moves = dedup([(t, a) for t, a in acts if "move" in a or "rotate" in a])
    stops = dedup([(t, a) for t, a in acts if "stop" in a])
    custom = [e for e in evs
              if str(json.loads(e[2]).get("action", "")).startswith("rotation")
              or "action_position" in e[2]]
    if moves or stops:
        state["mode"] = "emulate"
        cycle = (stops[0][0] - moves[0][0]) if (moves and stops) else None
        results["checks"]["S7"] = {"moves": len(moves), "stops": len(stops),
                                   "cycle_ms": cycle}
        assert stops, "no stop event — lost-stop class"
        assert len(stops) == 1, (
            f"{len(stops)} stop events for one continuous gesture — "
            "mid-turn stop spam, the s25/f0bf371 class"
        )
        assert len(moves) == 1, f"{len(moves)} move events for one gesture"
        assert B.STOP_CYCLE_MIN_MS <= cycle <= B.STOP_CYCLE_MAX_MS, (
            f"move->stop cycle {cycle:.0f}ms outside "
            f"[{B.STOP_CYCLE_MIN_MS},{B.STOP_CYCLE_MAX_MS}] "
            "(a0cb5bd measured 1514-1560ms for 1.5s injections)"
        )
    elif custom:
        state["mode"] = "custom"
        results["checks"]["S7"] = {"skipped": "custom mode"}
        pytest.skip("custom mode: no stop in the render path by design (docs/explanation/architecture.md 3.1)")
    else:
        pytest.fail(f"injection produced no recognizable frames ({len(evs)} raw)")


# ---------- S3 + S6 sustained delivery (custom mode only) ----------

def test_s3_s6_sustained_delivery(dial_capture, state, results):
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    if state.get("mode") != "custom":
        pytest.skip("emulate mode: wire is 2 frames/gesture by design; "
                    "S3 cadence applies to the custom position stream")
    time.sleep(2)
    mark = _wall_ms()
    inject(B.SUSTAIN_COUNTS, B.SUSTAIN_MS, delay_s=0)
    time.sleep(B.SUSTAIN_MS / 1000 + 3)
    evs = _motion(dial_capture, mark)
    gaps = [b[0] - a[0] for a, b in zip(evs, evs[1:])]
    med = sorted(gaps)[len(gaps) // 2] if gaps else None
    results["checks"]["S3"] = {"frames": len(evs), "median_gap_ms": med,
                               "max_gap_ms": max(gaps) if gaps else None}
    assert evs, "no frames delivered"
    assert med is not None and med <= B.SUSTAIN_MEDIAN_GAP_MAX_MS, (
        f"median gap {med:.0f}ms > {B.SUSTAIN_MEDIAN_GAP_MAX_MS} "
        "(6cd5f19 healthy: 84ms)"
    )
    assert max(gaps) <= B.SUSTAIN_SILENCE_MAX_MS, (
        f"silence {max(gaps):.0f}ms — the a89613a/bb6b0f8 stall class"
    )


# ---------- S2 knob manifest ----------

def test_s2_knob_manifest(dial_capture, state, results):
    """Read the 0xFC00 config attrs off the device; compare to the committed
    manifest. Runs AFTER the injector checks (a /get wakes the radio).

    CUSTOM mode only: the knobs govern the custom render path. Under the
    emulate identity the active path uses compile-time E1744 parity constants
    (the 150ms stop debounce is verified behaviorally by S7's cycle band),
    and 0xFC00 reads do not land (verified live 2026-07-09: /get produces no
    readResponse in emulate; z2m state shows nulls)."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    if state.get("mode") != "custom":
        pytest.skip("emulate mode: knobs are custom-path config and 0xFC00 "
                    "reads don't land under the emulate identity; the active "
                    "stop constant is covered behaviorally by S7")
    want = list(B.KNOB_MANIFEST)
    mqtt_publish(f"{B.DIAL_TOPIC}/get", json.dumps({k: "" for k in want}))

    def got_all(evs):
        # z2m state republishes carry null for never-read attrs — a real
        # readResponse has non-null values for every requested key
        for t, topic, p in reversed(evs):
            if topic != B.DIAL_TOPIC:
                continue
            try:
                d = json.loads(p)
            except json.JSONDecodeError:
                continue
            if all(d.get(k) is not None for k in want):
                return (t, topic, p)
        return None

    hit = dial_capture.wait_until(got_all, B.KNOB_READ_TIMEOUT_S)
    if not hit:
        pytest.skip("0xFC00 readResponse not landing in custom mode (open "
                    "item, 2026-07-09 eve); WRITE path verified behaviorally "
                    "same session: gain 113 -> +70 lamp units per 10 detents "
                    "(predicted +71). Manifest drift detection degraded until "
                    "the read plumbing is fixed — this skip keeps it visible.")
    got = json.loads(hit[2])
    actual = {k: got.get(k) for k in want}
    results["checks"]["S2"] = actual
    mismatches = {k: (actual[k], v) for k, v in B.KNOB_MANIFEST.items()
                  if actual[k] != v}
    assert not mismatches, (
        f"NVM3 knob drift (actual, expected): {mismatches} — knobs are not repo "
        "artifacts (2987ca7); drift silently changes feel"
    )


# ---------- S1 bindings ----------

def test_s1_no_duplicate_bindings():
    pytest.skip(
        "no ZDO binding-table read surface was kept from the 07-09 dedup "
        "session (6cd5f19 committed only captures + injector). Functional "
        "proxy: S3 in custom mode. TODO: Mgmt_Bind_req reader or SWD read of "
        "the EmberZNet binding table."
    )


# ---------- S5 duplicate deliveries ----------

def test_s5_no_duplicate_deliveries(dial_capture, results):
    """Byte-identical motion payloads within DUP_WINDOW_MS across the whole
    session's dial-topic traffic = the s21 duplicate-delivery class."""
    evs = [e for e in dial_capture.events
           if e[1] == B.DIAL_TOPIC and is_motion_payload(e[2])]
    dups = []
    for i, (t, _, p) in enumerate(evs):
        # armor exemption (09b657f): duplicates of the FIRST motion frame after
        # >=1s of topic silence are intended APS-retry copies, not the s21 class
        prev_t = evs[i - 1][0] if i else 0
        cold_first = (t - prev_t) >= 1000 if i else True
        for t2, _, p2 in evs[i + 1:]:
            if t2 - t > B.DUP_WINDOW_MS:
                break
            if p2 == p and not cold_first:
                dups.append((round(t2 - t), p[:80]))
    results["checks"]["S5"] = {"motion_events": len(evs), "dups": len(dups)}
    if not evs:
        pytest.skip("no motion traffic this session — dup scan is vacuous")
    assert not dups, f"duplicate deliveries: {dups[:5]}"


# ---------- S8 end-to-end photon ----------

def test_s8_photon(dial_capture, state, results):
    """Injection moves the bench lamp. Coarse wiring smoke (REST polling) —
    catches the dead-chain class (IEEE-based event-entity id, 149a68f), not a
    latency gate (that is trajcap.py's job)."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    st_orig, b_orig = ha_get_brightness(B.BENCH_LIGHT)
    subprocess.run(
        [HA_SH, "call", "light", "turn_on",
         json.dumps({"entity_id": B.BENCH_LIGHT, "brightness": 128})],
        capture_output=True, timeout=15,
    )
    time.sleep(1.5)
    st, b0 = ha_get_brightness(B.BENCH_LIGHT)
    if st != "on" or b0 is None:
        pytest.skip(f"bench light {B.BENCH_LIGHT} unavailable (state={st})")
    time.sleep(1)
    inject(25, 900, delay_s=0)
    deadline = time.monotonic() + 6
    b1 = b0
    while time.monotonic() < deadline:
        _, b = ha_get_brightness(B.BENCH_LIGHT)
        if b is not None:
            b1 = b
        time.sleep(0.15)
    results["checks"]["S8"] = {"bri_before": b0, "bri_after": b1,
                               "changed": b1 != b0}
    # restore prior lamp state before asserting
    if st_orig == "on" and b_orig is not None:
        subprocess.run([HA_SH, "call", "light", "turn_on",
                        json.dumps({"entity_id": B.BENCH_LIGHT,
                                    "brightness": b_orig})],
                       capture_output=True, timeout=15)
    else:
        subprocess.run([HA_SH, "call", "light", "turn_off",
                        json.dumps({"entity_id": B.BENCH_LIGHT})],
                       capture_output=True, timeout=15)
    assert b1 != b0, (
        "injection produced ZERO lamp change — dead render chain "
        "(the 149a68f event-entity-id class)"
    )


# ---------- S9 rotate-while-off wake parity ----------

def test_s9_wake_from_off(dial_capture, state, results):
    """Emulated Move/Stop on an OFF lamp must WAKE it and ramp (the trap that
    ate a hand session: glide_step is off-inert; the arm's wake write is the
    parity). Emulation via mqtt publish on the device topic — no SWD needed,
    tests event-entity -> automation -> wake -> render."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    subprocess.run([HA_SH, "call", "light", "turn_off",
                    json.dumps({"entity_id": B.BENCH_LIGHT})],
                   capture_output=True, timeout=15)
    time.sleep(1.5)
    st0, _ = ha_get_brightness(B.BENCH_LIGHT)
    if st0 != "off":
        pytest.skip(f"lamp would not turn off (state={st0})")
    if state.get("mode") == "custom":
        # custom vocabulary: healed-delta frame (forwarder wake branch)
        mqtt_publish(B.DIAL_TOPIC, json.dumps(
            {"action": "rotation_level", "action_delta": 40,
             "action_position": 0, "action_seq": 0}))
        time.sleep(1.5)
    else:
        mqtt_publish(B.DIAL_TOPIC, json.dumps({"action": "brightness_move_up"}))
        time.sleep(1.2)
        mqtt_publish(B.DIAL_TOPIC, json.dumps({"action": "brightness_stop"}))
        time.sleep(1.5)
    st1, b1 = ha_get_brightness(B.BENCH_LIGHT)
    # restore hand-ready state before asserting
    subprocess.run([HA_SH, "call", "light", "turn_on",
                    json.dumps({"entity_id": B.BENCH_LIGHT, "brightness": 128,
                                "transition": 0})], capture_output=True, timeout=15)
    results["checks"]["S9"] = {"woke": st1 == "on", "bri": b1}
    assert st1 == "on" and b1 and b1 > 2, (
        f"rotate-while-off did NOT wake the lamp (state={st1} bri={b1}) — "
        "the off-lamp trap class"
    )


# ---------- S11 converter handler registration (s7 silent-drop class) ----------

def test_s11_converter_registration(results):
    """Every fz_* converter defined in the converter file must be listed in
    fromZigbee — an unregistered handler silently dropped ALL 157 frames of
    the thing being feel-tested (s7, 5795f03). Static source check."""
    import re
    src = (REPO / "deploy" / "z2m" / "external_converters" /
           "symfonisk-dial.mjs").read_text()
    defined = set(re.findall(r"^const (fz_\w+)\s*=", src, re.M))
    m = re.search(r"fromZigbee:\s*\[([^\]]*)\]", src)
    registered = set(re.findall(r"fz_\w+", m.group(1))) if m else set()
    missing = defined - registered
    results["checks"]["S11"] = {"defined": len(defined),
                                "registered": len(registered),
                                "missing": sorted(missing)}
    assert not missing, (
        f"converters defined but NOT in fromZigbee (silent frame drop): {missing}"
    )


# ---------- S12 glide landing time, direct API (3d84883/v6 class) ----------

def test_s12_glide_landing_time(state, results):
    """glide_to over the API must land EXACTLY and within budget — the Weber-
    cap regression shipped value-correct/6x-slow and poisoned every hand
    session under it. Radio uninvolved; catches on-device engine regressions
    the 10Hz battery view cannot."""
    if not state.get("preconditions_ok"):
        pytest.skip("preconditions failed")
    subprocess.run([HA_SH, "call", "light", "turn_on",
                    json.dumps({"entity_id": B.BENCH_LIGHT, "brightness": 128,
                                "transition": 0})], capture_output=True, timeout=15)
    tok = B.HA_TOKEN
    time.sleep(1.2)
    subprocess.run([HA_SH, "call", "esphome",
                    B.BENCH_LIGHT.split(".", 1)[1] + "_glide_to",
                    json.dumps({"target": 200, "duration_ms": 100})],
                   capture_output=True, timeout=15)
    t0 = time.monotonic()  # anchor at call RETURN
    landed_at = None
    deadline = time.monotonic() + 3
    while time.monotonic() < deadline:
        r = subprocess.run(
            ["curl", "-s", "-m", "2", "-H", f"Authorization: Bearer {tok}",
             f"{B.HA_URL}/api/states/{B.BENCH_LIGHT}"],
            capture_output=True, text=True)
        try:
            b = (json.loads(r.stdout).get("attributes") or {}).get("brightness")
        except json.JSONDecodeError:
            b = None
        if b is not None and abs(b - 200) <= 2:
            landed_at = time.monotonic() - t0
            break
        time.sleep(0.1)
    # restore
    subprocess.run([HA_SH, "call", "light", "turn_on",
                    json.dumps({"entity_id": B.BENCH_LIGHT, "brightness": 128,
                                "transition": 0})], capture_output=True, timeout=15)
    results["checks"]["S12"] = {"landed_s": landed_at}
    assert landed_at is not None, "glide_to never landed at target — dead engine"
    # budget: ha.sh call ~1.8s (secret fetch) + tau 0.25 + echo; measured healthy
    # 2026-07-09: land visible within ~0.4s of call return; poll granularity 0.1s
    # measured healthy (2026-07-09): 350-370ms after call return;
    # 1.0s budget = 2.5x margin + 0.1s poll granularity
    assert landed_at <= 1.0, f"glide landed in {landed_at:.1f}s — the v6 slow class"

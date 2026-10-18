#!/usr/bin/env python3
"""Reference implementation + property tests for the lamp glide policy (docs/explanation/architecture.md §3.2).

THE RULE (2026-07-09): no glide policy ships until this corpus passes. The ESPHome
lambda in deploy/esphome/common-light-glide.yaml must implement EXACTLY this
arithmetic (same constants, same order of operations); this file is the reference.

Policy v4 ("latched-tau"):
  - target = exact accumulated sum of deltas (hand-truth; arrival timing irrelevant;
    stated per-step durations IGNORED — a batching sender's claims don't sum to real
    time, proven twice on this bench).
  - When the target changes: latch rate = |target - cur| / TAU  (floored at
    RATE_FLOOR). Rate stays latched until arrival or the next target change —
    LINEAR approach, arrival in exactly TAU, no exponential tail.
  - Each 16 ms tick: step toward target by rate*dt, but never more than
    SMOOTH_CAP(cur) = max(2.8% of level, 2.0 units) per tick — the DALI/Weber
    perceptual quantum. Smoothness is true by construction; giant backlogs catch up
    at the fastest smooth speed instead of slamming.

Physical envelope this implies (encoded in the gates, not wished away):
  - While turning: light follows at distance ≈ input_rate * TAU.
  - After the last event: arrival in ≤ TAU, unless the remaining distance exceeds
    what smooth-capped speed covers in TAU — then time = smooth-capped catch-up.
"""
import json, math, sys, glob, os

TAU = 0.25          # s — latched time-to-target
TICK = 0.016        # s — ESPHome main loop
FLOOR, CEIL = 1.0, 254.0

# v7 LOG-SPACE TRAVERSAL (2026-07-09, hand-driven): the eye tracks RATIOS
# (Lutron perceived%=sqrt(measured%); DALI equal-2.8%-ratio steps — see
# docs/explanation/research/dimming-perception.md). v6 walked unit-space
# linearly: perceptually sluggish at the top, lurchy at the bottom (hand
# verdict). v7 latches rate in nats/s and steps cur *= exp(rate*dt) — equal
# wall-time buys equal perceived change at every level. Targets stay
# unit-space exact (endpoint law unchanged).
LOG_RATE_FLOOR = 0.30  # nats/s — finish crispness: a 2.8% residue lands <=92ms
LOG_RATE_MAX = 26.0    # nats/s — slam guard: full ln(254) range in ~213ms
# v7.2 REGIME SPLIT (hand round 2026-07-09 evening: v7.1's floor snapped
# small moves at every level). Below the lamp's visibility knee the eye sees
# ~nothing (PWM/gamma floor: docs/explanation/research/esphome-light-internals.md) — perceptual easing is wasted there and
# reads as dead time; traverse it briskly and linearly, like the stock
# blueprint does. At and above the knee, the log law owns everything,
# including small moves (gentle fine-tuning — v7.1 broke this).
DARK_KNEE = 40.0        # bri — top of the ~invisible band (docs/explanation/design/b1-perceptual-delta-design.md)
DARK_RATE = 130.0       # units/s below the knee, BOTH directions (v7.3):
                         # symmetric — the hand's oldest invariant is same
                         # move = same change; v7.2's brisk-up/eased-down
                         # asymmetry ratcheted under bottom wiggles (wire-
                         # verified 2026-07-09 evening). 130 also keeps
                         # big-jump-down inside the 0.40s feel ceiling.
RATE_MAX = 1200.0      # units/s — v6 top-end slam guard, still binds at high b
                        # where exp steps are large in units

# v8 PERCEPTUAL TARGET LAW (B1, decision 2026-07-11 — design:
# docs/explanation/design/b1-perceptual-delta-design.md). Implemented
# in deploy/esphome/common-light-glide.yaml; main() gates BOTH laws.
# One wire delta unit = one equal PERCEIVED increment at any brightness:
# identity below the dark knee (wire units ARE brightness units where the
# PWM/gamma floor makes ratio steps invisible — same doctrine as the v7.2
# tick-law regime split, position edition; also keeps v8 == live-linear
# below the knee so the hand A/B varies exactly one thing), logarithmic
# above. Normalized so FULL=254 wire units = full range from anywhere
# (preserves the live "gain 113 = one rotation = full range" calibration).
P_FULL = 254.0
P_DARK_SPAN = DARK_KNEE - FLOOR           # identity zone width, wire units
P_A = (P_FULL - P_DARK_SPAN) / math.log(CEIL / DARK_KNEE)  # ~116.31

def p_to(b):    # brightness -> perceptual position (wire units)
    if b < DARK_KNEE:
        return b - FLOOR
    return P_DARK_SPAN + P_A * math.log(b / DARK_KNEE)

def p_from(u):  # perceptual position -> brightness
    if u < P_DARK_SPAN:
        return FLOOR + u
    return DARK_KNEE * math.exp((u - P_DARK_SPAN) / P_A)

def smooth_cap(cur):
    return RATE_MAX * TICK   # units per tick (top-end guard)

# ── CT AXIS (glide_ct, 2026-07-13): LINEAR LATCHED-TAU IN MIREDS ────────────
# The mired scale is reciprocal-kelvin BECAUSE equal mired steps are ~equally
# perceived color steps — that is the scale's design purpose — so "linear in
# mireds" IS the CT analog of v7's log-space brightness law; no second
# perceptual mapping. Same latch shape as brightness: on each target change,
# rate = |target-cur| / TAU, floored (finish crispness) and capped (slam
# guard). Rails are the LAMP'S TRAITS (the lambda reads get_min/max_mireds at
# run time); the sim models the bench lamp's actual cwww range — 3000 K warm
# / 5700 K cold whites (the lamp's ESPHome device config).
CT_QUANTUM = 10.0            # mireds — HISTORICAL derivation input only: one
                             # encoder count at the ct_gain_x16=160 default the
                             # floor was first derived against. The live gain is
                             # 64 (4 mireds/count, hand-tuned 2026-07-13: "a bit
                             # coarse" at 160 -> "thats good" at 64); the floor
                             # was deliberately KEPT through that tune because
                             # the hand approved the resulting feel — it is now
                             # a feel constant in its own right (M7/M12: its
                             # original derivation argument expired with the
                             # gain; its current basis is the hand verdict).
CT_RATE_FLOOR = CT_QUANTUM / 0.092   # = 108.7 mireds/s finish-crispness floor
                             # (analog of the brightness 0.30 nats/s ≡ 2.8%/92ms)
CT_SPAN_TIME = 0.213         # s — full-span traverse time at the rate cap;
                             # matches the brightness law's full-range tempo
                             # (ln(254)/26 nats/s ≈ 213ms). cap = span/this.
CT_MIN = 1e6 / 5700.0        # ≈175.44 mireds (bench lamp cold-white limit)
CT_MAX = 1e6 / 3000.0        # ≈333.33 mireds (bench lamp warm-white limit)

class GlideCT:
    def __init__(self, start, tmin=CT_MIN, tmax=CT_MAX):
        self.cur = float(start)
        self.target = float(start)
        self.rate = 0.0
        self.active = False
        self.tmin, self.tmax = float(tmin), float(tmax)

    def step_event(self, delta):
        base = self.target if self.active else self.cur
        self.target = min(self.tmax, max(self.tmin, base + delta))
        rmax = (self.tmax - self.tmin) / CT_SPAN_TIME
        self.rate = min(max(abs(self.target - self.cur) / TAU, CT_RATE_FLOOR), rmax)
        self.active = True

    def tick(self):
        if not self.active:
            return 0.0
        err = self.target - self.cur
        step = min(self.rate * TICK, abs(err))
        nxt = self.cur + math.copysign(step, err)
        s = nxt - self.cur
        self.cur = nxt
        if abs(self.target - self.cur) < 1e-9:
            self.cur = self.target
            self.active = False
        return s

class Glide:
    def __init__(self, start, perceptual=False):
        self.cur = float(start)
        self.target = float(start)
        self.rate = 0.0
        self.active = False
        self.perceptual = perceptual

    def step_event(self, delta):
        base = self.target if self.active else self.cur
        if self.perceptual:
            # v8: accumulate in position space (exact integral of wire units,
            # same self-healing shape as the linear law), clamp at the
            # position rails, map back. Monotone P => identical rail behavior.
            u = min(P_FULL, max(0.0, p_to(base) + delta))
            self.target = min(CEIL, max(FLOOR, p_from(u)))
        else:
            self.target = min(CEIL, max(FLOOR, base + delta))
        dist_log = abs(math.log(self.target) - math.log(self.cur))
        self.rate = min(max(dist_log / TAU, LOG_RATE_FLOOR), LOG_RATE_MAX)  # nats/s
        self.active = True

    def tick(self):
        if not self.active:
            return 0.0
        err_log = math.log(self.target) - math.log(self.cur)
        if self.cur < DARK_KNEE:
            # dark band: linear and brisk BOTH directions (v7.3 symmetry) —
            # perceptual easing is wasted where the eye sees nothing, and
            # asymmetric tempo under alternating input ratchets (v7.2 defect).
            # v7.3.1: rate is at least what the log law will run at the knee,
            # so big moves don't SURGE at the boundary (continuity).
            rate_u = max(DARK_RATE, DARK_KNEE * self.rate)
            step_u = min(rate_u * TICK, abs(self.target - self.cur))
            nxt = self.cur + math.copysign(step_u, err_log)
        else:
            dstep = min(self.rate * TICK, abs(err_log))
            nxt = self.cur * math.exp(dstep if err_log > 0 else -dstep)
        # v6 unit-space slam guard still applies at the top end
        if abs(nxt - self.cur) > smooth_cap(self.cur):
            nxt = self.cur + math.copysign(smooth_cap(self.cur), err_log)
        step = nxt - self.cur
        self.cur = nxt
        if abs(math.log(self.target) - math.log(self.cur)) < 1e-9:
            self.cur = self.target
            self.active = False
        return step

def run(events, start=100.0, tail=2.0, perceptual=False):
    g = Glide(start, perceptual)
    t_end = events[-1][0] + tail
    t, ei = 0.0, 0
    tl = []  # (t, cur_before_tick, target_now, step_signed)
    while t <= t_end:
        while ei < len(events) and events[ei][0] <= t:
            g.step_event(events[ei][1])
            ei += 1
        before, tgt = g.cur, g.target
        g.tick()
        tl.append((t, before, tgt, g.cur - before))
        t += TICK
    return g, tl

def check(name, events, start=100.0, ratio_gate=False, perceptual=False):
    g, tl = run(events, start, perceptual=perceptual)
    failures = []
    # scenario-conditioned gates match the bare scenario name — the p8: prefix
    # must not silently skip them (that would be losing coverage by renaming)
    short = name[3:] if name.startswith("p8:") else name

    # G-end: rail-aware sequential endpoint — v8 accumulates in position space
    # (the endpoint law IS the target law; both clamp at the same rails)
    if perceptual:
        exp_u = p_to(start)
        for _, d in events:
            exp_u = min(P_FULL, max(0.0, exp_u + d))
        exp = min(CEIL, max(FLOOR, p_from(exp_u)))
    else:
        exp = start
        for _, d in events:
            exp = min(CEIL, max(FLOOR, exp + d))
    if abs(g.cur - exp) > 1e-6:
        failures.append(f"G-end: final {g.cur:.3f} != expected {exp:.3f}")

    # G-mono + G-smooth: per tick, step toward CURRENT target, never past it,
    # never above the perceptual quantum.
    for t, before, tgt, step in tl:
        err = tgt - before
        if abs(step) < 1e-12:
            continue
        if math.copysign(1, step) != math.copysign(1, err):
            failures.append(f"G-mono: moved away from target at t={t:.3f}")
            break
        if abs(step) - abs(err) > 1e-9:
            failures.append(f"G-mono: overshoot at t={t:.3f}")
            break
        if abs(step) > smooth_cap(before) + 1e-9:
            failures.append(f"G-smooth: step {abs(step):.2f} > cap {smooth_cap(before):.2f} at t={t:.3f}")
            break

    # G-lag (following distance): error never exceeds what the latched policy
    # permits — recent-input-rate*TAU + one event's worth of slack — measured over
    # a sliding 500 ms input-rate window; and error must be DECREASING whenever no
    # event arrived in the last TAU (catch-up makes progress).
    ev = events
    def input_rate(t):
        lo = t - 0.5
        s = sum(abs(d) for et, d in ev if lo <= et <= t)
        return s / 0.5
    biggest = max(abs(d) for _, d in ev)
    for t, before, tgt, step in tl:
        allow = input_rate(t) * (TAU + 0.05) + biggest + 6.0
        # v8: input_rate/biggest/slack are WIRE units — compare against the
        # error measured in the same (position) space, or the check is
        # dimensionally meaningless once the mapping is non-identity.
        err_w = abs(p_to(tgt) - p_to(before)) if perceptual else abs(tgt - before)
        if err_w > allow:
            # permitted while catch-up is progressing fast enough to land within
            # ~TAU — v7: progress is guaranteed in LOG space (that is the
            # perceptual invariant); unit progress is intentionally slow at low
            # levels on upward catches and fast at high levels.
            log_err = abs(math.log(tgt) - math.log(before))
            log_step = abs(math.log(before + step) - math.log(before)) if step else 0.0
            needed = min(log_err / TAU, LOG_RATE_MAX) * TICK * 0.9
            if log_step < needed and abs(step) > 1e-12:
                failures.append(f"G-lag: err {abs(tgt-before):.1f} > allow {allow:.1f} "
                                f"at t={t:.3f} progressing below policy speed")
                break

    # G-settle: after the last event, arrival within max(TAU, smooth-capped time) + margin
    last_t = events[-1][0]
    err_at_last = None
    for t, before, tgt, _ in tl:
        if t >= last_t:
            err_at_last = abs(tgt - before)
            break
    # v7: catch-up time is bounded in the LOG domain — full range <= ln(254)/
    # LOG_RATE_MAX ~= 213ms — so the budget is simply TAU-or-log-time
    log_err = math.log1p((err_at_last or 0) / max(min(g.cur, CEIL), FLOOR))
    budget = max(TAU, abs(log_err) / LOG_RATE_MAX) + 0.1
    settled = [t for t, before, tgt, _ in tl if t > last_t and abs(tgt - before) <= 1.0]
    took = (settled[0] - last_t) if settled else math.inf
    if took > budget:
        failures.append(f"G-settle: {took:.3f}s (budget {budget:.3f}s, err@last {err_at_last:.1f})")
    # Hard feel ceiling: EVERY scenario must land ≤ 0.40 s after its last event —
    # the lamp-side latency gate the corpus lacked (2026-07-09: value-only proofs
    # let a 6-9x landing-time regression through).
    if took > 0.40:
        failures.append(f"G-latency: landed {took:.3f}s after last event (gate 0.400s)")

    # G-ratio (v7, the reason this policy exists): STEADY-INPUT scenarios only —
    # on real hand replays the ratio variance IS the hand's variance (correct
    # tracking). Asserts: constant input rate renders perceptually even motion
    # at every level. NOTE (2026-07-09): per-detent step SIZING across levels is
    # a separate, unaddressed perceptual law — future divergence, own A/B.
    logsteps = [abs(math.log((before + st) / before))
                for t, before, tgt, st in tl
                if abs(st) > 1e-9 and 0.3 < t < events[-1][0] - 0.3]
    if ratio_gate and len(logsteps) > 20:
        mean = sum(logsteps) / len(logsteps)
        var = sum((x - mean) ** 2 for x in logsteps) / len(logsteps)
        cv = (var ** 0.5) / mean if mean > 0 else 0.0
        if cv > 0.45:
            failures.append(f"G-ratio: log-step CV {cv:.2f} > 0.45 — perceived "
                            "motion uneven across levels")

    # G-darkzone: rises out of the bottom must clear the invisible band fast —
    # <=0.25s below bri 40 when input is pushing upward (UNIT_RATE_FLOOR's job)
    if short in ("from-off-rise", "big-jump-up", "full-range"):
        # G-continuity (v7.3.1): unit speed must not jump >1.8x between
        # adjacent moving ticks when crossing the knee upward
        prev = None
        for t, before, tgt, st in tl:
            if abs(st) > 1e-9:
                if prev and prev[1] < 40 <= before and abs(st) > 1.8 * abs(prev[0]) + 1e-9:
                    failures.append(f"G-continuity: speed surge x{abs(st)/abs(prev[0]):.1f} "
                                    f"crossing the knee at t={t:.2f}")
                    break
                prev = (st, before)

    if short == "knee-wiggle":
        # G-symmetric: symmetric alternating input => near-zero net drift.
        # v7.2's up-fast/down-slow asymmetry ratcheted upward here.
        if abs(g.cur - start) > 8.0:
            failures.append(f"G-symmetric: net drift {g.cur - start:+.1f}u "
                            "from symmetric wiggle — asymmetric tempo ratchet")

    if short == "visible-fine-tune":
        # G-gentle (the v7.1 defect pin): at/above the knee, small moves obey
        # the LOG law — nothing may exceed the latched log rate's unit speed
        # by more than rounding; the dark-band linear rate must never leak up
        for t, before, tgt, st in tl:
            if before >= DARK_KNEE and abs(st) > 0 and \
               abs(st) / TICK > 100.0 and abs(tgt - before) < 12:
                failures.append(f"G-gentle: {abs(st)/TICK:.0f}u/s on a small "
                                f"move at bri {before:.0f} — dark-band rate "
                                "leaked above the knee (v7.1 defect)")
                break

    if short == "from-off-rise":
        dwell = sum(TICK for t, before, tgt, st in tl
                    if before < 40 and tgt > before and abs(st) > 1e-12)
        if dwell > 0.25:
            failures.append(f"G-darkzone: {dwell:.2f}s below bri40 on a rise "
                            "(gate 0.25s) — invisible crawl from off")

    status = "PASS" if not failures else "FAIL"
    print(f"{status:4s} {name}: {len(events)} events, final {g.cur:.1f}, settle "
          f"{took if took != math.inf else -1:.3f}s")
    for f in failures:
        print(f"       {f}")
    return not failures

def run_ct(events, start, tail=2.0):
    g = GlideCT(start)
    t_end = events[-1][0] + tail
    t, ei = 0.0, 0
    tl = []  # (t, cur_before_tick, target_now, step_signed)
    while t <= t_end:
        while ei < len(events) and events[ei][0] <= t:
            g.step_event(events[ei][1])
            ei += 1
        before, tgt = g.cur, g.target
        g.tick()
        tl.append((t, before, tgt, g.cur - before))
        t += TICK
    return g, tl

def check_ct(name, events, start):
    g, tl = run_ct(events, start)
    failures = []
    rmax = (g.tmax - g.tmin) / CT_SPAN_TIME

    # G-ct-end: sequential rail-clamped sum — the endpoint law IS the target law
    exp = start
    for _, d in events:
        exp = min(g.tmax, max(g.tmin, exp + d))
    if abs(g.cur - exp) > 1e-6:
        failures.append(f"G-ct-end: final {g.cur:.3f} != expected {exp:.3f}")

    # G-ct-mono + G-ct-smooth: toward current target, never past it, never
    # faster than the slam cap per tick
    for t, before, tgt, step in tl:
        err = tgt - before
        if abs(step) < 1e-12:
            continue
        if math.copysign(1, step) != math.copysign(1, err):
            failures.append(f"G-ct-mono: moved away from target at t={t:.3f}")
            break
        if abs(step) - abs(err) > 1e-9:
            failures.append(f"G-ct-mono: overshoot at t={t:.3f}")
            break
        if abs(step) > rmax * TICK + 1e-9:
            failures.append(f"G-ct-smooth: step {abs(step):.1f} > cap "
                            f"{rmax * TICK:.1f} mireds/tick at t={t:.3f}")
            break

    # G-ct-settle: after the last event, arrival within max(TAU, capped
    # catch-up time) + margin; and the hard 0.40s feel ceiling (value-only
    # proofs let a 6-9x landing-time regression through — 3d84883).
    last_t = events[-1][0]
    err_at_last = None
    for t, before, tgt, _ in tl:
        if t >= last_t:
            err_at_last = abs(tgt - before)
            break
    budget = max(TAU, (err_at_last or 0.0) / rmax) + 0.1
    settled = [t for t, before, tgt, _ in tl
               if t > last_t and abs(tgt - before) <= 1.0]
    took = (settled[0] - last_t) if settled else math.inf
    if took > budget:
        failures.append(f"G-ct-settle: {took:.3f}s (budget {budget:.3f}s, "
                        f"err@last {err_at_last:.1f})")
    if took > 0.40:
        failures.append(f"G-ct-latency: landed {took:.3f}s after last event "
                        "(gate 0.400s)")

    # G-ct-symmetric: alternating input => no net drift (linear space makes
    # this true by construction — pinned so a future law change can't lose it;
    # the brightness v7.2 asymmetry ratchet is the ancestor defect)
    if name == "ct-wiggle" and abs(g.cur - start) > 1e-6:
        failures.append(f"G-ct-symmetric: net drift {g.cur - start:+.2f} "
                        "mireds from symmetric wiggle")

    status = "PASS" if not failures else "FAIL"
    print(f"{status:4s} {name}: {len(events)} events, final {g.cur:.1f}, settle "
          f"{took if took != math.inf else -1:.3f}s")
    for f in failures:
        print(f"       {f}")
    return not failures

def ct_scenarios():
    # deltas in mireds; typical wire: ~10ms..100ms emit windows, one count =
    # CT_QUANTUM mireds, moderate held-turn ~5 counts/emit at 10Hz
    span = CT_MAX - CT_MIN
    s = {}
    # steady streams stay IN RANGE (start overrides below, span ~158 mireds)
    # so sustained unclamped tracking is exercised; rails get their own scenario
    s["ct-steady-warm"] = [(i * 0.1, 10.0) for i in range(14)]      # min+140
    s["ct-steady-cool"] = [(i * 0.1, -10.0) for i in range(14)]     # max-140
    s["ct-rail-clamp"] = ([(i * 0.1, 40.0) for i in range(8)] +
                          [(1.0 + i * 0.1, -40.0) for i in range(4)])
    s["ct-batched-pairs"] = [x for i in range(8) for x in
                             ((i * 0.2, 30.0), (i * 0.2 + 0.014, 30.0))]
    s["ct-flip"] = ([(i * 0.1, 40.0) for i in range(8)] +
                    [(0.9 + i * 0.1, -40.0) for i in range(8)])
    s["ct-stop-resume"] = ([(i * 0.1, 30.0) for i in range(6)] +
                           [(1.6 + i * 0.1, 30.0) for i in range(6)])
    s["ct-wake-flush"] = ([(1.4 + i * 0.008, 60.0) for i in range(6)] +
                          [(1.6 + i * 0.1, 30.0) for i in range(8)])
    s["ct-full-span-warm"] = [(0.0, span)]
    s["ct-full-span-cool"] = [(0.0, -span)]
    s["ct-fine-tune"] = [(0.0, CT_QUANTUM), (0.8, -CT_QUANTUM), (1.6, CT_QUANTUM)]
    s["ct-wiggle"] = [(i * 0.3, 30.0 if i % 2 == 0 else -30.0) for i in range(12)]
    return s

def synthetic_scenarios():
    s = {}
    s["steady-up-10hz"] = [(i * 0.1, 9.0) for i in range(20)]
    s["batched-pairs"] = [x for i in range(10) for x in
                          ((i * 0.2, 9.0), (i * 0.2 + 0.014, 9.0))]
    s["wake-flush"] = ([(1.4 + i * 0.008, 40.0) for i in range(6)] +
                       [(1.6 + i * 0.1, 9.0) for i in range(8)])
    s["flip"] = [(i * 0.1, 9.0) for i in range(8)] + [(0.9 + i * 0.1, -9.0) for i in range(8)]
    s["stop-resume"] = ([(i * 0.1, 9.0) for i in range(6)] +
                        [(1.6 + i * 0.1, 9.0) for i in range(6)])
    s["rail-clamp"] = [(i * 0.1, 40.0) for i in range(8)] + [(1.0 + i * 0.1, -9.0) for i in range(4)]
    s["slow-creep"] = [(i * 0.35, 3.0) for i in range(12)]
    # big single moves (glide_to-class + giant catch-ups) — the class the old corpus lacked
    s["big-jump-up"] = [(0.0, 150.0)]
    s["big-jump-down"] = [(0.0, -180.0)]
    s["full-range"] = [(0.0, 253.0)]
    # from-off rise (hand 2026-07-09): wake lands ~15, steady up input; the
    # G-darkzone gate bounds time spent below the lamp's ~bri-40 emission floor
    s["from-off-rise"] = [(i * 0.1, 6.63) for i in range(20)]
    # v7.1.1 (hand: "weird at the bottom"): falls must keep the log ease —
    # no floor snap; low fine-tuning stays gentle
    s["fall-to-dark"] = [(i * 0.1, -6.63) for i in range(18)]
    s["visible-fine-tune"] = [(0.0, 6.63), (0.8, -6.63), (1.6, 6.63)]
    # v7.3: alternating input around the knee must not ratchet (G-symmetric)
    s["knee-wiggle"] = [(i * 0.3, 6.63 if i % 2 == 0 else -6.63) for i in range(12)]
    return s

def capture_replays():
    out = {}
    base = os.environ.get("FEEL_BASELINES_DIR")  # optional hand-capture corpus
    if not base:
        return out
    for p in sorted(glob.glob(os.path.join(base, "*p1-shotcalling*.json"))):
        try:
            d = json.load(open(p))
        except Exception:
            continue
        evs = [(e["ts_ms"], e.get("delta")) for e in d.get("ha_events", [])
               if e.get("service") == "glide_step" and e.get("delta") is not None]
        if len(evs) < 5:
            continue
        t0 = evs[0][0]
        out[os.path.basename(p)] = [((t - t0) / 1000.0, float(dl)) for t, dl in evs]
    return out

def check_v8_properties():
    """B1 structural gates on the mapping itself (exact math, no simulation).
    Design: docs/explanation/design/b1-perceptual-delta-design.md."""
    failures = []
    DET = P_FULL / 36.0   # one detent in wire units at the gain-113 calibration

    # G-p8-even: one detent from any level at/above the knee = the same
    # brightness RATIO (the Weber-true property — the reason v8 exists).
    ratios, b = [], DARK_KNEE
    while p_to(b) + DET <= P_FULL:
        ratios.append(p_from(p_to(b) + DET) / b)
        b += 5.0
    if max(ratios) / min(ratios) - 1.0 > 1e-9:
        failures.append(f"G-p8-even: detent ratio varies {min(ratios):.6f}.."
                        f"{max(ratios):.6f} above the knee")

    # G-p8-traverse: full-range calibration — 254 wire units from FLOOR lands
    # CEIL, whether as one jump or 36 equal detents (accumulation exactness).
    if abs(p_from(min(P_FULL, p_to(FLOOR) + P_FULL)) - CEIL) > 1e-6:
        failures.append("G-p8-traverse: +254u from FLOOR misses CEIL")
    u = p_to(FLOOR)
    for _ in range(36):
        u = min(P_FULL, u + DET)
    if abs(p_from(u) - CEIL) > 1e-4:
        failures.append(f"G-p8-traverse: 36 detents from FLOOR land "
                        f"{p_from(u):.4f} != CEIL")

    # G-p8-return: unclamped +u/-u walks return exactly (no ratchet — the
    # knee-wiggle class, position edition; P/P-inv are exact inverses).
    u0 = p_to(100.0)
    u = u0
    for d in (50.0, 30.0, -20.0, 60.0, -120.0):   # sums to 0, stays in (0,254)
        u = u + d
    if abs(p_from(u) - 100.0) > 1e-9:
        failures.append(f"G-p8-return: walk returns {p_from(u):.9f} != 100")

    # G-p8-live: a full detent moves brightness >= 1.0 unit from ANY level
    # (no dead detents; minimum is ~2.5u just above the knee).
    b = FLOOR
    while p_to(b) + DET <= P_FULL:
        mv = p_from(p_to(b) + DET) - b
        if mv < 1.0:
            failures.append(f"G-p8-live: detent moves only {mv:.2f}u at bri {b:.0f}")
            break
        b += 3.0

    status = "PASS" if not failures else "FAIL"
    print(f"{status:4s} v8-properties: mapping A={P_A:.4f}, detent {DET:.4f}u "
          f"= {DET / P_A * 100:.1f}% ratio above knee")
    for f in failures:
        print(f"       {f}")
    return not failures

def main():
    ok = True
    starts = {"from-off-rise": 15.0, "fall-to-dark": 128.0,
              "visible-fine-tune": 80.0, "knee-wiggle": 35.0}
    # Deployed law (linear targets) — must stay green until v8 ships, and the
    # motion gates are law-agnostic (tick rendering is untouched by B1).
    for name, evs in synthetic_scenarios().items():
        ok &= check(name, evs, start=starts.get(name, 100.0),
                    ratio_gate=(name == "steady-up-10hz"))
    for name, evs in capture_replays().items():
        ok &= check(f"replay:{name}", evs)
    # Staged v8 law (perceptual targets) — full corpus + structural gates.
    for name, evs in synthetic_scenarios().items():
        ok &= check(f"p8:{name}", evs, start=starts.get(name, 100.0),
                    ratio_gate=(name == "steady-up-10hz"), perceptual=True)
    for name, evs in capture_replays().items():
        ok &= check(f"p8:replay:{name}", evs, perceptual=True)
    ok &= check_v8_properties()
    # CT axis (glide_ct) — linear-mireds latched-tau; default start mid-range
    # (~254 mireds ≈ 3930K); full-span jumps start at their departure rail.
    ct_starts = {"ct-full-span-warm": CT_MIN, "ct-full-span-cool": CT_MAX,
                 "ct-steady-warm": CT_MIN, "ct-steady-cool": CT_MAX}
    ct_mid = (CT_MIN + CT_MAX) / 2.0
    for name, evs in ct_scenarios().items():
        ok &= check_ct(name, evs, start=ct_starts.get(name, ct_mid))
    print("ALL GATES PASS" if ok else "GATE FAILURES")
    sys.exit(0 if ok else 1)

if __name__ == "__main__":
    main()

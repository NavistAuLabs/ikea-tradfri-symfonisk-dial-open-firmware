"""Tier 0 — glide publish/yield state machine pins (GLIDE-1..4).

glide_model.GlideModel ports the FULL state machine from
deploy/esphome/common-light-glide.yaml (api services + 16ms interval), not
just the ramp arithmetic tools/sim/glide_sim.py already covers. Each pin here
is mutation-checked: the bug_* flags on GlideModel rebuild the historical bug
bit-for-bit and the corresponding *_mutation test proves the assertion above
it actually fails under that bug.
"""
import pytest

from glide_model import GlideModel, P_FULL, p_from, p_to


def p_expected(start_raw, deltas):
    """Endpoint under the v8 perceptual law: accumulate wire deltas in
    position space with rail clamps (mirrors glide_step's v8 block). Used so
    the GLIDE-1/2 pins keep testing the publish/yield MACHINERY they were
    written for, with law-correct expected values; the law itself is pinned
    independently (glide_sim.py gates + GLIDE-8 below)."""
    u = p_to(float(start_raw))
    for d in deltas:
        u = min(P_FULL, max(0.0, u + d))
    return p_from(u)

pytestmark = pytest.mark.t0

TICK_MS = 16


def run_ticks(g, n, start_ms=0):
    """Advance n ticks of TICK_MS starting at start_ms; return the now_ms of
    the last tick issued."""
    now = start_ms
    for _ in range(n):
        now += TICK_MS
        g.tick(now)
    return now


# ---------------------------------------------------------------------------
# Fidelity check (required before trusting the pins below): the model must
# reproduce the real engine's measured landing time for a plain glide_to.
# Measured on-lamp 2026-07-09: 128/255 -> 200/255 lands in ~250-270ms + echo.
# ---------------------------------------------------------------------------

def test_fidelity_glide_to_128_to_200_lands_within_400ms():
    g = GlideModel(128, on=True)
    g.glide_to(200, now_ms=0)
    now = 0
    landed_at = None
    for i in range(1, 200):
        now = i * TICK_MS
        g.tick(now)
        if not g.active:
            landed_at = now
            break
    assert landed_at is not None, "glide never landed"
    assert g.cur * 255.0 == pytest.approx(200.0, abs=1e-6)
    assert landed_at <= 400, f"landed at {landed_at}ms, budget is 400ms"


# ---------------------------------------------------------------------------
# GLIDE-1 (fix 26fc211): 10Hz publishing ticks must refresh the remote
# snapshot, or the glide's own publish looks like an external write on the
# very next tick and self-cancels. A single glide_step always lands within
# ~TAU (~250ms, see the fidelity check above) regardless of distance, so a
# genuine 2s-long glide only happens under a STREAM of glide_step calls (a
# sustained dial turn) — 20 events, 100ms apart, +9 raw each, matching
# tools/sim/glide_sim.py's "steady-up-10hz" scenario. No external writes: the
# only source of yield-check drift here is glide's own 10Hz publish.
# ---------------------------------------------------------------------------

STREAM_EVENTS = [(i * 100, 9) for i in range(20)]  # (ms, delta_raw) 0..1900ms
STREAM_START_RAW = 50
STREAM_EXPECTED_RAW = p_expected(STREAM_START_RAW, [d for _, d in STREAM_EVENTS])


def _drive_2s_glide_stream(g):
    now = 0
    ei = 0
    end_ms = STREAM_EVENTS[-1][0] + 1000  # generous settle tail past TAU
    while now <= end_ms:
        if ei < len(STREAM_EVENTS) and STREAM_EVENTS[ei][0] <= now:
            g.glide_step(delta_raw=STREAM_EVENTS[ei][1], now_ms=now)
            ei += 1
        now += TICK_MS
        g.tick(now)


def test_glide1_publish_refresh_lands_at_target():
    g = GlideModel(STREAM_START_RAW, on=True)
    _drive_2s_glide_stream(g)
    assert g.cur * 255.0 == pytest.approx(STREAM_EXPECTED_RAW, abs=1e-6)
    assert g.active is False


def test_glide1_mutation_no_snap_refresh_self_cancels():
    # single long glide (no re-arming steps): the self-cancel strands it at the
    # first publish (~100ms in) — undiluted by the v7.1 darkzone floor, which
    # masked the stream variant (steps re-arm every 100ms and the floor let the
    # mutant keep pace; caught 2026-07-09 when the floor landed)
    g = GlideModel(128, on=True, bug_no_publish_snap_refresh=True)
    g.glide_to(target_raw=250, now_ms=0)
    now = 0
    while now <= 1500:
        g.tick(now_ms=now)
        now += TICK_MS
    assert g.active is False          # it cancelled itself
    assert g.cur * 255.0 < 240        # stranded well short of 250


# ---------------------------------------------------------------------------
# GLIDE-2: an external write landing between ticks, followed immediately by a
# glide_step, must yield — the step re-bases from the NEW current position,
# never continues toward the stale accumulated target.
# ---------------------------------------------------------------------------

def _drive_external_write_then_step(g):
    g.glide_step(delta_raw=50, now_ms=0)          # target = 100+50 = 150
    run_ticks(g, 3, start_ms=0)                   # a few ticks, no publish yet (<100ms)
    g.external_write(brightness_raw=120)          # another caller wrote 120 between ticks
    g.glide_step(delta_raw=10, now_ms=50)          # immediately followed by another step
    return g.target * 255.0


def test_glide2_external_write_yields_and_rebases():
    g = GlideModel(100, on=True)
    tgt = _drive_external_write_then_step(g)
    # rebased from the external write's cur (120), not the stale target (150)
    assert tgt == pytest.approx(p_expected(120, [10]), abs=1e-6)


def test_glide2_mutation_no_yield_check_uses_stale_target():
    g = GlideModel(100, on=True, bug_skip_step_yield_check=True)
    tgt = _drive_external_write_then_step(g)
    with pytest.raises(AssertionError):
        assert tgt == pytest.approx(p_expected(120, [10]), abs=1e-6)


# ---------------------------------------------------------------------------
# GLIDE-3: step/to are no-ops while the light is off; the light turning off
# mid-glide clears glide_active.
# ---------------------------------------------------------------------------

def test_glide3a_step_is_noop_while_off():
    g = GlideModel(100, on=False)
    g.glide_step(delta_raw=50, now_ms=0)
    assert g.active is False
    assert g.target == 0.0


def test_glide3a_mutation_off_gate_ignored_arms_anyway():
    g = GlideModel(100, on=False, bug_step_ignores_off_gate=True)
    g.glide_step(delta_raw=50, now_ms=0)
    with pytest.raises(AssertionError):
        assert g.active is False


def _drive_off_mid_glide(g):
    g.glide_step(delta_raw=50, now_ms=0)
    assert g.active is True
    # publish=False: current_values flips off without remote_values following
    # yet, isolating yaml:145's explicit off-check from the yaml:148-150
    # remote-snapshot yield check (which would otherwise independently catch
    # a normal, publishing off-call and mask this pin).
    g.external_write(on=False, publish=False)
    g.tick(now_ms=16)


def test_glide3b_off_mid_glide_clears_active():
    g = GlideModel(100, on=True)
    _drive_off_mid_glide(g)
    assert g.active is False


def test_glide3b_mutation_tick_ignores_off_gate_keeps_active():
    g = GlideModel(100, on=True, bug_tick_ignores_off_gate=True)
    _drive_off_mid_glide(g)
    with pytest.raises(AssertionError):
        assert g.active is False


# ---------------------------------------------------------------------------
# GLIDE-4 (fix db18cbd): a slow external fade (2 raw units per 16ms tick)
# concurrent with an active glide yields on the FIRST tick — the remote
# snapshot compare is threshold-free (an epsilon, not a real deadband).
# ---------------------------------------------------------------------------

def _drive_slow_external_fade_one_tick(g):
    g.glide_step(delta_raw=100, now_ms=0)          # arm a normal glide
    g.external_write(brightness_raw=(100 + 2))      # slow fade: +2 raw units
    g.tick(now_ms=16)                                # exactly one tick later
    return g.active


def test_glide4_slow_fade_yields_on_first_tick():
    g = GlideModel(100, on=True)
    still_active = _drive_slow_external_fade_one_tick(g)
    assert still_active is False


def test_glide4_mutation_coarse_threshold_misses_first_tick():
    g = GlideModel(100, on=True, bug_coarse_remote_threshold=0.05)  # ~12.75 raw units
    still_active = _drive_slow_external_fade_one_tick(g)
    with pytest.raises(AssertionError):
        assert still_active is False


# ---------------------------------------------------------------------------
# GLIDE-8 (B1 v8, 2026-07-11): glide_step deltas apply in PERCEPTUAL position
# space — equal wire delta = equal brightness RATIO at/above the knee,
# identity below it (design: docs/explanation/design/
# b1-perceptual-delta-design.md; law independently gated by
# tools/sim/glide_sim.py G-p8-*). Mutation: the pre-v8 linear law fails the
# ratio property.
# ---------------------------------------------------------------------------

DETENT = P_FULL / 36.0  # one detent at the live gain-113 calibration


def _one_detent_ratio(g, start_raw):
    g.glide_step(delta_raw=DETENT, now_ms=0)
    return (g.target * 255.0) / start_raw


def test_glide8_equal_detent_equal_ratio_above_knee():
    r_low = _one_detent_ratio(GlideModel(60, on=True), 60)
    r_high = _one_detent_ratio(GlideModel(200, on=True), 200)
    assert r_low == pytest.approx(r_high, rel=1e-9)


def test_glide8_identity_below_knee():
    g = GlideModel(20, on=True)
    g.glide_step(delta_raw=10, now_ms=0)
    assert g.target * 255.0 == pytest.approx(30.0, abs=1e-6)


def test_glide8_mutation_linear_law_breaks_ratio():
    r_low = _one_detent_ratio(GlideModel(60, on=True, bug_linear_delta=True), 60)
    r_high = _one_detent_ratio(GlideModel(200, on=True, bug_linear_delta=True), 200)
    with pytest.raises(AssertionError):
        assert r_low == pytest.approx(r_high, rel=1e-9)

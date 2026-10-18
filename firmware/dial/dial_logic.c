#include "dial_logic.h"

uint8_t dial_scene_next(uint8_t cur, uint8_t n)
{
    /* n >= 1 is a precondition; caller is responsible */
    return (uint8_t)((cur % n) + 1);
}

/* ----------------------------------------------------------------------------
 * dial_config_t sanitize — extracted from dial_config.c. See dial_logic.h.
 * -------------------------------------------------------------------------- */
bool dial_config_sanitize(dial_config_t *c, const dial_config_t *defaults)
{
    bool changed = false;
    if (c->emit_window_ms < 30)     { c->emit_window_ms = 30;   changed = true; }
    if (c->emit_window_ms > 250)    { c->emit_window_ms = 250;  changed = true; }
    if (c->lvl_accel_max_x10 < 10)  { c->lvl_accel_max_x10 = 10; changed = true; }
    if (c->ct_accel_max_x10 < 10)   { c->ct_accel_max_x10 = 10;  changed = true; }
    /* Ceilings match the z2m exposes (review 2026-07-08): a raw .set write bypassing
     * the UI bounds previously persisted unclamped, making the axis rail-clamp on
     * every tick until corrected. */
    if (c->lvl_gain_x16 > 512)      { c->lvl_gain_x16 = 512;    changed = true; }
    if (c->ct_gain_x16 > 1024)      { c->ct_gain_x16 = 1024;    changed = true; }
    if (c->lvl_accel_max_x10 > 60)  { c->lvl_accel_max_x10 = 60; changed = true; }
    if (c->ct_accel_max_x10 > 60)   { c->ct_accel_max_x10 = 60;  changed = true; }
    if (c->accel_c_slow > 10)       { c->accel_c_slow = 10;      changed = true; }
    if (c->accel_c_fast > 20)       { c->accel_c_fast = 20;      changed = true; }
    if (c->accel_c_fast <= c->accel_c_slow) {
        c->accel_c_slow = defaults->accel_c_slow;
        c->accel_c_fast = defaults->accel_c_fast;
        changed = true;
    }
    return changed;
}

/* ----------------------------------------------------------------------------
 * dial_mode sanitize-on-read / verified-write-with-rollback — extracted from
 * dial_mode.c. See dial_logic.h.
 * -------------------------------------------------------------------------- */
dial_mode_t dial_mode_sanitize(uint8_t raw, bool *needs_writeback)
{
    if (raw != DIAL_MODE_EMULATE && raw != DIAL_MODE_CUSTOM) {
        if (needs_writeback) *needs_writeback = true;
        return DIAL_MODE_EMULATE;
    }
    if (needs_writeback) *needs_writeback = false;
    return (dial_mode_t)raw;
}

dial_mode_set_result_t dial_mode_set_logic(uint8_t prior, uint8_t want,
                                            const dial_mode_nvm_ops_t *ops)
{
    if (!ops->write(want)) {
        return DIAL_MODE_SET_WRITE_FAILED;
    }
    uint8_t r = 0xFF;
    if (ops->read(&r) && r == want) {
        return DIAL_MODE_SET_OK;
    }
    /* readback mismatch/failure -> mandatory verified rollback to prior */
    (void)ops->write(prior);
    uint8_t back = 0xFF;
    if (ops->read(&back) && back == prior) {
        return DIAL_MODE_SET_ROLLED_BACK;
    }
    return DIAL_MODE_SET_INDETERMINATE;
}

/* ----------------------------------------------------------------------------
 * CR2032 discharge curve — extracted from battery.c. See dial_logic.h.
 * -------------------------------------------------------------------------- */
static const struct { uint16_t mv; uint8_t pct; } CR2032_CURVE[] = {
    { 3000, 100 }, { 2900, 85 }, { 2800, 65 }, { 2700, 45 },
    { 2600, 28 },  { 2500, 15 }, { 2400, 7 },  { 2300, 3 }, { 2200, 0 },
};

uint32_t dial_slot_clamp_len(uint32_t address, uint32_t length, uint32_t part_size)
{
    if (address >= part_size) return 0;
    if (length > part_size - address) return part_size - address;
    return length;
}

uint8_t dial_battery_cr2032_pct(uint32_t mv)
{
    const uint8_t n = (uint8_t)(sizeof(CR2032_CURVE) / sizeof(CR2032_CURVE[0]));
    if (mv >= CR2032_CURVE[0].mv)     return 100;
    if (mv <= CR2032_CURVE[n - 1].mv) return 0;
    for (uint8_t i = 1; i < n; i++) {
        if (mv >= CR2032_CURVE[i].mv) {                 /* bracket: [i-1] high .. [i] low */
            uint32_t mv_hi = CR2032_CURVE[i - 1].mv, mv_lo = CR2032_CURVE[i].mv;
            uint32_t p_hi  = CR2032_CURVE[i - 1].pct, p_lo = CR2032_CURVE[i].pct;
            return (uint8_t)(p_lo + (p_hi - p_lo) * (mv - mv_lo) / (mv_hi - mv_lo));
        }
    }
    return 0;
}

/*
 * Rotation dimming v2 (phase 1): pure feel-curve math for a window's Step size.
 *
 * counts and accel_counts are each clamped to 255 on entry. Reason: the worst-case
 * product counts * gain_x16 * accel_x10 must stay inside uint32_t. With counts capped
 * at 255, gain_x16 at its uint16_t max (65535), and accel_x10 at its uint8_t-
 * derived max (~255), the product is ~4.26e9, just under UINT32_MAX
 * (4.29e9) -- uncapped counts (up to 65535) would overflow. accel_counts feeds only the
 * (much smaller) accel_x10 interpolation below, so its clamp is a consistency measure,
 * not a distinct overflow risk.
 *
 * gain multiplies the RAW counts (c) -- the emitted size still tracks how far the dial
 * actually turned this window. ONLY the accel curve's interpolation input is accel_counts
 * (ac) -- see dial_coal_emit for how that is normalized to a counts-per-one-window rate
 * from actual elapsed ticks (velocity-true: decouples "how much happened" from "how fast
 * it happened", so a retry-extended or idle-gapped window isn't misread as a fast flick).
 *
 * accel_x10(ac) ramps linearly from 10 (1.0x, at/below c_slow) to accel_max_x10
 * (at/above c_fast), then holds flat. c_fast <= c_slow is degenerate (would
 * divide by zero) and is treated as accel-off (flat 1.0x). accel_max_x10 < 10
 * is likewise degenerate (accel_max_x10 - 10 would underflow uint32_t and wrap
 * to a huge value) and is also treated as accel-off (flat 1.0x).
 */
uint32_t dial_curve_size_x16(const dial_curve_cfg_t *cfg, uint16_t counts, uint16_t accel_counts)
{
    if (counts > 255) {
        counts = 255;
    }
    uint32_t c = counts;

    if (accel_counts > 255) {
        accel_counts = 255;
    }
    uint32_t ac = accel_counts;

    uint32_t accel_x10;
    if (cfg->c_fast <= cfg->c_slow) {
        accel_x10 = 10;
    } else {
        uint32_t span = (uint32_t)cfg->c_fast - cfg->c_slow;
        uint32_t over = (ac > cfg->c_slow) ? (ac - cfg->c_slow) : 0;
        if (over > span) {
            over = span;
        }
        uint32_t accel_ceiling_x10 = (cfg->accel_max_x10 < 10) ? 10 : cfg->accel_max_x10;
        accel_x10 = 10 + ((accel_ceiling_x10 - 10) * over) / span;
    }

    return c * cfg->gain_x16 * accel_x10 / 10;
}

/*
 * Rotation dimming v2 (phase 2): the coalescer state machine.
 *
 * dial_coal_emit turns a window's accumulated net counts into the emitted-size delta:
 * curve size (dial_curve_size_x16) plus carried sub-unit remainder, clamped to size_max
 * (excess discarded, not banked -- see the clamp branch below, rule 3). Remainder is
 * zeroed on a direction change (rule 4) so stale residue is never credited to a reversal.
 */
static int16_t dial_coal_emit(dial_coal_t *st, const dial_curve_cfg_t *cfg)
{
    int16_t net = st->net;
    uint16_t mag = (net < 0) ? (uint16_t)(-net) : (uint16_t)net;
    int16_t sign = (net < 0) ? -1 : 1;

    /* Velocity-true accel input: normalize mag to "counts per one nominal window" using
     * the ACTUAL elapsed wall ms since the last emit (pre-reset -- read before this
     * function zeroes ms_since_emit below), not the raw window_ms constant. A window that
     * took more than one nominal window to fill -- e.g. an idle gap before a fresh burst
     * -- must not be read as faster spin than it was: gain still multiplies the raw mag
     * (the light still moves by the counts that actually happened), but the ACCEL curve
     * interpolates on this normalized rate instead. elapsed_ms is floor-clamped to
     * window_ms: dial_coal_tick only ever calls this function once ms_since_emit already
     * satisfies that (guards the division and keeps accel_counts <= mag as an invariant).
     * u32 math is safe: mag*window_ms (<= 255*250) fits comfortably in u32, and
     * elapsed_ms (up to the 0xFFFF saturation cap -- confirm-gated starts from idle see
     * exactly that, driving accel_counts to 0 -> flat 1x accel, preserving the existing
     * "turns start gentle" floor) is a safe nonzero divisor. */
    uint16_t elapsed_ms = st->ms_since_emit;
    if (elapsed_ms < cfg->window_ms) {
        elapsed_ms = cfg->window_ms;
    }
    uint16_t accel_counts = (uint16_t)(((uint32_t)mag * cfg->window_ms) / elapsed_ms);

    /* Remainder is zeroed on direction change: old-direction residue must never
     * be credited to a reversal (rule 4). */
    uint16_t rem_mag = 0;
    if (st->rem_x16 != 0) {
        int16_t rem_sign = (st->rem_x16 < 0) ? -1 : 1;
        if (rem_sign == sign) {
            rem_mag = (st->rem_x16 < 0) ? (uint16_t)(-st->rem_x16) : (uint16_t)st->rem_x16;
        }
    }

    uint32_t sum = dial_curve_size_x16(cfg, mag, accel_counts) + rem_mag;
    uint32_t units = sum >> 4;
    uint16_t new_rem_mag = (uint16_t)(sum & 0xF);

    if (units > cfg->size_max) {
        units = cfg->size_max;
        /* Excess is discarded, not banked: banking it would let a single
         * oversized flick keep "owing" output units into later windows,
         * causing runaway post-spin drift once the dial has stopped. */
        new_rem_mag = 0;
    }

    st->rem_x16 = (int16_t)(sign * (int16_t)new_rem_mag);
    st->net = 0;
    st->ms_since_emit = 0;
    st->confirm_ms = 0;

    return (int16_t)(sign * (int16_t)units);
}

void dial_coal_init(dial_coal_t *st)
{
    st->net = 0;
    st->rem_x16 = 0;
    st->ms_since_emit = 0xFFFF; /* "long idle" */
    st->confirm_ms = 0;
}

/*
 * Design: "idle" (ms_since_emit >= window_ms) is the FULL state, not just a
 * flag re-derived from scratch each tick -- ms_since_emit only resets to 0 on an
 * actual emit, so a long idle stretch (init, or after the caller stops ticking and
 * later resumes) stays idle across many ticks, saturated at 0xFFFF. This is what
 * lets dial_coal_tick tell "a count arriving from true rest" (needs the
 * DIAL_START_CONFIRM_MS jitter gate, rule 1) apart from "a window boundary
 * crossed mid-rotation" (flushes unconditionally, rule 2): the distinguishing
 * signal is simply whether we were ALREADY idle before this tick's d was added.
 * A boundary crossed by ms_since_emit climbing 0->window_ms during an active
 * (not-idle) run was never idle at the start of any of those ticks, so it never
 * enters the confirm-gated branch even if net happens to sit at 1.
 *
 * All time is caller-supplied WALL-CLOCK elapsed_ms (2026-07-11): EXTI wake ticks
 * run the input tick far faster than TICK_MS during hand rotation, so counting
 * calls collapsed the window ~3x and gutted the jitter gate (wire-measured 20-31
 * frames/s; invisible to the injector, which makes no EXTI edges). Same class as
 * the emulate wall-clock decay fix (19d425c).
 */
int16_t dial_coal_tick(dial_coal_t *st, const dial_curve_cfg_t *cfg, int16_t d,
                       uint16_t elapsed_ms)
{
    bool idle_before = st->ms_since_emit >= cfg->window_ms;

    st->net = (int16_t)(st->net + d);
    uint32_t ms = (uint32_t)st->ms_since_emit + elapsed_ms;
    st->ms_since_emit = (ms > 0xFFFF) ? 0xFFFF : (uint16_t)ms;

    if (idle_before) {
        if (st->net == 0) {
            st->confirm_ms = 0;
            return 0;
        }
        /* F.11(3): the jitter gate holds ALL magnitudes from idle, not just |net|==1
         * — a one-tick +/-2 dither burst faked turn starts (s8: 67 spurious stops/starts
         * in 7 turns), which F.9's nominal-rate start then rendered at full speed. Any
         * net that RETRACTS to 0 while pending dies in the branch above; sustained
         * motion emits ~30ms (wall) later than before. confirm_ms=1 marks arrival (the
         * elapsed time BEFORE the first count belongs to idle, not to pendency). */
        if (st->confirm_ms == 0) {
            st->confirm_ms = 1;
        } else {
            uint16_t c = (uint16_t)st->confirm_ms + elapsed_ms;
            st->confirm_ms = (c > 0xFF) ? 0xFF : (uint8_t)c;
        }
        if (st->confirm_ms > cfg->start_confirm_ms) {
            return dial_coal_emit(st, cfg);
        }
        return 0;
    }

    /* Not idle: no confirm gate, net accumulated while active. Emit only when
     * this tick crosses the window boundary. */
    st->confirm_ms = 0;
    bool idle_now = st->ms_since_emit >= cfg->window_ms;
    if (idle_now && st->net != 0) {
        return dial_coal_emit(st, cfg);
    }
    return 0;
}

bool dial_coal_busy(const dial_coal_t *st, const dial_curve_cfg_t *cfg)
{
    return st->net != 0 || st->confirm_ms > 0 || st->ms_since_emit < cfg->window_ms;
}

/* ----------------------------------------------------------------------------
 * CUSTOM input direction filter — see dial_logic.h for the direction invariant,
 * the measured bounce corpus (2026-07-11), and the flow/repay semantics.
 * -------------------------------------------------------------------------- */
void dial_dir_init(dial_dir_t *st)
{
    st->accum = 0;
    st->dir = 0;
    st->decay_acc_ms = 0;
}

int16_t dial_dir_tick(dial_dir_t *st, int16_t d, int16_t deadband,
                      int16_t flip_traversal, uint16_t decay_ms,
                      uint16_t elapsed_ms)
{
    if (d == 0) {
        /* Stillness: wall-clock decay toward neutral; full decay unlatches. */
        if (st->accum != 0 && decay_ms != 0) {
            uint32_t acc = (uint32_t)st->decay_acc_ms + elapsed_ms;
            uint32_t steps = acc / decay_ms;
            st->decay_acc_ms = (uint16_t)(acc % decay_ms);
            if (steps) {
                if (st->accum > 0) {
                    st->accum = ((uint32_t)st->accum > steps)
                              ? (int16_t)(st->accum - (int16_t)steps) : 0;
                } else {
                    st->accum = ((uint32_t)(-st->accum) > steps)
                              ? (int16_t)(st->accum + (int16_t)steps) : 0;
                }
            }
        }
        if (st->accum == 0) {
            st->dir = 0;
        }
        return 0;
    }
    st->decay_acc_ms = 0;   /* motion resets the stillness clock */

    if (st->dir == 0) {
        /* Unlatched: build evidence; latch + flush earned travel at the clamp.
         * A lone sub-deadband count decays away silently ("never starts
         * backwards" / brush-touch rejection — emulate precedent, hand
         * round 4 2026-07-09). */
        int32_t a = (int32_t)st->accum + d;
        if (a >= deadband) {
            st->dir = 1;
            st->accum = deadband;
            return (int16_t)a;        /* full earned travel, incl. excess */
        }
        if (a <= -deadband) {
            st->dir = -1;
            st->accum = (int16_t)-deadband;
            return (int16_t)a;
        }
        st->accum = (int16_t)a;
        return 0;
    }

    /* Latched: opposite counts drain evidence and build flip evidence (no
     * flow). Same-direction counts: bounce-scale debt (within deadband of the
     * pin) repays 1:1 — paired bounce nets exactly zero; a LARGER drained
     * excursion is FORGIVEN instantly on the first genuine forward count
     * (snap to pin, flow immediately — no dead zone after a decode glitch;
     * 2026-07-11 hand session 4: raw PCNT emits spurious counter-runs of
     * 3-12 counts mid-flow at slow speed, while deliberate hand reversals
     * measured 19-33 counts — both corpora in test_dial_logic.c). A flip
     * requires flip_traversal total opposite counts from the pin
     * and flushes the full earned travel. */
    int32_t a;
    if (st->dir < 0) {
        if (d < 0) {                  /* same direction (CW) */
            if (st->accum > 0) {      /* big excursion: forgive, flow all */
                st->accum = (int16_t)-deadband;
                return d;
            }
            a = (int32_t)st->accum + d;
            if (a <= -deadband) {     /* repaid past the pin: excess flows */
                st->accum = (int16_t)-deadband;
                return (int16_t)(a + deadband);
            }
            st->accum = (int16_t)a;   /* still repaying bounce-scale debt */
            return 0;
        }
        a = (int32_t)st->accum + d;   /* opposite (CCW): build flip evidence */
        if (a + deadband >= flip_traversal) {
            st->dir = 1;              /* reversal confirmed: flush traversal */
            int16_t flush = (int16_t)(a + deadband);
            st->accum = deadband;
            return flush;
        }
        st->accum = (int16_t)a;
        return 0;
    }
    /* mirror: latched CCW */
    if (d > 0) {
        if (st->accum < 0) {
            st->accum = deadband;
            return d;
        }
        a = (int32_t)st->accum + d;
        if (a >= deadband) {
            st->accum = deadband;
            return (int16_t)(a - deadband);
        }
        st->accum = (int16_t)a;
        return 0;
    }
    a = (int32_t)st->accum + d;
    if (-(a - deadband) >= flip_traversal) {
        st->dir = -1;
        int16_t flush = (int16_t)(a - deadband);
        st->accum = (int16_t)-deadband;
        return flush;
    }
    st->accum = (int16_t)a;
    return 0;
}

/* ----------------------------------------------------------------------------
 * EMULATE rotation state machine — see dial_logic.h for the invariant and the
 * 2026-07-09 regression history that forced this extraction.
 * -------------------------------------------------------------------------- */
#define DIAL_EMU_IS_CW(a) ((a) < 0)   /* CW = negative counts (OVSQUAD, 125e9cc) */

void dial_emu_rot_init(dial_emu_rot_t *st)
{
    st->accum = 0;
    st->moving = false;
    st->cw = false;
    st->idle = 0;
}

dial_emu_rot_action_t dial_emu_rot_tick(dial_emu_rot_t *st, int16_t d, bool held,
                                        uint16_t idle_ticks, int16_t deadband,
                                        uint16_t decay_ticks,
                                        uint32_t elapsed_ticks)
{
    /* Wall-clock decay (see header): apply the idle time that actually
     * elapsed — including sleep, when no ticks ran — before processing d.
     * Only when not moving: mid-move gaps are the fragment regime and the
     * whole point of persistence. */
    if (!st->moving && st->accum != 0 && decay_ticks != 0 && elapsed_ticks > 1) {
        uint32_t total = st->idle + (elapsed_ticks - 1);
        while (total >= decay_ticks && st->accum != 0) {
            total -= decay_ticks;
            st->accum += (st->accum > 0) ? -1 : 1;
        }
        st->idle = (uint16_t)total;
    }
    if (d != 0) {
        st->idle = 0;
        if (held) {
            /* Held + rotating: no rotation output in EMULATE; stop in-flight Move.
             * accum persists (the invariant) — release + resume same direction
             * restarts instantly from the clamp. */
            if (st->moving) { st->moving = false; return DIAL_EMU_ROT_STOP; }
            return DIAL_EMU_ROT_NONE;
        }
        int16_t pre = st->accum;
        st->accum += d;
        if (st->accum >  deadband) st->accum =  deadband;
        if (st->accum < -deadband) st->accum = -deadband;
        /* Direction decisions only at full clamp: a bounded accumulator mid-way
         * (e.g. bounce right after init or across a legit reversal traversal)
         * decides nothing. */
        if (st->accum >= deadband || st->accum <= -deadband) {
            bool cw = DIAL_EMU_IS_CW(st->accum);
            if (!st->moving) {
                /* Start-confirm by one more count (hand round 3, 2026-07-09):
                 * engagement back-rock delivers a genuine +/-deadband burst
                 * that then goes still — indistinguishable from a tiny nudge
                 * by magnitude, distinguishable by continuation. Emit START
                 * only when the accumulator was ALREADY at this clamp before
                 * this tick and this tick adds same-direction evidence. A rock
                 * parks at the clamp and decays silently; a real turn confirms
                 * one detent later; a warm resume (memory at clamp) is instant. */
                bool at_clamp_before = (pre >= deadband) || (pre <= -deadband);
                bool same_dir = (d < 0) == cw;
                if (!(at_clamp_before && same_dir))
                    return DIAL_EMU_ROT_NONE;
                st->moving = true;
                st->cw = cw;
                return cw ? DIAL_EMU_ROT_START_CW : DIAL_EMU_ROT_START_CCW;
            }
            if (cw != st->cw) {   /* sustained full traversal -> reversal */
                st->cw = cw;
                return cw ? DIAL_EMU_ROT_START_CW : DIAL_EMU_ROT_START_CCW;
            }
        }
        return DIAL_EMU_ROT_NONE;
    }
    /* stillness */
    if (st->moving) {
        if (++st->idle >= idle_ticks) {
            st->moving = false;   /* accum persists across the stop */
            st->idle = 0;         /* decay clock starts at the stop */
            return DIAL_EMU_ROT_STOP;
        }
        return DIAL_EMU_ROT_NONE;
    }
    /* Idle decay (2026-07-09, hand-caught mirror failure): persistence without
     * decay meant a stale opposite-direction clamp + ONE engagement-bounce tick
     * fired a wrong-direction Move at the start of a fresh gesture. Memory
     * spans brief mid-gesture stops (protects against fragment confetti) but
     * decays to neutral after real idle — a fresh gesture earns its direction
     * with full deadband evidence. decay_ticks==0 disables (test hook). */
    if (st->accum != 0 && decay_ticks != 0) {
        if (++st->idle >= decay_ticks) {
            st->idle = 0;
            st->accum += (st->accum > 0) ? -1 : 1;
        }
    }
    return DIAL_EMU_ROT_NONE;
}

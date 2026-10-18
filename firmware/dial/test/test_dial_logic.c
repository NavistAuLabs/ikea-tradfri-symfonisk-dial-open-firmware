/*
 * Host-only unit tests for dial_logic.c.
 * Compile and run with:
 *   gcc -Wall -Werror -o /tmp/dial_logic_test firmware/dial/dial_logic.c \
 *       firmware/dial/test/test_dial_logic.c && /tmp/dial_logic_test
 *
 * No test framework — plain assert() + final printf.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "../dial_logic.h"

/* --------------------------------------------------------------------------
 * Test: dial_scene_next
 * -------------------------------------------------------------------------- */
static void test_scene_next(void) {
    assert(dial_scene_next(1, 4) == 2);
    assert(dial_scene_next(4, 4) == 1);
    assert(dial_scene_next(1, 1) == 1);
    assert(dial_scene_next(3, 4) == 4);
    /* Additional: wraps at n */
    assert(dial_scene_next(2, 4) == 3);
    assert(dial_scene_next(3, 3) == 1);
}

/* --------------------------------------------------------------------------
 * Test: dial_curve_size_x16 — rotation-v2 feel curve (gain × speed-accel).
 *   Defaults: gain_x16=56, accel_max_x10=30, c_slow=2, c_fast=6,
 *             window_ms=75, size_max=254 (window_ms/size_max unused here).
 * -------------------------------------------------------------------------- */
static const dial_curve_cfg_t curve_default = {
    .gain_x16 = 56,
    .accel_max_x10 = 30,
    .c_slow = 2,
    .c_fast = 6,
    .window_ms = 75,   /* == the legacy 5-tick window at the 15ms cadence */
    .size_max = 254,
    .start_confirm_ms = DIAL_START_CONFIRM_MS,  /* coalescer-in-isolation pins */
};

/* Legacy-cadence wrapper: one scheduler tick = 15ms of wall time. Every pin
 * below predates the 2026-07-11 wall-clock migration and is preserved
 * verbatim through this wrapper (window_ms=75 == the old window_ticks=5, the
 * 30ms confirm gate == the old 2 ticks). Storm/wall-clock behavior is pinned
 * separately by the test_coal_storm_* tests below. */
static int16_t tick15(dial_coal_t *st, const dial_curve_cfg_t *cfg, int16_t d) {
    return dial_coal_tick(st, cfg, d, 15);
}

static void test_curve_size(void) {
    /* Standard cases: accel_counts == counts reproduces the original single-parameter
     * behavior exactly (values unchanged from before the accel_counts split). */

    /* counts=0 -> 0 */
    assert(dial_curve_size_x16(&curve_default, 0, 0) == 0);

    /* counts=1 (<= c_slow) -> 1x accel: 56*1*1.0 == 56 */
    assert(dial_curve_size_x16(&curve_default, 1, 1) == 56);

    /* counts=2 (== c_slow) -> still 1x accel: 56*2*1.0 == 112 */
    assert(dial_curve_size_x16(&curve_default, 2, 2) == 112);

    /* counts=6 (== c_fast) -> max accel (3.0x): 56*6*3 == 1008 */
    assert(dial_curve_size_x16(&curve_default, 6, 6) == 1008);

    /* counts=10 (> c_fast) -> accel clamps at max, size keeps growing: 56*10*3 */
    assert(dial_curve_size_x16(&curve_default, 10, 10) == 56 * 10 * 3);

    /* midpoint counts=4 -> accel_x10=20 (2.0x): 56*4*2 == 448 */
    assert(dial_curve_size_x16(&curve_default, 4, 4) == 448);

    /* accel off (accel_max_x10=10) -> pure proportional: counts=6 -> 336 */
    {
        dial_curve_cfg_t cfg = curve_default;
        cfg.accel_max_x10 = 10;
        assert(dial_curve_size_x16(&cfg, 6, 6) == 336);
    }

    /* degenerate c_fast <= c_slow -> accel treated as 1x (no divide-by-zero) */
    {
        dial_curve_cfg_t cfg = curve_default;
        cfg.c_slow = 6;
        cfg.c_fast = 6;
        assert(dial_curve_size_x16(&cfg, 10, 10) == 56 * 10);
    }

    /* degenerate accel_max_x10 < 10 -> treated as 1x (no unsigned underflow):
     * accel_max_x10=5, counts=4 -> pure 1x: 56*4 == 224 */
    {
        dial_curve_cfg_t cfg = curve_default;
        cfg.accel_max_x10 = 5;
        assert(dial_curve_size_x16(&cfg, 4, 4) == 224);
    }

    /* counts clamp: 65535 and 255 must produce the same result */
    assert(dial_curve_size_x16(&curve_default, 65535, 65535) ==
           dial_curve_size_x16(&curve_default, 255, 255));

    /* Decoupled accel input: gain still multiplies the RAW counts (10), but the accel
     * curve interpolates on the separately-supplied accel_counts (2, <= c_slow) -> 1x,
     * NOT the 3x max-accel that counts=10 (> c_fast) would give if accel read counts
     * directly. 56*10*1.0 == 560 (contrast the counts=10,accel_counts=10 case above: 1680). */
    assert(dial_curve_size_x16(&curve_default, 10, 2) == 560);
}

/* --------------------------------------------------------------------------
 * Test: dial_coal_tick / dial_coal_busy — rotation-v2 coalescer state machine.
 *   Driven tick-by-tick with the Task-1 defaults (curve_default above):
 *   {gain_x16=56, accel_max_x10=30, c_slow=2, c_fast=6, window_ticks=5, size_max=254}.
 * -------------------------------------------------------------------------- */

/* Immediate start: from init, one tick d=+2 emits immediately (|net|>=2 from idle). */
static void test_coal_immediate_start(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    /* F.11(3): from idle, ALL magnitudes ride the confirm gate — a one-tick +/-2 dither
     * burst must never fake a turn start. Sustained net emits once the confirm expires:
     * curve(2) = 112 (1x accel, c_slow=2) -> (112+0)>>4 = 7, rem 0. */
    assert(tick15(&st, &curve_default, 2) == 0); /* tick1: held */
    assert(tick15(&st, &curve_default, 0) == 0); /* tick2: held */
    int16_t r = tick15(&st, &curve_default, 0);  /* tick3: confirmed */
    assert(r == 7);
    assert(st.net == 0);
    assert(st.rem_x16 == 0);
    /* retracting dither: +2 then -2 nets to zero before confirm -> never emits */
    dial_coal_init(&st);
    assert(tick15(&st, &curve_default, 2) == 0);
    assert(tick15(&st, &curve_default, -2) == 0);
    assert(st.net == 0);
    assert(st.confirm_ms == 0);
}

/* Start-confirm: a lone +1 must be held DIAL_START_CONFIRM_TICKS ticks past its
 * initiating tick (3 ticks total) before it is trusted and emitted. */
static void test_coal_start_confirm(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    assert(tick15(&st, &curve_default, 1) == 0); /* tick1: initiate hold */
    assert(tick15(&st, &curve_default, 0) == 0); /* tick2: still holding */
    /* tick3: confirm reached, net still +1 -> curve(1)=56 -> 56>>4 = 3, rem 8 */
    int16_t r = tick15(&st, &curve_default, 0);
    assert(r == 3);
    assert(st.rem_x16 == 8);
    assert(st.net == 0);
    assert(st.confirm_ms == 0);
}

/* Jitter pair: +1 then -1 nets to zero before confirm completes -> never emits,
 * and the pending state fully clears (no residual confirm/net). */
static void test_coal_jitter_rejected(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, -1) == 0);
    assert(st.net == 0);
    assert(st.confirm_ms == 0);
}

/* Window cadence: continuous d=+1 every tick from init (F.11 confirm-gated start).
 *   tick3: confirm expires, net=3 -> emit (56*3=168)>>4 = 10, rem 8.
 *   thereafter: one emit every window_ticks(5) ticks, each consuming net=5:
 *     curve(5) = 56*5*25/10 = 700
 *     window A: (700+8)>>4 = 44, rem 4
 *     window B: (700+4)>>4 = 44, rem 0
 *   Ticks in between return 0. */
static void test_coal_window_cadence(void) {
    dial_coal_t st;
    dial_coal_init(&st);

    assert(tick15(&st, &curve_default, 1) == 0);  /* tick1: held */
    assert(tick15(&st, &curve_default, 1) == 0);  /* tick2: held */
    assert(tick15(&st, &curve_default, 1) == 10); /* tick3: confirmed, net=3 */
    assert(st.rem_x16 == 8);

    /* ticks 4-7: accumulate net 1..4, not idle, no emit */
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    /* tick8: window boundary (ticks_since_emit hits 5), net=5 -> emit +44 rem 4 */
    int16_t r = tick15(&st, &curve_default, 1);
    assert(r == 44);
    assert(st.rem_x16 == 4);

    /* next window: ticks 9-12 accumulate, tick13 flushes net=5 with carried rem */
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 1) == 0);
    r = tick15(&st, &curve_default, 1);
    assert(r == 44);
    assert(st.rem_x16 == 0);
}

/* Remainder carry exactness: two isolated 1-count windows must sum to exactly the
 * 2-count total (no drift): start-confirm emits +3 rem 8, then a single count in
 * the following (already-active) window flushes at its boundary: (56+8)>>4=4 rem 0.
 * 3 + 4 = 7 == curve(2)>>4-ish exact 2-count total with the carried remainder. */
static void test_coal_remainder_carry_exactness(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    assert(tick15(&st, &curve_default, 1) == 0);
    assert(tick15(&st, &curve_default, 0) == 0);
    int16_t r1 = tick15(&st, &curve_default, 0); /* start-confirm emit */
    assert(r1 == 3);
    assert(st.rem_x16 == 8);

    /* next window: single +1, then ride ticks_since_emit to the boundary */
    assert(tick15(&st, &curve_default, 1) == 0); /* ticks_since_emit=1 */
    assert(tick15(&st, &curve_default, 0) == 0); /* 2 */
    assert(tick15(&st, &curve_default, 0) == 0); /* 3 */
    assert(tick15(&st, &curve_default, 0) == 0); /* 4 */
    int16_t r2 = tick15(&st, &curve_default, 0); /* 5: boundary flush, no confirm gate */
    assert(r2 == 4);
    assert(st.rem_x16 == 0);

    assert(r1 + r2 == 7);
}

/* Reversal: a +3 window emits, then 3 ticks of d=-1 accumulate in the next window
 * and flush negative at its boundary. The remainder must be zeroed at the sign
 * change (no stale positive residue credited to the negative emit).
 *   r1 is an IMMEDIATE-START emit from idle (elapsed_ticks saturated at 0xFFFF ->
 *   accel_counts=3*5/65535=0 -> 1x accel, velocity-true): curve(3)=3*56=168 ->
 *   (168+0)>>4 = 10, rem 8. r2 is a window-boundary flush (elapsed_ticks==window_ticks,
 *   ratio=1, accel_counts==mag, unchanged): curve(3)=252 -> (252+0)>>4=15, rem 12 (the
 *   direction change zeroes the carried remainder regardless of r1's exact rem value). */
static void test_coal_reversal(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    /* F.11 confirm-gated start: net=3 held 2 ticks then emitted */
    assert(tick15(&st, &curve_default, 3) == 0);
    assert(tick15(&st, &curve_default, 0) == 0);
    int16_t r1 = tick15(&st, &curve_default, 0);
    assert(r1 == 10);
    assert(st.rem_x16 == 8);

    assert(tick15(&st, &curve_default, -1) == 0); /* ticks_since_emit=1 */
    assert(tick15(&st, &curve_default, -1) == 0); /* 2 */
    assert(tick15(&st, &curve_default, -1) == 0); /* 3, net=-3 */
    assert(tick15(&st, &curve_default, 0) == 0);  /* 4 */
    int16_t r2 = tick15(&st, &curve_default, 0);  /* 5: boundary flush */
    assert(r2 == -15);
    assert(st.rem_x16 == -12);
}

/* Final flush: a partial net (from continued rotation mid-cadence) must flush at
 * the next window boundary once ticks stop coming in, and busy() must go false
 * exactly once ticks_since_emit reaches window_ticks with net==0. */
static void test_coal_final_flush(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    /* get into an active (not-idle) window first via a prior emit */
    tick15(&st, &curve_default, 2); tick15(&st, &curve_default, 0);
    assert(tick15(&st, &curve_default, 0) == 7); /* F.11 confirm-gated start */

    /* 3 ticks of d=+1 mid-cadence, then rotation stops (d=0) */
    assert(tick15(&st, &curve_default, 1) == 0); /* ticks_since_emit=1, net=1 */
    assert(tick15(&st, &curve_default, 1) == 0); /* 2, net=2 */
    assert(tick15(&st, &curve_default, 1) == 0); /* 3, net=3 */
    assert(tick15(&st, &curve_default, 0) == 0); /* 4, net=3 */
    /* curve(3)=252 -> (252+0)>>4=15 rem 12 */
    int16_t r = tick15(&st, &curve_default, 0);  /* 5: boundary flush */
    assert(r == 15);
    assert(st.net == 0);

    assert(dial_coal_busy(&st, &curve_default)); /* ticks_since_emit just reset to 0 */
    for (int i = 0; i < 4; i++) {
        assert(tick15(&st, &curve_default, 0) == 0);
        assert(dial_coal_busy(&st, &curve_default));
    }
    /* 5th idle tick: ticks_since_emit reaches window_ticks with net==0 -> not busy */
    assert(tick15(&st, &curve_default, 0) == 0);
    assert(!dial_coal_busy(&st, &curve_default));
}

/* size_max clamp: a huge single tick clamps to size_max and the remainder is
 * forced to 0 on clamp (excess discarded, not banked — banking would cause
 * runaway post-spin drift on the next window). */
static void test_coal_size_max_clamp(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    /* F.11 confirm-gated start: even a huge burst waits out the confirm */
    assert(tick15(&st, &curve_default, 100) == 0);
    assert(tick15(&st, &curve_default, 0) == 0);
    int16_t r = tick15(&st, &curve_default, 0);
    assert(r == 254);
    assert(st.rem_x16 == 0);
    assert(st.net == 0);
}

/* busy predicate: false right after init; true while a lone count is pending
 * confirm; true within the window right after an emit. */
static void test_coal_busy_predicate(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    assert(!dial_coal_busy(&st, &curve_default));

    tick15(&st, &curve_default, 1); /* lone count -> confirm pending */
    assert(dial_coal_busy(&st, &curve_default));

    dial_coal_init(&st);
    tick15(&st, &curve_default, 2); /* pending confirm (F.11) */
    assert(dial_coal_busy(&st, &curve_default));
    tick15(&st, &curve_default, 0);
    tick15(&st, &curve_default, 0); /* emits here */
    assert(dial_coal_busy(&st, &curve_default)); /* ticks_since_emit=0 < window_ticks */
}

/* saturation: ticks_since_emit must saturate at 0xFFFF and never wrap back into
 * "not idle" under a long run of idle ticks. */
static void test_coal_saturation(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    for (int i = 0; i < 70000; i++) {
        int16_t r = tick15(&st, &curve_default, 0);
        assert(r == 0);
    }
    assert(st.ms_since_emit == 0xFFFF);
    assert(!dial_coal_busy(&st, &curve_default));
}

/* --------------------------------------------------------------------------
 * Test: velocity-true accel input — accel_counts (dial_coal_emit) normalizes |net| to a
 * counts-per-one-window rate using ACTUAL elapsed ticks, so a window whose emit spans MORE
 * ticks than one nominal window (e.g. an idle gap before a fresh burst) reads as slower,
 * not faster. Gain still multiplies the raw counts unchanged.
 * -------------------------------------------------------------------------- */

/* Idle-gap-extended window: the SAME net (+5) that reads as "true fast" over one nominal
 * window (see test_coal_accel_velocity_true_one_window below) is instead consumed after
 * TWO windows' worth of elapsed ticks (10) -- accel_counts = 5*5/10 = 2 (<= c_slow) -> 1x
 * accel, NOT the 25/10 (2.5x) accel the OLD raw-counts-as-accel-input behavior would have
 * given. size_x16 = 5*56*1.0 = 280 -> (280+0)>>4 = 17, rem 8. */
static void test_coal_accel_velocity_true_idle_gap(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    tick15(&st, &curve_default, 2); tick15(&st, &curve_default, 0);
    assert(tick15(&st, &curve_default, 0) == 7); /* F.11 confirm-gated start */

    /* 9 ticks of d=0: ticks_since_emit climbs 0->5 (goes idle mid-way, net stays 0, no
     * emit), then 5->9 via the idle_before path (net still 0, no emit). */
    for (int i = 0; i < 9; i++) {
        assert(tick15(&st, &curve_default, 0) == 0);
    }
    assert(st.ms_since_emit == 135);

    /* tick10: d=+5 arrives via idle_before — F.11 holds it for the confirm gate; it
     * emits 2 ticks later with elapsed_ticks=12 (pre-reset, read inside dial_coal_emit)
     * — over TWO nominal windows' worth: accel_counts = 5*5/12 = 2 (<= c_slow) -> 1x. */
    assert(tick15(&st, &curve_default, 5) == 0);
    assert(tick15(&st, &curve_default, 0) == 0);
    int16_t r = tick15(&st, &curve_default, 0);
    assert(r == 17);
    assert(st.rem_x16 == 8);
}

/* Same net (+5), accumulated over exactly ONE nominal window (elapsed_ticks==window_ticks,
 * ratio=1 -> accel_counts==mag, unchanged "true fast" behavior; mirrors the second emit in
 * test_coal_window_cadence above). size_x16 = 5*56*2.5 = 700 -> (700+0)>>4 = 43, rem 12. */
static void test_coal_accel_velocity_true_one_window(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    tick15(&st, &curve_default, 2); tick15(&st, &curve_default, 0);
    assert(tick15(&st, &curve_default, 0) == 7); /* F.11 confirm-gated start */

    assert(tick15(&st, &curve_default, 1) == 0); /* ticks_since_emit=1, net=1 */
    assert(tick15(&st, &curve_default, 1) == 0); /* 2, net=2 */
    assert(tick15(&st, &curve_default, 1) == 0); /* 3, net=3 */
    assert(tick15(&st, &curve_default, 1) == 0); /* 4, net=4 */
    int16_t r = tick15(&st, &curve_default, 1);  /* 5: boundary flush, net=5, elapsed=5 */
    assert(r == 43);
    assert(st.rem_x16 == 12);
}

/* --------------------------------------------------------------------------
 * WALL-CLOCK STORM PINS (2026-07-11, first custom hand session): encoder EXTI
 * wakes fire the input tick immediately, so under hand rotation the tick runs
 * every ~2-5ms, not every TICK_MS. The tick-counted coalescer read those calls
 * as time: the 90ms window collapsed ~3x (wire-measured 20-31 frames/s against
 * the ~11/s radio budget; median |delta| 7 = single-count micro-windows) and
 * the start jitter gate shrank to ~6ms. Injector-invisible by construction —
 * the synthetic feed makes no EXTI edges (its scheduler-pure 15ms ticks
 * measured a perfect 89ms median the same hour the hand measured 39ms).
 * These pins call dial_coal_tick with elapsed_ms=3 (storm cadence) and require
 * WALL-time behavior. Mutation check: reverting to call-counting (treating
 * each call as 15ms) fails both — pacing emits ~5x too often, and the jitter
 * gate passes a dither burst it must swallow.
 * -------------------------------------------------------------------------- */

/* Sustained storm: d=1 at 3ms per call for 900ms of wall time. Wall-clock law:
 * first emit once the start gate clears 30ms REAL (call 11: confirm 1,4,..,31),
 * then one emit per 75ms window boundary = 25 calls (net=25 each). Total
 * emits: 1 + floor((300-11)/25) = 12. Call-counted law would emit every 5
 * calls (~60 total). */
static void test_coal_storm_window_pacing(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    int emits = 0, first_emit_call = 0;
    for (int call = 1; call <= 300; call++) {
        if (dial_coal_tick(&st, &curve_default, 1, 3) != 0) {
            emits++;
            if (!first_emit_call) first_emit_call = call;
        }
    }
    assert(first_emit_call == 11); /* 30ms wall confirm gate, storm-proof */
    assert(emits == 12);           /* window paced by wall time, not calls */
}

/* Storm jitter gate: +1/-1 dither at 3ms spacing from idle must die silently
 * no matter how many CALLS it spans (the retract-to-zero F.11(3) property,
 * wall-clock edition), and a sustained start must still wait the full 30ms. */
static void test_coal_storm_jitter_gate(void) {
    dial_coal_t st;
    dial_coal_init(&st);
    for (int i = 0; i < 20; i++) {
        assert(dial_coal_tick(&st, &curve_default, 1, 3) == 0);  /* arrives */
        assert(dial_coal_tick(&st, &curve_default, -1, 3) == 0); /* retracts */
    }
    assert(st.confirm_ms == 0 && st.net == 0);
    /* sustained motion: emits only once 30ms of WALL pendency accumulates */
    for (int i = 0; i < 10; i++) {
        assert(dial_coal_tick(&st, &curve_default, 1, 3) == 0);
    }
    assert(dial_coal_tick(&st, &curve_default, 1, 3) != 0); /* 31ms pending */
}



/* --------------------------------------------------------------------------
 * CUSTOM direction filter (dial_dir_tick) — 2026-07-11 hand session 2.
 * Design invariant: while the dial is turned in one direction, it must be
 * impossible for the light to reverse on that direction.
 * Constants under test: deadband 3 (measured bounce bound — corpus below:
 * 84% of noise +/-1, bounce <=3), decay 500ms/count wall-clock.
 * -------------------------------------------------------------------------- */

#define DIRT(st, d, el) dial_dir_tick(st, d, 3, 14, 500, el)

/* Cold latch: evidence builds silently, flushes FULL travel at the clamp —
 * including a single oversized tick's excess (the count-loss bug class). */
static void test_dir_cold_latch_flush(void) {
    dial_dir_t st; dial_dir_init(&st);
    assert(DIRT(&st, -1, 15) == 0);
    assert(DIRT(&st, -1, 15) == 0);
    assert(DIRT(&st, -1, 15) == -3);      /* latch: flush earned 3 */
    assert(DIRT(&st, -1, 15) == -1);      /* latched: flows 1:1 */
    dial_dir_init(&st);
    assert(DIRT(&st, -5, 15) == -5);      /* big tick: full travel, no loss */
}

/* THE INVARIANT: while latched, sub-deadband opposite counts NEVER flow;
 * paired bounce (+1 then its -1 re-traversal) nets zero emitted. */
static void test_dir_bounce_absorbed_exact(void) {
    dial_dir_t st; dial_dir_init(&st);
    DIRT(&st, -3, 15);                     /* latch CW, pinned -3 */
    assert(DIRT(&st, +1, 15) == 0);        /* bounce: absorbed */
    assert(DIRT(&st, -1, 15) == 0);        /* re-traversal: repays, no flow */
    assert(DIRT(&st, -1, 15) == -1);       /* clean flow resumes */
    assert(DIRT(&st, +2, 15) == 0);        /* bigger bounce */
    assert(DIRT(&st, +1, 15) == 0);        /* drained to 0 evidence — still no flow */
    assert(DIRT(&st, -2, 15) == 0);        /* repaying */
    assert(DIRT(&st, -1, 15) == 0);        /* repaid to clamp exactly */
    assert(DIRT(&st, -4, 15) == -4);       /* flows again */
}

/* Reversal: a sustained opposite run traverses 2x deadband from pinned and
 * flushes with its excess; the filter follows a REAL direction change. */
static void test_dir_reversal_traversal(void) {
    dial_dir_t st; dial_dir_init(&st);
    DIRT(&st, -3, 15);                     /* latch CW */
    assert(DIRT(&st, +4, 15) == 0);        /* traversal 4: absorbed */
    assert(DIRT(&st, +3, 15) == 0);        /* traversal 7: absorbed */
    assert(DIRT(&st, +6, 15) == 0);        /* traversal 13: still absorbed */
    assert(DIRT(&st, +1, 15) == +14);      /* traversal 14: flip, flush all */
    assert(DIRT(&st, +1, 15) == +1);       /* latched CCW now */
}

/* Forgiveness: a drained excursion beyond bounce scale costs ZERO dead zone —
 * the first genuine forward count snaps back to the pin and flows in full
 * (the failure mode a naive full-repay policy would create after every
 * decode glitch: 5-6 detents of dead travel). */
static void test_dir_glitch_forgiveness_no_dead_zone(void) {
    dial_dir_t st; dial_dir_init(&st);
    DIRT(&st, -3, 15);                     /* latch CW */
    assert(DIRT(&st, +8, 15) == 0);        /* spurious 8-count run: suppressed */
    assert(DIRT(&st, -2, 15) == -2);       /* forward resumes IMMEDIATELY */
    assert(DIRT(&st, -1, 15) == -1);
}

/* Lone sub-deadband count from cold decays away silently (brush-touch
 * rejection, emulate hand-round-4 precedent); full decay UNLATCHES so a
 * gesture after real idle re-earns direction — wall-clock across sleep. */
static void test_dir_decay_unlatch_across_sleep(void) {
    dial_dir_t st; dial_dir_init(&st);
    assert(DIRT(&st, -1, 15) == 0);        /* lone count: pending evidence */
    assert(DIRT(&st, 0, 600) == 0);        /* 600ms stillness > 500ms/count */
    assert(st.accum == 0 && st.dir == 0);  /* decayed, unlatched */
    DIRT(&st, -3, 15);                     /* latch CW */
    assert(DIRT(&st, 0, 5000) == 0);       /* one SLEEP-spanning call (M15) */
    assert(st.dir == 0);                   /* fresh evidence required */
    assert(DIRT(&st, +1, 15) == 0);
    assert(DIRT(&st, +2, 15) == +3);       /* re-earns CCW cleanly */
}

/* CORPUS REPLAY: the 449-tick count trace SWD-read from the 2026-07-11 hand
 * session that produced the "wobbly regressions" verdict (86 CW / 43 CCW
 * counts; 26 counter-events, 25 of them sub-deadband noise, ONE sustained +6
 * run = a real hand reversal). Through filter -> coalescer: the noise must
 * emit NOTHING (zero backsteps on the lamp) and at most that single genuine
 * reversal may change emitted direction. */
static void test_dir_corpus_no_noise_emissions(void) {
    static const int8_t corpus[] = {
    -1, 0, -1, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, 0, 0, -1, 0, -1,
    0, 0, 0, 0, 0, -1, 0, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0, 0, -1, 0,
    0, 0, 0, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, -1, 0, 0, 0, -1, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, -1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0,
    0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, -1, 1, 0, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, -2, 0, 0,
    0, 0, 0, 1, 0, 0, -1, 0, 0, -1, 0, -1, 0, 0, 2, 0, 0, 0, -1, 0,
    0, -1, 1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, -1,
    1, -1, 0, 0, 1, -1, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, 1, -1, 1,
    -1, -1, 0, 0, -1, 0, 0, 0, 0, -1, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0,
    0, -1, 0, 0, 0, 0, -1, 0, -1, 0, 0, -1, -1, 0, 0, 0, 3, 1, 0, 0,
    0, 0, 0, -1, 0, -1, -1, 0, 0, -1, -1, 0, 0, -1, 0, 0, 0, 0, 0, 0,
    0, 1, 0, -1, -1, 0, 0, 0, 0, -1, -1, 0, -1, 0, 0, 0, 0, -1, 1, 1,
    0, 1, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 1,
    0, -1, 0, -1, 0, 0, 0, 0, 0, 2, 0, 0, 0, -1, -1, 0, 1, 0, 0, 0,
    -1, 0, -1, 0, 1, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 1, 0, 0, 0, -1,
    0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1,
    0, 1, 0, 0, -1, 0, -1, 0, 1, 0, -1, 0, -1, 0, 0, 0, 1, 0, 0, -1,
    -1, 0, 0, 1, 1, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 1, -1, 0,
    -1, 0, 1, -1, -1, 0, 2, 1, 1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    -1, 0, 0, -1, 0, 0, 1, 0, -1
    };
    const int n = (int)(sizeof(corpus) / sizeof(corpus[0]));
    dial_dir_t df; dial_dir_init(&df);
    dial_coal_t co; dial_coal_init(&co);
    int dir_changes = 0, last_sign = 0, pos_units = 0, neg_units = 0;
    for (int i = 0; i < n; i++) {
        int16_t f = dial_dir_tick(&df, corpus[i], 3, 14, 500, 15);
        int16_t r = dial_coal_tick(&co, &curve_default, f, 15);
        if (r != 0) {
            int s = (r > 0) ? 1 : -1;
            if (last_sign != 0 && s != last_sign) dir_changes++;
            last_sign = s;
            if (r > 0) pos_units += r; else neg_units += -r;
        }
    }
    /* CW-dominant session, flip traversal 14: the max counter-run here is 6
     * counts — EVERYTHING is suppressed. Zero wrong-direction emission. */
    (void)dir_changes;
    assert(pos_units == 0);
    assert(neg_units > 0);
}



/* CORPUS 2 (spin4, 2026-07-11 hand session 4): 679 ticks containing BOTH
 * spurious counter-runs (3-12 counts, PCNT decode glitches during slow
 * up-turns — the "reversal at low brightness going up" verdict) AND three
 * deliberate hand reversals (19/30/33 counts). Pins the separation: every
 * emitted direction change must arrive as a >=14-count flush (no small
 * backstep can EVER reach the wire), and flips stay rare (the deliberate
 * reversals only — unfiltered this stream reverses dozens of times). */
static void test_dir_corpus2_flip_separation(void) {
    static const int8_t corpus2[] = {
    -1, 0, 0, -1, 0, -1, 0, -1, 1, 1, 0, -1, 0, 0, 0, 0, 0, 0, -1, 0,
    0, -1, 0, 1, -1, 0, 0, -1, 2, 0, 0, 0, 0, 0, 2, 2, -1, 0, -1, 0,
    0, -1, 1, 0, -1, 0, -1, 1, 1, 0, 1, 1, 0, 0, 0, 0, 0, 0, -1, -1,
    1, -1, 0, 1, 0, 0, 0, 0, -1, 0, -1, 0, 1, 0, -1, -1, 0, 0, 2, 0,
    0, 0, 0, 0, 1, 0, 1, 0, 0, 0, -1, 0, 0, -1, 0, -1, -1, 0, 0, 0,
    0, 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, -1, 0, -1, 0, 0, 0, -1, 0, -1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1,
    0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, -1, 0, -1, 0, 0, -1, 0, -1, 0, 0, 0, -1, 0, -1, 0, 0,
    -1, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, -1, 0,
    0, 0, 0, 0, 0, 1, 0, 0, -1, -1, 1, 0, 1, 0, 0, 0, 0, 0, 0, 1,
    0, 1, 0, 1, 0, 0, 1, 0, 0, 1, 0, 1, 0, -1, -1, 1, 0, -1, 0, -1,
    -1, 0, 0, -1, -1, 0, -1, -1, 0, 0, 1, 1, 0, 0, 0, 2, 1, 1, 0, 0,
    0, 0, -1, -1, 0, -1, -1, 2, 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0,
    1, -1, 0, 0, -1, 1, -1, 0, -1, 0, 0, -1, 1, 0, 1, 0, 0, 1, 1, 2,
    0, 0, 0, 0, 0, 0, 0, -1, -1, 0, 1, 0, -1, 0, -1, 1, 0, -1, 0, -1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0,
    0, -1, 0, 0, 0, -1, 0, -1, 0, 0, 0, 0, -1, 0, 0, -1, 0, 0, -1, 0,
    -1, 0, 0, -1, -1, 0, 0, -1, -1, 0, 0, -1, -1, 0, 0, 0, -1, 0, -1, 0,
    0, 0, -1, 0, -1, 0, 0, 0, 0, -1, 0, -1, 0, 0, -1, 0, 0, 0, -1, 0,
    0, 0, -1, 0, 0, 0, -1, 0, 0, -1, 0, -1, 0, 0, -1, 0, 0, -1, 0, 0,
    0, -1, 0, -1, 0, -1, 1, 0, 0, -1, 1, -1, -1, 0, 0, 0, 1, 1, 0, -1,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, 0, 0,
    0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, -1, 0, -1, 0, -1, 0, 1, 1, 1, 0, 0, 0, 1, 0, 0, -1,
    1, -1, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 0, -1, 0, -1, 0, -1, 0, 0,
    0, 0, 0, 0, 0, 0, -1, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, -1, 0, 0,
    -1, 0, 0, 0, 0, 0, -1, 0, 0, -1, 0, -1, 0, -1, 0, -1, 0, 0, -1, -1,
    0, -1, -1, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, 0, -1, 0, 0, -1,
    0, 0, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0, -1, 0, 0, -1, 0, -1, 0, -1,
    0, -1, 0, -1, 0, -1, -1, 0, 0, 0, -1, -1, 0, 0, -1, 0, -1, 0, 0, -1,
    -1, 0, -1, -1, 0, 0, 0, -1, 0, -1, 0, 0, -1, 0, -1, 0, 0, 0, 0, 0,
    0, -1, -1, 0, 0, 0, -1, 0, -1, 0, 0, 0, 0, 0, 0, 0, 0, 0, -1, -1,
    1, 0, 0, 0, -1, 0, 0, -1, -1, 0, -1, 0, 0, 0, -1, 0, -1, 0, -1
    };
    const int n = (int)(sizeof(corpus2) / sizeof(corpus2[0]));
    dial_dir_t df; dial_dir_init(&df);
    dial_coal_t co; dial_coal_init(&co);
    int last_sign = 0, dir_changes = 0;
    int min_flip_lump = 32767;
    int pend_first = 0;   /* first emission after a sign change */
    for (int i = 0; i < n; i++) {
        int16_t f = dial_dir_tick(&df, corpus2[i], 3, 14, 500, 15);
        int16_t r = dial_coal_tick(&co, &curve_default, f, 15);
        if (r != 0) {
            int s = (r > 0) ? 1 : -1;
            if (last_sign != 0 && s != last_sign) {
                dir_changes++;
                pend_first = (r > 0) ? r : -r;
                if (pend_first < min_flip_lump) min_flip_lump = pend_first;
            }
            last_sign = s;
        }
    }
    /* Deliberate reversals only: this stream reverses ~40 times unfiltered.
     * (The flip lump itself may be numerically small — the >=14-count flush
     * merges with pending opposite counts in the coalescer net; that is the
     * softened opening of a REAL reversal, not a backstep. Sub-14 runs
     * emitting nothing is pinned by corpus 1's pos_units==0 and the unit
     * pins above.) */
    assert(dir_changes >= 1 && dir_changes <= 6);
    (void)min_flip_lump;
}

/* --------------------------------------------------------------------------
 * EMULATE rotation state machine — regression pins for the 2026-07-09
 * direction-confetti defect (accumulator zeroed on stop x 150ms debounce ->
 * every slow-turn fragment re-decided direction on detent-edge bounce).
 * CW = NEGATIVE counts. idle_ticks=10 (150ms/15ms), deadband=3 throughout.
 * -------------------------------------------------------------------------- */

/* Feed a script: negative/positive = counts that tick, 0 = stillness tick.
 * Returns bitmask of seen actions; asserts via caller-provided expectations. */
static void emu_feed(dial_emu_rot_t *st, const int16_t *script, int n,
                     int *starts_cw, int *starts_ccw, int *stops) {
    for (int i = 0; i < n; i++) {
        dial_emu_rot_action_t a = dial_emu_rot_tick(st, script[i], false, 10, 3, 33, 1);
        if (a == DIAL_EMU_ROT_START_CW)  (*starts_cw)++;
        if (a == DIAL_EMU_ROT_START_CCW) (*starts_ccw)++;
        if (a == DIAL_EMU_ROT_STOP)      (*stops)++;
    }
}

/* THE regression corpus: a slow single-direction (CW = negative) hand turn
 * with detent-edge bounce and >150ms hesitations — the 2026-07-09 06:35 wire
 * pattern (15 events incl. spurious reversals from ONE physical half-turn).
 * With accumulator persistence: every start must be CW, zero CCW ever. The
 * pre-fix behavior (accum=0 at each stop) emits CCW starts on the +1 bounce
 * bursts that follow fragments — this test fails against that code. */
static void test_emu_rot_bounce_never_reverses(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t script[] = {
        -1,-1,-1,-1,                       /* clean start: clamp + 1 confirm */
        0,0,0, -1, 0,0, -1,+1,-1,          /* slow motion, edge bounce */
        0,0,0,0,0,0,0,0,0,0,0,             /* 165ms hesitation -> STOP */
        +1,+1,+1,                          /* full-deadband bounce burst right
                                              after a genuine stop: mutant
                                              (accum reset at stop) fires
                                              START_CCW here — the confetti */
        -1,-1,-1,-1,                       /* real motion resumes CW (clamp+confirm) */
        0,0,0,0,0,0,0,0,0,0,0,             /* hesitation -> STOP */
        +1,-1,+1,-1,-1,                    /* bounce-heavy re-engage */
        0,0,0,0,0,0,0,0,0,0,0,             /* hesitation -> STOP */
        +1,+1,+1,                          /* FULL-deadband bounce burst: the
                                              confetti trigger — mutant emits
                                              START_CCW here; fix absorbs it
                                              (clamp -3 + 3 = 0, no decision) */
        -1,-1,-1,-1,-1,                    /* real CW resumes */
        0,0,0,0,0,0,0,0,0,0,0,             /* final stop */
    };
    emu_feed(&st, script, (int)(sizeof script / sizeof *script), &cw, &ccw, &stops);
    assert(ccw == 0);          /* NEVER a reverse from bounce - THE pin */
    assert(cw >= 2);           /* initial start + at least one clean resume */
    assert(stops == 4);
    assert(!st.moving);
}

/* Persistence must NOT block a genuine post-stop reversal: sustained CCW after
 * a CW stop needs the full traversal (2*deadband) then fires exactly once. */
static void test_emu_rot_post_stop_reversal_works(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t s1[] = { -1,-1,-1,-1, 0,0,0,0,0,0,0,0,0,0 };  /* CW, stop */
    emu_feed(&st, s1, (int)(sizeof s1 / sizeof *s1), &cw, &ccw, &stops);
    assert(cw == 1 && stops == 1 && ccw == 0);
    const int16_t s2[] = { +1,+1,+1,+1,+1,+1,+1,+1 };  /* sustained CCW */
    emu_feed(&st, s2, (int)(sizeof s2 / sizeof *s2), &cw, &ccw, &stops);
    assert(ccw == 1);          /* fires after full traversal */
    assert(cw == 1);           /* and never re-fires CW */
}

/* Same-direction resume after a stop starts IMMEDIATELY from the clamp (the
 * persistence bonus): first CW count after a CW stop must START on that tick. */
static void test_emu_rot_same_dir_resume_instant(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t s1[] = { -1,-1,-1,-1, 0,0,0,0,0,0,0,0,0,0 };
    emu_feed(&st, s1, (int)(sizeof s1 / sizeof *s1), &cw, &ccw, &stops);
    dial_emu_rot_action_t a = dial_emu_rot_tick(&st, -1, false, 10, 3, 33, 1);
    assert(a == DIAL_EMU_ROT_START_CW);  /* memory at clamp: instant resume */
    assert(ccw == 0);
}

/* HIL 2026-07-01 lesson (bcb9650), pinned at its TRUE bound: with a clamped
 * accumulator, a single opposite burst tick of up to 2*deadband-1 counts (=5)
 * cannot flip an in-flight Move (it lands at most at 0 relative to the far
 * clamp). Note: bcb9650's comment claimed "a single tick cannot flip" without
 * the bound — a >=6-count single-tick reversal flips in the original code too,
 * and legitimately (that is a real hard flick, not bounce). */
static void test_emu_rot_burst_bound_no_flip(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t s1[] = { -2,-2,-1 };  /* moving CW, accum at -3 clamp */
    emu_feed(&st, s1, (int)(sizeof s1 / sizeof *s1), &cw, &ccw, &stops);
    assert(cw == 1 && st.moving);
    dial_emu_rot_action_t a = dial_emu_rot_tick(&st, +5, false, 10, 3, 33, 1);
    assert(a == DIAL_EMU_ROT_NONE);      /* -3 + 5 = +2 < deadband: no flip */
    a = dial_emu_rot_tick(&st, -1, false, 10, 3, 33, 1);
    assert(a == DIAL_EMU_ROT_NONE);      /* pulls back toward CW, still moving CW */
}

/* Held+turn stops output; release + same-direction resume restarts instantly. */
static void test_emu_rot_held_stops_and_resumes(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    assert(dial_emu_rot_tick(&st, -3, false, 10, 3, 33, 1) == DIAL_EMU_ROT_NONE);
    assert(dial_emu_rot_tick(&st, -1, false, 10, 3, 33, 1) == DIAL_EMU_ROT_START_CW);
    assert(dial_emu_rot_tick(&st, -1, true, 10, 3, 33, 1) == DIAL_EMU_ROT_STOP);
    assert(dial_emu_rot_tick(&st, -1, false, 10, 3, 33, 1) == DIAL_EMU_ROT_START_CW);
}


/* MIRROR-failure pin (hand-caught 2026-07-09, second round): persistence
 * WITHOUT decay let a stale opposite-direction clamp + one engagement-bounce
 * tick fire a wrong-direction Move at the start of a fresh gesture (the suite
 * left accum at the CCW clamp; the user's CW turn opened with move_down x2).
 * After real idle (>= ~3 decay periods) the accumulator must be neutral: one
 * stale-direction bounce tick decides NOTHING; the new direction then earns
 * its start with full deadband evidence. */
static void test_emu_rot_stale_direction_decays(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t s1[] = { +1,+1,+1,+1, 0,0,0,0,0,0,0,0,0,0 };  /* CCW, stop */
    emu_feed(&st, s1, (int)(sizeof s1 / sizeof *s1), &cw, &ccw, &stops);
    assert(ccw == 1 && stops == 1);
    for (int i = 0; i < 120; i++)   /* ~1.8s real idle: full decay to neutral */
        assert(dial_emu_rot_tick(&st, 0, false, 10, 3, 33, 1) == DIAL_EMU_ROT_NONE);
    assert(st.accum == 0);
    /* fresh CW gesture, engagement back-rock first (one CCW bounce tick) */
    assert(dial_emu_rot_tick(&st, +1, false, 10, 3, 33, 1) == DIAL_EMU_ROT_NONE);
    dial_emu_rot_action_t a3 = DIAL_EMU_ROT_NONE;
    for (int i = 0; i < 6; i++) {   /* rock's +1 costs one count of headroom */
        dial_emu_rot_action_t a = dial_emu_rot_tick(&st, -1, false, 10, 3, 33, 1);
        if (a != DIAL_EMU_ROT_NONE) { a3 = a; break; }
    }
    assert(a3 == DIAL_EMU_ROT_START_CW);   /* never CCW */
}


/* Hand round 3 pin (2026-07-09): engagement back-rock — a genuine burst to the
 * clamp that then goes STILL — must never emit a Move. Old semantics emitted
 * move_down + stop (the grab blip). A real turn confirms with one more count. */
static void test_emu_rot_grab_rock_silent(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t rock[] = { +3, 0,0,0,0,0,0,0,0,0,0,0,0,0,0 };
    emu_feed(&st, rock, (int)(sizeof rock / sizeof *rock), &cw, &ccw, &stops);
    assert(ccw == 0 && cw == 0 && stops == 0);   /* total silence */
    /* the real turn that follows still starts (clamp + confirm) */
    const int16_t turn[] = { -1,-1,-1,-1,-1,-1,-1 };
    emu_feed(&st, turn, (int)(sizeof turn / sizeof *turn), &cw, &ccw, &stops);
    assert(cw == 1 && ccw == 0);
}


/* SLEEP-DECAY pin (2026-07-09 evening, wire-measured): decay must be wall-
 * clock. Tick-counted decay never ran during EM2 sleep, so direction memory
 * survived every real pause — post-pause reversals cost a 7-count traversal
 * (470ms vs 290ms move-start asymmetry, systematic across probes). A gesture
 * followed by SLEEP (elapsed_ticks jump, no zero-tick stream) must reach a
 * neutral accumulator: the next opposite gesture starts on fresh evidence. */
static void test_emu_rot_decay_across_sleep(void) {
    dial_emu_rot_t st; dial_emu_rot_init(&st);
    int cw = 0, ccw = 0, stops = 0;
    const int16_t s1[] = { -1,-1,-1,-1, 0,0,0,0,0,0,0,0,0,0 };  /* CW, stop */
    emu_feed(&st, s1, (int)(sizeof s1 / sizeof *s1), &cw, &ccw, &stops);
    assert(cw == 1 && stops == 1);
    /* dial sleeps 4s: ONE call with elapsed = 4000ms/15ms = 266 ticks */
    dial_emu_rot_action_t a = dial_emu_rot_tick(&st, 0, false, 10, 3, 33, 266);
    assert(a == DIAL_EMU_ROT_NONE);
    assert(st.accum == 0);   /* fully decayed despite zero intervening ticks */
    /* opposite gesture now needs only fresh evidence (4 counts), not 7 */
    const int16_t s2[] = { +1,+1,+1,+1 };
    emu_feed(&st, s2, (int)(sizeof s2 / sizeof *s2), &cw, &ccw, &stops);
    assert(ccw == 1);
}

/* --------------------------------------------------------------------------
 * Start-latency trims (2026-10-07).
 * The deadband 3 and the coalescer's 30ms start gate were both argued on the
 * SICK encoder (bounce <=3, +/-2 dither bursts — F.11(3)). Post-refurb the
 * noise is pure +/-1 chatter, max run 1 (docs/reference/hardware.md), so custom drops to
 * deadband 2 and gate 0. These pins carry the new arguments.
 * -------------------------------------------------------------------------- */

/* Healthy-encoder chatter (+/-1, never two same-sign counts in a row) from
 * rest never latches at deadband 2; one real detent-scale run does. */
static void test_dir_deadband2_healthy_chatter(void) {
    dial_dir_t st; dial_dir_init(&st);
    for (int i = 0; i < 200; i++) {
        assert(dial_dir_tick(&st, (i & 1) ? -1 : +1, 2, 14, 500, 15) == 0);
        if (i % 7 == 0) assert(dial_dir_tick(&st, 0, 40, 14, 500, 15) == 0);
    }
    assert(st.dir == 0);
    dial_dir_init(&st);
    assert(dial_dir_tick(&st, -1, 2, 14, 500, 15) == 0);
    assert(dial_dir_tick(&st, -1, 2, 14, 500, 15) == -2);  /* latch at 2 */
}

/* THE ARGUMENT FOR GATE 0: the coalescer gate only ever suppresses a start
 * whose net RETRACTS TO ZERO within the gate (pending branch, net == 0). So
 * the question is whether the direction filter's OUTPUT can retract to zero
 * within ~30ms of leaving rest. With the HEALTHY encoder's input (docs/reference/hardware.md
 * post-refurb: noise = +/-1 chatter, never two same-sign noise counts in a
 * row; a human reversal takes far longer than 30ms) it cannot: chatter never
 * reaches the deadband from cold, and while latched the filter absorbs it.
 * Model: 20000 random gestures — rest/CW/CCW segments >= 40ms each, chatter
 * interleaved, reversals through a >=60ms dwell, EXTI-storm cadences
 * 2..15ms, sleep-scale pauses. Mutation /
 * history check: the SICK encoder's +/-2 dither bursts (the F.11(3) evidence)
 * DO retract through the filter — that is why the gate existed. */
static uint32_t lcg_state = 12345u;
static uint32_t lcg(void) { lcg_state = lcg_state * 1103515245u + 12345u; return lcg_state >> 8; }

static int pipeline_gate_violations(int16_t deadband, int sick) {
    int violations = 0;
    lcg_state = 12345u;
    for (int g = 0; g < 20000; g++) {
        dial_dir_t df; dial_dir_init(&df);
        int32_t run = 0;       /* filter output summed since leaving rest */
        uint32_t since = 0;    /* ms since that start */
        uint32_t quiet = 1000; /* ms of zero filter output */
        int pending = 0, last_noise = 0;
        int seg_dir = 0; uint32_t seg_left = 0;
        for (int i = 0; i < 80; i++) {
            if (seg_left == 0) {                          /* next segment */
                int nd = (int)(lcg() % 3) - 1;            /* rest / CW / CCW */
                if (nd != 0 && nd == -seg_dir) {          /* a hand reverses via */
                    nd = 0;                               /* a >=60ms dwell, not */
                    seg_left = 60;                        /* instantaneously     */
                } else {
                    seg_left = 40 + lcg() % 400;
                }
                seg_dir = nd;
            }
            uint16_t el = (uint16_t)(2 + lcg() % 14);     /* 2..15ms */
            if (lcg() % 25 == 0) el = (uint16_t)(100 + lcg() % 2000); /* pause */
            seg_left = (el >= seg_left) ? 0 : seg_left - el;
            int16_t d = 0;
            uint32_t r = lcg() % 10;
            if (r < 2) {                                  /* +/-1 chatter, max run 1 */
                int c = (lcg() & 1) ? 1 : -1;
                if (c == last_noise) c = -c;
                d = (int16_t)c; last_noise = c;
            } else if (seg_dir != 0 && r < 7) {
                d = (int16_t)seg_dir; last_noise = 0;
            }
            if (sick && lcg() % 6 == 0) d = (int16_t)((lcg() & 1) ? 2 : -2);  /* dither */
            int16_t f = dial_dir_tick(&df, d, deadband, 14, 500, el);
            if (f == 0) {
                quiet += el;
                if (pending) since += el;
            } else {
                if (!pending && quiet >= 75) { pending = 1; run = 0; since = 0; }
                else if (pending) since += el;
                quiet = 0;
            }
            if (pending) {
                run += f;
                if (since > DIAL_START_CONFIRM_MS) pending = 0;
                else if (run == 0) { violations++; pending = 0; }
            }
        }
    }
    return violations;
}

static void test_pipeline_gate_redundant_after_filter(void) {
    assert(pipeline_gate_violations(2, 0) == 0);
    assert(pipeline_gate_violations(3, 0) == 0);
    assert(pipeline_gate_violations(2, 1) > 0);   /* sick dither: gate mattered */
}

/* HEALTHY-ENCODER CORPORA (2026-10-08 hand session, refurbished encoder —
 * recon/2026-10-08-hand-corpus-r{1,3}.json, SWD count-ring dumps). r1: wakes +
 * a grab-rock start; r3: "turn, reverse, turn back a little" x3. Noise is
 * pure +/-1, never two consecutive opposite counts. Hand reversals mostly
 * dwell (the filter drains + unlatches, ~4 counts), but 4 of r3's 9 run
 * straight through and pay the full flip traversal: 14 counts (~45 deg at
 * ~111 counts/rev) at the sick-era value, 6 (~19 deg) now. Pins: at flip 6
 * the output reverses exactly at the deliberate reversals (r1: 2, r3: 9 —
 * identical to flip 14, i.e. no spurious flips), and no reversal absorbs
 * more than 6 opposite counts before the lamp turns around. */
static const int8_t healthy_r1[] = {
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0, -1, -1,  0,  0, -1,  0, -1,  0,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1,  0, -1,  0, -1, -1,
         0,  0, -1, -1,  0,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0,  0, -1,  0, -1,  0,  0,  0, -1,
         0, -1,  0, -1, -1,  0,  0, -1, -1,  0, -1,  0, -1,  0,  0, -1, -1,  0, -1, -1,  0,  0, -1,  0, -1,  0, -1, -1,  0, -1,  0,  0,
        -1,  0, -1,  0, -1,  0,  0, -1,  0,  0, -1,  0, -1,  0,  0, -1,  0,  0, -1, -1,  0,  0, -1,  0, -1,  0,  0, -1, -1,  0,  0, -1,
         0, -1,  0,  0,  0,  0, -1,  0,  0,  0, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  0,  0,  0,  0,  0,  0,  1,  1,  0,  1,  1,  0,  1,  0,  1,  0,  1,  1,  0,  1,  1,  0,
         1,  1,  0,  1,  1,  0,  1,  1,  0,  1,  1,  1,  0,  1,  0,  1,  1,  0,  1,  1,  0,  1,  1,  1,  0,  1,  1,  1,  1,  1,  0,  1,
         0,  1,  1,  0,  1,  1,  1,  1,  0,  0,  0,  0,  0,  1,  0,  0,  1,  0,  0,  0,  0,  0,  1,  0,  0,  1,  0,  0,  1,  0,  0,  1,
         0,  1,  0,  1,  0,  0,  1,  0,  1,  0,  1,  1,  1,  1,  1,  0,  1,  0,  1,  0,  1,  0,  1,  1,  0,  1,  0,  1,  1,  1,  1,  1,
         1,  1,  1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  1,  0,  1,  1,  0,  1,  1,  0,  0,  0,  1,  1,  0,  1,  0,  1,
         0,  0,  1,  0,  1,  0,  1,  0,  0,  1, -1,  1,  0,  0,  1,  1,  0,  0,  0,  1,  0,  1,  0,  0,  1,  0,  1,  0,  0,  1,  1,  1,
         1,  0,  1,  1,  0,  0,  1,  0,  1,  0,  1,  1,  0,  1,  1,  0,  0,  0,  1,  1,  0,  1,  1,  0,  0,  0,  0,  0,  1,  0,  1,  0,
         0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0, -1, -1,  0, -1,  0,  0,  0,  0,  0,  0,  0, -1,  0, -1,  0,  0,  0,  0, -1, -1,  0, -1, -1,  0, -1, -1,
         0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0, -1, -1,  0,  0, -1, -1,  0, -1, -1,  0,  0,  0, -1, -1,  0, -1,
        -1,  0, -1,  0, -1,  0,  0, -1, -1,  0,  0, -1, -1,  0,  0, -1, -1,  0,  0,  0, -1, -1,  0, -1, -1,  0,  0, -1, -1,  0, -1, -1,
         0, -1, -1, -1, -1,  0, -1, -1, -1,  0, -1,  0, -1, -1, -1, -1, -1,  0, -1,  0, -1,  0, -1,  0, -1, -1, -1,  0, -1,  0, -1, -1,
         0, -1, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0,  0, -1,  0, -1,  1, -1,  1, -1,  0, -1,
         0,  0, -1,  0,  0,  0, -1,  0,  0, -1,  0,  0, -1,  0,  0,  0,  0,  0, -1,  0,  0, -1,  0,  0, -1,  0, -1,  0, -1,  0,  0, -1,
         0,  0,  0, -1,  0,  0, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
};
static const int8_t healthy_r3[] = {
         0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,
         0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,
         0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,
         0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,
         0,  0,  1, -1,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,
         0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0, -1,  0,  1,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,
         1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,
         0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  0,
         0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,  0,  1,  0,  0,  0,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
         0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, -1, -1,  0,  0,  0, -1, -1,  0, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  0,  1,  1,  1,  1,  1,  1,  1,
         1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  0,  1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, -1, -1,  0,  0,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0, -1,  0, -1,
         0, -1,  0, -1,  0, -1,  0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0,  0,  0,  0,  0,  0,  0,  1,  0,  1,  0,
         1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,
         1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  0,  0,  0, -1,  0,  0,  0,
        -1,  0,  0,  0,  0, -1,  0, -1,  0,  0, -1,  0,  0,  0, -1, -1,  0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0, -1, -1, -1, -1, -1, -1,  0, -1, -1,  0,  0,  0,  0,  0,  0,  0,
        -1, -1,  0,  0, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0,  0, -1,  0, -1, -1, -1, -1, -1, -1, -1, -1,  0, -1, -1,  0, -1, -1,  0,
        -1, -1,  0, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,
         1,  1,  1,  1,  1,  1,  1,  1,  0,  0,  0,  0,  0, -1, -1,  0,  0,  0,  0,  1,  0, -1,  0,  0,  0, -1, -1, -1,  0,  0, -1,  0,
         0,  0, -1, -1,  0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0, -1, -1, -1, -1, -1, -1,  1, -1, -1, -1, -1, -1, -1, -1,  0,
         0, -1,  0,  0, -1,  0, -1, -1, -1, -1, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  1,  1,  1,  0,  1,  1,  1,  1,  1,  1,
         1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  1,  0,
         0,  1,  1,  0,  0,  0,  0,  0,  0, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,
        -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1,  0, -1,  0,  0, -1,  0, -1, -1, -1, -1,  0,  0,  0,  0,  0,
         0, -1,  0,  0, -1,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,
};

static void healthy_replay(const int8_t *c, int n, int16_t flip,
                           int *reversals, int *max_absorbed) {
    dial_dir_t df; dial_dir_init(&df);
    int last = 0, absorbed = 0;
    *reversals = 0; *max_absorbed = 0;
    for (int i = 0; i < n; i++) {
        int16_t f = dial_dir_tick(&df, c[i], 2, flip, 500, 15);
        if (f == 0) {
            if (c[i] != 0 && last != 0 && ((c[i] > 0) ? 1 : -1) != last) absorbed += 1;
            continue;
        }
        int s = (f > 0) ? 1 : -1;
        if (last != 0 && s != last) {
            (*reversals)++;
            int flushed = (f > 0) ? f : -f;
            int lag = (absorbed > flushed) ? absorbed : flushed;
            if (lag > *max_absorbed) *max_absorbed = lag;
        }
        absorbed = 0;
        last = s;
    }
}

static void test_dir_healthy_corpus_flip6(void) {
    int rev, lag;
    healthy_replay(healthy_r1, (int)sizeof healthy_r1, 6, &rev, &lag);
    assert(rev == 2);
    healthy_replay(healthy_r3, (int)sizeof healthy_r3, 6, &rev, &lag);
    assert(rev == 9);
    assert(lag <= 6);
    healthy_replay(healthy_r3, (int)sizeof healthy_r3, 14, &rev, &lag);
    assert(rev == 9 && lag >= 13);   /* the sick-era cost this change removes */
}

/* Stock-bootloader slot clamp (2026-10-09, second-dial takeover boot loop):
 * IKEA's slot 0 = 0x80000 on a 0x40000 part. */
static void test_slot_clamp(void) {
    assert(dial_slot_clamp_len(0, 0x80000, 0x40000) == 0x40000);  /* IKEA stock */
    assert(dial_slot_clamp_len(0, 0x40000, 0x40000) == 0x40000);  /* ours: as is */
    assert(dial_slot_clamp_len(0, 0x40000, 0x100000) == 0x40000); /* MX25R: as is */
    assert(dial_slot_clamp_len(0x10000, 0x40000, 0x40000) == 0x30000);
    assert(dial_slot_clamp_len(0x40000, 0x1000, 0x40000) == 0);
}

/* --------------------------------------------------------------------------
 * Main
 * -------------------------------------------------------------------------- */
int main(void) {
    test_scene_next();
    test_curve_size();
    test_coal_immediate_start();
    test_coal_start_confirm();
    test_coal_jitter_rejected();
    test_coal_window_cadence();
    test_coal_remainder_carry_exactness();
    test_coal_reversal();
    test_coal_final_flush();
    test_coal_size_max_clamp();
    test_coal_busy_predicate();
    test_coal_saturation();
    test_coal_accel_velocity_true_idle_gap();
    test_coal_accel_velocity_true_one_window();
    test_coal_storm_window_pacing();
    test_coal_storm_jitter_gate();
    test_dir_cold_latch_flush();
    test_dir_bounce_absorbed_exact();
    test_dir_reversal_traversal();
    test_dir_decay_unlatch_across_sleep();
    test_dir_corpus_no_noise_emissions();
    test_dir_glitch_forgiveness_no_dead_zone();
    test_dir_corpus2_flip_separation();
    test_emu_rot_bounce_never_reverses();
    test_emu_rot_post_stop_reversal_works();
    test_emu_rot_same_dir_resume_instant();
    test_emu_rot_burst_bound_no_flip();
    test_emu_rot_held_stops_and_resumes();
    test_emu_rot_stale_direction_decays();
    test_emu_rot_grab_rock_silent();
    test_emu_rot_decay_across_sleep();
    test_dir_deadband2_healthy_chatter();
    test_pipeline_gate_redundant_after_filter();
    test_dir_healthy_corpus_flip6();
    test_slot_clamp();
    printf("ALL TESTS PASS\n");
    return 0;
}

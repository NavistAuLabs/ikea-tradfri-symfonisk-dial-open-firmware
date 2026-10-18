/*
 * Host-only unit tests for the dial_config.c / dial_mode.c / battery.c pure
 * logic extracted into dial_logic.c (dial_config_sanitize, dial_mode_sanitize,
 * dial_mode_set_logic, dial_battery_cr2032_pct).
 * Compile and run with:
 *   gcc -Wall -Werror -o /tmp/dial_config_test firmware/dial/dial_logic.c \
 *       firmware/dial/test/test_dial_config.c && /tmp/dial_config_test
 *
 * No test framework — plain assert() + final printf.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../dial_logic.h"

/* --------------------------------------------------------------------------
 * Test: dial_config_sanitize — per-field clamps + accel_c pair wholesale reset.
 *   Defaults mirror dial_config.c's DIAL_CONFIG_DEFAULTS.
 * -------------------------------------------------------------------------- */
static const dial_config_t cfg_defaults = {
    .lvl_gain_x16      = 36,
    .lvl_accel_max_x10 = 10,
    .ct_gain_x16       = 64,
    .ct_accel_max_x10  = 20,
    .accel_c_slow      = 2,
    .accel_c_fast      = 6,
    .emit_window_ms    = 100,
};

/* A config already within every bound: sanitize must be a no-op (changed==false,
 * every field bit-identical). */
static void test_config_sanitize_in_bounds_noop(void) {
    dial_config_t c = cfg_defaults;
    dial_config_t before = c;
    bool changed = dial_config_sanitize(&c, &cfg_defaults);
    assert(!changed);
    assert(memcmp(&c, &before, sizeof(c)) == 0);
}

/* emit_window_ms clamps to [30, 250]. */
static void test_config_sanitize_emit_window_ms_clamp(void) {
    dial_config_t c = cfg_defaults;
    c.emit_window_ms = 5;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.emit_window_ms == 30);

    c = cfg_defaults;
    c.emit_window_ms = 255;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.emit_window_ms == 250);

    /* boundary values pass through unchanged */
    c = cfg_defaults;
    c.emit_window_ms = 30;
    assert(!dial_config_sanitize(&c, &cfg_defaults));
    c = cfg_defaults;
    c.emit_window_ms = 250;
    assert(!dial_config_sanitize(&c, &cfg_defaults));
}

/* lvl_accel_max_x10 clamps to [10, 60]. */
static void test_config_sanitize_lvl_accel_max_x10_clamp(void) {
    dial_config_t c = cfg_defaults;
    c.lvl_accel_max_x10 = 0;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.lvl_accel_max_x10 == 10);

    c = cfg_defaults;
    c.lvl_accel_max_x10 = 200;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.lvl_accel_max_x10 == 60);
}

/* ct_accel_max_x10 clamps to [10, 60]. */
static void test_config_sanitize_ct_accel_max_x10_clamp(void) {
    dial_config_t c = cfg_defaults;
    c.ct_accel_max_x10 = 3;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.ct_accel_max_x10 == 10);

    c = cfg_defaults;
    c.ct_accel_max_x10 = 61;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.ct_accel_max_x10 == 60);
}

/* lvl_gain_x16 ceiling: 512, no floor. */
static void test_config_sanitize_lvl_gain_x16_ceiling(void) {
    dial_config_t c = cfg_defaults;
    c.lvl_gain_x16 = 513;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.lvl_gain_x16 == 512);

    c = cfg_defaults;
    c.lvl_gain_x16 = 0;   /* no floor on gain */
    assert(!dial_config_sanitize(&c, &cfg_defaults));
    assert(c.lvl_gain_x16 == 0);

    c = cfg_defaults;
    c.lvl_gain_x16 = 512; /* boundary passes */
    assert(!dial_config_sanitize(&c, &cfg_defaults));
}

/* ct_gain_x16 ceiling: 1024, no floor. */
static void test_config_sanitize_ct_gain_x16_ceiling(void) {
    dial_config_t c = cfg_defaults;
    c.ct_gain_x16 = 1025;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.ct_gain_x16 == 1024);

    c = cfg_defaults;
    c.ct_gain_x16 = 1024; /* boundary passes */
    assert(!dial_config_sanitize(&c, &cfg_defaults));
}

/* accel_c_slow ceiling: 10 (checked before the pair-relationship check). */
static void test_config_sanitize_accel_c_slow_ceiling(void) {
    dial_config_t c = cfg_defaults;
    c.accel_c_slow = 11;
    c.accel_c_fast = 20;   /* stays > slow after slow clamps to 10 */
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.accel_c_slow == 10);
    assert(c.accel_c_fast == 20);
}

/* accel_c_fast ceiling: 20 (checked before the pair-relationship check). */
static void test_config_sanitize_accel_c_fast_ceiling(void) {
    dial_config_t c = cfg_defaults;
    c.accel_c_slow = 2;
    c.accel_c_fast = 21;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.accel_c_fast == 20);
    assert(c.accel_c_slow == 2);  /* unaffected: fast(20) still > slow(2) */
}

/* THE pin: accel_c pair resets WHOLESALE to defaults when fast<=slow — never
 * partially. Covers fast==slow, fast<slow, and the ceiling-clamp-then-violate
 * case (both clamp to the SAME ceiling-adjacent values, still fast<=slow). */
static void test_config_sanitize_accel_c_pair_wholesale_reset(void) {
    /* fast == slow */
    dial_config_t c = cfg_defaults;
    c.accel_c_slow = 5;
    c.accel_c_fast = 5;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.accel_c_slow == cfg_defaults.accel_c_slow);
    assert(c.accel_c_fast == cfg_defaults.accel_c_fast);

    /* fast < slow */
    c = cfg_defaults;
    c.accel_c_slow = 8;
    c.accel_c_fast = 3;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.accel_c_slow == cfg_defaults.accel_c_slow);
    assert(c.accel_c_fast == cfg_defaults.accel_c_fast);

    /* Neither field is left at its own clamp: a wrong (partial) fix might floor
     * slow down to fast, or ceiling fast up to slow. Assert the WHOLE pair
     * equals defaults, not just "fast > slow" (a partial fix could still
     * satisfy that inequality with values that are neither input nor default). */
    c = cfg_defaults;
    c.accel_c_slow = 9;
    c.accel_c_fast = 9;
    dial_config_t before = c;
    assert(dial_config_sanitize(&c, &cfg_defaults));
    assert(c.accel_c_slow != before.accel_c_slow || c.accel_c_fast != before.accel_c_fast);
    assert(c.accel_c_slow == cfg_defaults.accel_c_slow);
    assert(c.accel_c_fast == cfg_defaults.accel_c_fast);

    /* A custom defaults pointer (not the compiled-in DIAL_CONFIG_DEFAULTS)
     * proves the reset value comes from the injected `defaults` argument. */
    dial_config_t custom_defaults = cfg_defaults;
    custom_defaults.accel_c_slow = 1;
    custom_defaults.accel_c_fast = 4;
    c = cfg_defaults;
    c.accel_c_slow = 7;
    c.accel_c_fast = 7;
    assert(dial_config_sanitize(&c, &custom_defaults));
    assert(c.accel_c_slow == 1);
    assert(c.accel_c_fast == 4);
}

/* --------------------------------------------------------------------------
 * Test: dial_mode_sanitize — sanitize-on-read (FW-10).
 * -------------------------------------------------------------------------- */
static void test_mode_sanitize_valid_values_pass_through(void) {
    bool wb = true;
    dial_mode_t m = dial_mode_sanitize((uint8_t)DIAL_MODE_EMULATE, &wb);
    assert(m == DIAL_MODE_EMULATE);
    assert(!wb);

    wb = true;
    m = dial_mode_sanitize((uint8_t)DIAL_MODE_CUSTOM, &wb);
    assert(m == DIAL_MODE_CUSTOM);
    assert(!wb);
}

static void test_mode_sanitize_corrupt_falls_back_to_emulate(void) {
    bool wb = false;
    dial_mode_t m = dial_mode_sanitize(0xFF, &wb);
    assert(m == DIAL_MODE_EMULATE);
    assert(wb);

    wb = false;
    m = dial_mode_sanitize(2, &wb);
    assert(m == DIAL_MODE_EMULATE);
    assert(wb);

    wb = false;
    m = dial_mode_sanitize(42, &wb);
    assert(m == DIAL_MODE_EMULATE);
    assert(wb);
}

/* NULL needs_writeback must not crash (mirrors an optional out-param). */
static void test_mode_sanitize_null_writeback_ok(void) {
    assert(dial_mode_sanitize((uint8_t)DIAL_MODE_CUSTOM, NULL) == DIAL_MODE_CUSTOM);
    assert(dial_mode_sanitize(0xAA, NULL) == DIAL_MODE_EMULATE);
}

/* --------------------------------------------------------------------------
 * Test: dial_mode_set_logic — write+readback+rollback (FW-10 pin).
 * A tiny stub NVM3 stands in for the real one: a single uint8_t "cell" plus
 * scriptable failure/mismatch injection.
 * -------------------------------------------------------------------------- */
typedef struct {
    uint8_t cell;
    int     fail_write_n;   /* fail the Nth write call (1-based); 0 = never */
    int     fail_read_n;    /* fail the Nth read call (1-based); 0 = never */
    int     corrupt_read_n; /* Nth read returns success but a wrong value; 0 = never */
    int     write_calls;
    int     read_calls;
} mode_stub_t;

static mode_stub_t g_stub;

static bool stub_write(uint8_t v) {
    g_stub.write_calls++;
    if (g_stub.fail_write_n == g_stub.write_calls) return false;
    g_stub.cell = v;
    return true;
}

static bool stub_read(uint8_t *v) {
    g_stub.read_calls++;
    if (g_stub.fail_read_n == g_stub.read_calls) return false;
    if (g_stub.corrupt_read_n == g_stub.read_calls) { *v = (uint8_t)(g_stub.cell + 1); return true; }
    *v = g_stub.cell;
    return true;
}

static const dial_mode_nvm_ops_t stub_ops = { stub_write, stub_read };

/* Happy path: write succeeds, readback matches -> OK, cell holds `want`. */
static void test_mode_set_logic_ok(void) {
    g_stub = (mode_stub_t){ .cell = (uint8_t)DIAL_MODE_EMULATE };
    dial_mode_set_result_t r = dial_mode_set_logic((uint8_t)DIAL_MODE_EMULATE,
                                                    (uint8_t)DIAL_MODE_CUSTOM, &stub_ops);
    assert(r == DIAL_MODE_SET_OK);
    assert(g_stub.cell == (uint8_t)DIAL_MODE_CUSTOM);
}

/* Initial write itself fails: no readback attempted, no rollback attempted,
 * cell left untouched (never got the new value in the first place). */
static void test_mode_set_logic_write_failed_no_rollback(void) {
    g_stub = (mode_stub_t){ .cell = (uint8_t)DIAL_MODE_EMULATE, .fail_write_n = 1 };
    dial_mode_set_result_t r = dial_mode_set_logic((uint8_t)DIAL_MODE_EMULATE,
                                                    (uint8_t)DIAL_MODE_CUSTOM, &stub_ops);
    assert(r == DIAL_MODE_SET_WRITE_FAILED);
    assert(g_stub.cell == (uint8_t)DIAL_MODE_EMULATE);   /* untouched */
    assert(g_stub.write_calls == 1);                     /* rollback did NOT attempt a 2nd write */
    assert(g_stub.read_calls == 0);                       /* no readback attempted at all */
}

/* THE pin: readback fails after a successful write -> mandatory rollback to
 * `prior`, verified by a second readback. Cell ends at prior, not want. */
static void test_mode_set_logic_readback_fails_rolls_back(void) {
    g_stub = (mode_stub_t){ .cell = (uint8_t)DIAL_MODE_EMULATE, .fail_read_n = 1 };
    dial_mode_set_result_t r = dial_mode_set_logic((uint8_t)DIAL_MODE_EMULATE,
                                                    (uint8_t)DIAL_MODE_CUSTOM, &stub_ops);
    assert(r == DIAL_MODE_SET_ROLLED_BACK);
    assert(g_stub.cell == (uint8_t)DIAL_MODE_EMULATE);    /* rolled back to prior */
    assert(g_stub.write_calls == 2);                      /* want, then prior */
    assert(g_stub.read_calls == 2);                        /* failed readback, then rollback verify */
}

/* Readback SUCCEEDS but returns a mismatched value (not a failure, a wrong
 * durable value) -> same mandatory rollback path as an outright read failure. */
static void test_mode_set_logic_readback_mismatch_rolls_back(void) {
    g_stub = (mode_stub_t){ .cell = (uint8_t)DIAL_MODE_EMULATE, .corrupt_read_n = 1 };
    dial_mode_set_result_t r = dial_mode_set_logic((uint8_t)DIAL_MODE_EMULATE,
                                                    (uint8_t)DIAL_MODE_CUSTOM, &stub_ops);
    assert(r == DIAL_MODE_SET_ROLLED_BACK);
    assert(g_stub.cell == (uint8_t)DIAL_MODE_EMULATE);
}

/* Rollback's own verification readback also fails -> INDETERMINATE (never
 * silently reports success or a false rollback). */
static void test_mode_set_logic_rollback_verify_fails_indeterminate(void) {
    /* fail_read_n counts ALL read calls across the whole logic call: read 1
     * (post-want-write verify) must fail to enter rollback, read 2 (post-
     * rollback-write verify) must ALSO fail to reach INDETERMINATE. The stub
     * supports only one fail-index, so drive read 1's failure via corrupt_read_n
     * instead, independently of fail_read_n=2. */
    g_stub = (mode_stub_t){ .cell = (uint8_t)DIAL_MODE_EMULATE,
                             .corrupt_read_n = 1, .fail_read_n = 2 };
    dial_mode_set_result_t r = dial_mode_set_logic((uint8_t)DIAL_MODE_EMULATE,
                                                    (uint8_t)DIAL_MODE_CUSTOM, &stub_ops);
    assert(r == DIAL_MODE_SET_INDETERMINATE);
    assert(g_stub.write_calls == 2);
    assert(g_stub.read_calls == 2);
}

/* --------------------------------------------------------------------------
 * Test: dial_battery_cr2032_pct — LUT breakpoints (FW-18).
 * -------------------------------------------------------------------------- */
static void test_battery_cr2032_plateau(void) {
    /* At/above the top breakpoint (3000 mV) -> 100%. */
    assert(dial_battery_cr2032_pct(3000) == 100);
    assert(dial_battery_cr2032_pct(3300) == 100);   /* bench-powered case (battery.c header note) */
    /* Plateau region (2900 mV breakpoint) is exact table value. */
    assert(dial_battery_cr2032_pct(2900) == 85);
}

static void test_battery_cr2032_knee(void) {
    /* Knee breakpoint 2700 mV -> 45% exact. */
    assert(dial_battery_cr2032_pct(2700) == 45);
    /* Just above/below the knee interpolate within the bracketing segment,
     * strictly between the adjacent table values. */
    uint8_t just_above = dial_battery_cr2032_pct(2750);  /* bracket [2800,2700]->[65,45] */
    assert(just_above > 45 && just_above < 65);
    uint8_t just_below = dial_battery_cr2032_pct(2650);  /* bracket [2700,2600]->[45,28] */
    assert(just_below > 28 && just_below < 45);
}

static void test_battery_cr2032_steep_tail(void) {
    /* Steep tail breakpoints exact. */
    assert(dial_battery_cr2032_pct(2400) == 7);
    assert(dial_battery_cr2032_pct(2300) == 3);
    /* At/below the floor breakpoint (2200 mV) -> 0%. */
    assert(dial_battery_cr2032_pct(2200) == 0);
    assert(dial_battery_cr2032_pct(1800) == 0);
    assert(dial_battery_cr2032_pct(0) == 0);
}

/* Exact-midpoint linear interpolation check: bracket [2600,2500]->[28,15],
 * midpoint mv=2550 -> 15 + (28-15)*(2550-2500)/(2600-2500) = 15 + 13*50/100 = 21. */
static void test_battery_cr2032_interp_exact(void) {
    assert(dial_battery_cr2032_pct(2550) == 21);
}

/* Monotonic non-increasing across the whole curve (no wobble from integer
 * truncation at segment boundaries). */
static void test_battery_cr2032_monotonic(void) {
    uint8_t prev = 100;
    for (uint32_t mv = 3100; mv >= 2100; mv -= 10) {
        uint8_t pct = dial_battery_cr2032_pct(mv);
        assert(pct <= prev);
        prev = pct;
    }
}

/* --------------------------------------------------------------------------
 * Main
 * -------------------------------------------------------------------------- */
int main(void) {
    test_config_sanitize_in_bounds_noop();
    test_config_sanitize_emit_window_ms_clamp();
    test_config_sanitize_lvl_accel_max_x10_clamp();
    test_config_sanitize_ct_accel_max_x10_clamp();
    test_config_sanitize_lvl_gain_x16_ceiling();
    test_config_sanitize_ct_gain_x16_ceiling();
    test_config_sanitize_accel_c_slow_ceiling();
    test_config_sanitize_accel_c_fast_ceiling();
    test_config_sanitize_accel_c_pair_wholesale_reset();

    test_mode_sanitize_valid_values_pass_through();
    test_mode_sanitize_corrupt_falls_back_to_emulate();
    test_mode_sanitize_null_writeback_ok();

    test_mode_set_logic_ok();
    test_mode_set_logic_write_failed_no_rollback();
    test_mode_set_logic_readback_fails_rolls_back();
    test_mode_set_logic_readback_mismatch_rolls_back();
    test_mode_set_logic_rollback_verify_fails_indeterminate();

    test_battery_cr2032_plateau();
    test_battery_cr2032_knee();
    test_battery_cr2032_steep_tail();
    test_battery_cr2032_interp_exact();
    test_battery_cr2032_monotonic();

    printf("ALL TESTS PASS\n");
    return 0;
}

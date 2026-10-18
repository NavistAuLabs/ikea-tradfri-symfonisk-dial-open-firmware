#ifndef DIAL_LOGIC_H
#define DIAL_LOGIC_H
#include <stdbool.h>
#include <stdint.h>

#include "dial_config.h"
#include "dial_mode.h"

// Advance a 1-based scene cycle index: returns (cur % n) + 1. n>=1.
uint8_t dial_scene_next(uint8_t cur, uint8_t n);

// Clamp a dial_config_t in place (extracted from dial_config.c's sanitize()
// — see that file's history for the "clobber trap" context). Most fields are
// narrowed in place to the nearest valid bound (emit_window_ms,
// *_accel_max_x10, *_gain_x16). The accel_c pair is different: it is never
// narrowed field-by-field — if the fast>slow invariant is broken, BOTH
// fields are reset WHOLESALE to *defaults, since there's no single-field
// clamp that can restore the pair relationship. Returns true if anything
// changed.
bool dial_config_sanitize(dial_config_t *c, const dial_config_t *defaults);

// dial_mode.c extractions (validate-on-read / verified-write-with-rollback).
// See dial_mode.h for dial_mode_t.

// Validate a raw NVM3 byte for dial_mode: DIAL_MODE_EMULATE/CUSTOM pass
// through unchanged; anything else (corrupt/out-of-range) sanitizes to
// DIAL_MODE_EMULATE. *needs_writeback (if non-NULL) is set true iff raw was
// invalid, i.e. the caller must persist the fallback back to NVM3.
dial_mode_t dial_mode_sanitize(uint8_t raw, bool *needs_writeback);

// NVM3 write/read primitives for dial_mode_set_logic below, injected so the
// decision logic is host-testable without real NVM3. Both return true on
// success (mirrors an ECODE_NVM3_OK comparison at the call site).
typedef struct {
    bool (*write)(uint8_t v);
    bool (*read)(uint8_t *v);
} dial_mode_nvm_ops_t;

typedef enum {
    DIAL_MODE_SET_OK = 0,         // durable value confirmed == want
    DIAL_MODE_SET_WRITE_FAILED,   // initial write of `want` failed; never applied, no rollback attempted
    DIAL_MODE_SET_ROLLED_BACK,    // write+readback of `want` failed verification; rollback to `prior` confirmed
    DIAL_MODE_SET_INDETERMINATE,  // rollback itself unconfirmed; durable state unknown
} dial_mode_set_result_t;

// Verified-write-with-rollback decision logic (extracted from
// dial_mode_set()). Writes `want` via ops->write, reads it back via
// ops->read to confirm durability; on any failure to confirm, writes+
// verifies a rollback to `prior`. Never partial: exactly one of the four
// results above.
dial_mode_set_result_t dial_mode_set_logic(uint8_t prior, uint8_t want,
                                            const dial_mode_nvm_ops_t *ops);

// CR2032 discharge-curve mV -> % lookup (extracted from battery.c). Table is
// a monotonic-descending-mV, linear-interpolated LUT; see battery.c for the
// curve rationale/breakpoints.
uint8_t dial_battery_cr2032_pct(uint32_t mv);

// OTA slot length clamped to the physical part. IKEA's stock bootloader
// (1.4.2) declares slot 0 as 512 KB on a 256 KB IS25LQ020B; the OTA storage
// plugin asserts partSize >= slot size and our app boot-looped on a taken-over
// dial (2026-10-09). Returns the usable length (slot unchanged when it fits;
// 0 when it starts past the part).
uint32_t dial_slot_clamp_len(uint32_t address, uint32_t length, uint32_t part_size);

// Rotation dimming v2 (phase 1): per-window curve config shared with the Task 2
// coalescer state machine. window_ticks and size_max are NOT used by
// dial_curve_size_x16 below — they are consumed by the coalescer, which emits a signed
// delta per window (dial_action.c decides what to do with it); the struct is shared so
// both live here together.
typedef struct {
    uint16_t gain_x16;       // output units per count, fixed-point x16
    uint8_t  accel_max_x10;  // accel ceiling x10 (10 = 1.0 = accel off)
    uint8_t  c_slow;         // counts/window at 1x accel
    uint8_t  c_fast;         // counts/window at accel_max (must be > c_slow; else treat as 1x)
    uint8_t  window_ms;      // emit window in WALL-CLOCK ms (= config emit_window_ms).
                             // Was window_ticks: tick-counted windows collapsed under
                             // hand EXTI wake-tick storms (2026-07-11 first custom hand
                             // session, 20-31 frames/s vs the ~11/s budget) — a tick is
                             // a call, not a clock. Second instance of the class after
                             // the emulate decay fix (19d425c).
    uint16_t size_max;       // emitted-size clamp (254 level / 1000 CT)
    uint8_t  start_confirm_ms; // start-from-idle jitter gate, wall ms (see
                               // DIAL_START_CONFIRM_MS). 0 = emit on first count:
                               // correct ONLY downstream of dial_dir_tick, whose
                               // output never retracts from idle (pinned:
                               // test_pipeline_gate_redundant_after_filter).
} dial_curve_cfg_t;

// size in output-units x16 for a window's |net| counts, BEFORE remainder/rounding/clamp:
//   counts * gain_x16 * accel_x10(accel_counts) / 10
// accel_x10(c) = 10 + (accel_max_x10 - 10) * clamp(c - c_slow, 0, c_fast - c_slow)
//                                           / (c_fast - c_slow)
// gain multiplies the RAW counts (output still tracks how far the dial actually turned);
// ONLY the accel curve's interpolation input is accel_counts -- a separately-normalized
// "counts per one nominal window" rate (see dial_coal_emit in dial_logic.c for how it's
// derived from actual elapsed ticks). Passing accel_counts == counts reproduces the
// original single-parameter behavior exactly. Both counts and accel_counts are clamped to
// 255 internally (keeps intermediate products inside uint32_t).
uint32_t dial_curve_size_x16(const dial_curve_cfg_t *cfg, uint16_t counts, uint16_t accel_counts);

// Rotation dimming v2 (phase 2): the coalescer state machine. Consumes signed encoder
// counts one input tick at a time and emits a signed delta once per WALL-CLOCK window
// of accumulated motion (see dial_coal_tick below for the exact emit rules).
//
// WALL-CLOCK, NOT TICK-COUNTED (2026-07-11, first custom hand session): encoder EXTI
// wakes fire the input tick immediately (button.c button_service_wake — deliberately,
// so the button machine never misses a click), so during hand rotation ticks run FAR
// faster than TICK_MS. Counting calls as time collapsed the emit window ~3x (wire:
// 20-31 frames/s vs ~11/s budget; injector-invisible — synthetic feed makes no EXTI
// edges) and squeezed the start jitter gate to near zero. All durations here are ms
// of real time, supplied by the caller. Host-pinned: test_dial_logic.c storm tests.
#define DIAL_START_CONFIRM_MS 30   // hold a start from idle 30ms wall (== the old
                                   // 2x15ms ticks) — jitter gate, F.11(3): gates ALL
                                   // magnitudes, a burst that retracts to 0 dies silent

typedef struct {
    int16_t  net;            // signed counts since last emit
    int16_t  rem_x16;        // carried remainder, sign follows last emit
    uint16_t ms_since_emit;  // wall-clock ms since last emit; saturate 0xFFFF;
                             // init as "long idle"
    uint8_t  confirm_ms;     // wall-clock ms a nonzero net has been pending from
                             // idle (1 = just arrived); saturate 0xFF
} dial_coal_t;

void dial_coal_init(dial_coal_t *st);

// One input tick with new signed counts d; elapsed_ms = REAL time since the previous
// call (the caller diffs millis — see custom_rotation_lvl; large after sleep, small
// under EXTI storms). Returns emitted size in output units, SIGNED with the sign of
// the consumed net (0 = no emit this tick). On emit, net resets to 0 and sub-unit
// remainder carries in rem_x16.
//
// Emit rules:
//  1. Idle = ms_since_emit >= window_ms. From idle, ANY nonzero net is held until it
//     has been pending DIAL_START_CONFIRM_MS of wall time (jitter gate, F.11(3) — a
//     dither burst that retracts to 0 while pending dies silently), then emits.
//  2. Not idle: emits when ms_since_emit >= window_ms (the window boundary is crossed
//     by this tick) AND net != 0 — no confirm gate here, since net already accumulated
//     while not-idle (this also flushes the final remainder after rotation stops,
//     provided ticks keep arriving — the caller guarantees ticks while busy).
//  3. Emitted units = (dial_curve_size_x16(cfg, |net|, accel_counts) + |rem_x16|) >> 4, new
//     |rem_x16| = low 4 bits of that sum; clamp units to cfg->size_max. accel_counts is
//     |net| normalized to a counts-per-one-window rate using the ACTUAL elapsed wall ms
//     since the last emit (velocity-true: a window that opened after an idle gap spans
//     more time than one nominal window and must not read as faster spin than it was).
//     If units == 0 (sub-unit gain), net is still consumed into the remainder and
//     nothing is emitted (0).
//  4. Sign of the return = sign of net at emit. The remainder is zeroed on direction
//     change (old-direction residue is never credited to a reversal).
int16_t dial_coal_tick(dial_coal_t *st, const dial_curve_cfg_t *cfg, int16_t d,
                       uint16_t elapsed_ms);

// True while the coalescer needs the fast tick: precisely
//   net != 0 || confirm_ms > 0 || ms_since_emit < cfg->window_ms.
bool dial_coal_busy(const dial_coal_t *st, const dial_curve_cfg_t *cfg);

/* CUSTOM input direction filter (2026-07-11, hand session 2 + count-trace
 * ground truth): the raw quadrature stream carries counter-rotation noise at
 * ~50% of forward volume during hand turning (measured: 86 CW / 43 CCW counts
 * in one CW window; 84% of noise events are +/-1, all bounce <=3 — corpus in
 * test_dial_logic.c). The coalescer faithfully emitted that noise as visible
 * lamp backsteps. DESIGN INVARIANT: while the dial is turned in one direction, it must be
 * impossible for the light to reverse on that direction. This filter sits BEFORE the coalescer (one physical shaft, one
 * filter, both axes) and makes wrong-direction flow structurally impossible
 * below deadband evidence — the emulate machine's hand-approved policy
 * (bcb9650 deadband 3, wall-clock decay, "never starts backwards"), ported to
 * count-flow form. Same-class rule as M12/M15: constants cite captures; all
 * time is wall-clock ms. */
/* Mid-flow flip traversal is a CALLER PARAMETER (counts from the pinned
 * clamp): its value is scale-bound to the PCNT mode's counts/detent, so the
 * caller owns it (dial_custom.c) and the corpora pin the mechanism at their
 * own recording scale. At OvsQuad4 the measured separation was spurious
 * 3-12 vs deliberate 19-33 -> 14. */

typedef struct {
  int16_t accum;   /* direction evidence: unlatched clamped +/-deadband;
                    * latched: pinned at the direction's clamp, drained toward
                    * the flip traversal by opposite counts; decays to 0 */
  int8_t  dir;     /* latched flow direction: -1 CW, +1 CCW, 0 unlatched */
  uint16_t decay_acc_ms; /* wall-ms accumulated toward one count of decay */
} dial_dir_t;

void dial_dir_init(dial_dir_t *st);
/* One input tick: d = raw signed counts, elapsed_ms = wall time since the
 * previous call. Returns the FILTERED count flow for downstream (coalescer):
 *   - unlatched: counts build evidence; nothing flows until |accum| reaches
 *     deadband, then the full accumulated travel flushes with the latch
 *     ("never starts backwards" — a cold lone count below deadband decays
 *     silently, emulate-precedent, hand round 4 2026-07-09).
 *   - latched: opposite counts DRAIN the evidence accumulator (never flow);
 *     same-direction counts first REPAY drained evidence 1:1 (no flow), then
 *     flow. Paired bounce (+1 then its -1 re-traversal) therefore nets to
 *     exactly zero emitted travel; an unpaired phantom biases one count
 *     UNDER, the correct direction (session net measured 2.4x OVER). A
 *     sustained opposite run that drains accum through the far clamp flips
 *     the latch and flushes the reversal's earned deadband of travel.
 *   - decay: one count toward 0 per decay_ms of stillness, wall-clock
 *     (survives EM2 sleep, M15); full decay unlatches — a gesture after real
 *     idle re-earns direction from fresh evidence (f58a9a3 precedent).  */
int16_t dial_dir_tick(dial_dir_t *st, int16_t d, int16_t deadband,
                      int16_t flip_traversal, uint16_t decay_ms,
                      uint16_t elapsed_ms);

/* EMULATE rotation state machine (Move/Stop with direction hysteresis).
 * Extracted from dial_emulate.c 2026-07-09 so the direction decision is
 * host-testable — it regressed invisibly when the stop debounce changed
 * (bcb9650's fix precondition deleted by 8eab547's 350->150ms; caught by hand,
 * not machine: slow turns fragmented every ~200ms and each fragment re-decided
 * direction from a zeroed accumulator on detent-edge bounce).
 * INVARIANT (test-pinned): the accumulator is NEVER zeroed after init. It is
 * clamped to +/-deadband so persistence cannot wind up; a post-stop direction
 * change requires the same full traversal as an in-flight reversal ("never
 * starts backwards" — the stock dial's behavior).
 * Encoder sign convention: CW = negative delta (OVSQUAD validation, 125e9cc). */
typedef enum {
  DIAL_EMU_ROT_NONE = 0,
  DIAL_EMU_ROT_START_CW,    /* begin/reverse Move, CW (brighter)  */
  DIAL_EMU_ROT_START_CCW,   /* begin/reverse Move, CCW (dimmer)   */
  DIAL_EMU_ROT_STOP,        /* stillness debounce expired -> Stop */
} dial_emu_rot_action_t;

typedef struct {
  int16_t  accum;   /* clamped +/-deadband; PERSISTS across stops */
  bool     moving;
  bool     cw;      /* direction of the in-flight Move (valid while moving) */
  uint16_t idle;    /* stillness ticks since last nonzero delta */
} dial_emu_rot_t;

void dial_emu_rot_init(dial_emu_rot_t *st);
/* One input tick. d = signed encoder counts (raw); held = button held (stops
 * any Move, suppresses new ones). idle_ticks = stillness debounce in ticks;
 * deadband = direction hysteresis counts. At most one action per tick. */
/* decay_ticks: stillness ticks (counted AFTER a stop) per one count of
 * accumulator decay toward 0 — direction memory spans brief fragment stops but
 * a fresh gesture after real idle must earn full deadband evidence (the stale-
 * clamp wrong-direction start, hand-caught 2026-07-09). 0 disables decay. */
/* elapsed_ticks: how many 15ms tick-periods have passed since the last call —
 * 1 while awake, large after EM2 sleep. Decay is WALL-CLOCK (2026-07-09 eve:
 * tick-counted decay never ran during sleep — the dial sleeps between
 * gestures, so stale direction memory survived every real pause and each
 * post-pause reversal cost a full 7-count traversal, wire-measured as the
 * systematic 470ms-vs-290ms move-start asymmetry). */
dial_emu_rot_action_t dial_emu_rot_tick(dial_emu_rot_t *st, int16_t d, bool held,
                                        uint16_t idle_ticks, int16_t deadband,
                                        uint16_t decay_ticks,
                                        uint32_t elapsed_ticks);
#endif

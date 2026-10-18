/***************************************************************************//**
 * @file dial_custom.c
 * @brief CUSTOM dial mode — expanded vocabulary (docs/explanation/architecture.md §4).
 *
 * Rotation on BOTH axes is coalesced-delta (dial_logic.h dial_coal_t) — net
 * encoder rotation accumulates and emits a sized delta once per ~80ms window, an
 * acceleration curve sizing it instead of a time-based ramp. Each emit updates a
 * per-axis running CURVED CUMULATIVE position and sends the new absolute position
 * over the manuf 0xFC00 `rotation` command (direct-to-coordinator unicast,
 * fire-and-forget — see rotation_send() below). docs/explanation/architecture.md §3.1: this is telemetry
 * only for now; standard ZCL Step emission lands in P1. Also: genScenes
 * double/triple, manuf-0xFC00 hold frames (also direct ZC unicast).
 ******************************************************************************/
#include "dial_action.h"
#include "dial_action_internal.h"
#include "dial_mode.h"
#include "dial_config.h"
#include "dial_logic.h"

#include "app/framework/include/af.h"

// Both rotation axes (CUSTOM): COALESCED-DELTA (dial_logic.h dial_coal_t / dial_curve_size_x16,
// consumed via dial_coal_tick()). Net encoder rotation accumulates in the coalescer; it
// emits a signed delta once per ~80ms window, SIZED by an acceleration-scaled curve (fast
// turns emit a bigger delta, slow turns a finer one) instead of a fixed step per N counts or
// a time-based ramp. Level/CT curve configs are built per-tick from the runtime config cache
// (dial_config.c; 0xFC00 server attrs + NVM3) via lvl_cfg()/ct_cfg() below. v2.1: each emit
// updates a per-axis CURVED CUMULATIVE position (s_lvl_cum/s_ct_cum) sent over the manuf
// 0xFC00 `rotation` command — see rotation_send() and the CUMULATIVE-POSITION rationale
// above clear_aps_retry() in dial_action.c.
// Scene cycle (CUSTOM double/triple, §4.1): 1-based index wraps at N.
#define SCENE_CYCLE_N        4
// Manuf 0xFC00 gesture_id enum (CUSTOM holds, §4).
#define GESTURE_HOLD            1
#define GESTURE_HOLD_REL        2
#define GESTURE_CLICK_HOLD      3
#define GESTURE_CLICK_HOLD_REL  4
// Manuf 0xFC00 rotation axis enum (CUSTOM rotation, v2.1; matches tools/zcl's `rotation`
// command axis arg and the z2m converter's axis decode).
#define ROT_AXIS_LEVEL          0
#define ROT_AXIS_CT             1

// CUSTOM level axis: coalesced-delta rotation state (dial_logic.h dial_coal_t). The level
// axis no longer ramps over time (Move/Stop) nor quantizes on a fixed count-per-step.
// The coalescer accumulates net encoder rotation and emits a sized delta once per ~80ms
// window, sized by an acceleration-scaled curve — brightness change tracks both how FAR and
// how FAST the dial turns within each window. (Superseded rotation-proportional fixed-quantum
// Steps, and before that the time-based Move/Stop ramp — HIL feel tests showed a constant
// step or constant rate can't be both responsive on quick turns and gentle on long ones.)
static dial_coal_t s_lvl_coal;        // initialized in dial_custom_init() — see there

// CT axis (CUSTOM path, held branch only): coalesced-delta rotation state, mirrors the level
// axis above. size_max=1000 is just a larger internal magnitude clamp than the level axis's
// 254 (CT mireds cover a wider raw range than level 0-254) — no longer tied to a ZCL field
// width now that both axes ride the cumulative-position transport (v2.1).
static dial_coal_t s_ct_coal;         // initialized in dial_custom_init() — see there

// CUSTOM input direction filter (2026-07-11): one physical shaft -> ONE filter on
// the raw per-tick counts, upstream of the axis split, so BOTH axes inherit the
// direction invariant (turning one direction: light reversal impossible). Constants:
// deadband 3 counts = the measured bounce bound (count-trace corpus 2026-07-11:
// 84% of noise +/-1, bounce <=3; also emulate's hand-approved bcb9650 value);
// decay 500ms/count wall-clock (emulate DIR_DECAY precedent, f58a9a3 fresh-
// evidence design). NOT reset on press edges: shaft direction memory is physical
// and carries into hold+turn CT.
// Constants at the OvsQuad4 count scale (2 counts/detent, ~74/rev up):
// deadband 3 = measured bounce bound; flip traversal 14 = the measured gap
// between spurious counter-runs (3-12) and deliberate reversals (19-33).
// (The OvsQuad2 rescale of 2026-07-11 was reverted with the mode — see
// pcnt_encoder.c for why x2 is not viable on this encoder.)
// 2026-10-07: deadband 3 -> 2. The 3 was the SICK encoder's bounce bound;
// post-refurb noise is +/-1 chatter, max run 1 (docs/reference/hardware.md), which 2 still rejects
// from cold (test_dir_deadband2_healthy_chatter). Saves one count of
// start latency. The sick-era corpus pins keep 3 — they describe that encoder.
#define DIR_FILTER_DEADBAND   2
// 2026-10-08: flip 14 -> 6. The 14 split the SICK encoder's spurious runs (3-12)
// from deliberate reversals; the healthy encoder's noise never runs past 1, and
// a straight-through hand reversal paid 14 counts (~45 deg) before the lamp
// turned. Pinned on the healthy hand corpus: test_dir_healthy_corpus_flip6.
#define DIR_FILTER_FLIP       6
#define DIR_FILTER_DECAY_MS   500
static dial_dir_t s_dir_filter;

// Per-axis running cumulative curved position (v2.1 transport), sent whole over the manuf
// 0xFC00 `rotation` command by rotation_send() below. NEVER reset after boot (not even on
// press edges/mode switch): the receiver (z2m converter) only cares about the DIFFERENCE
// between consecutive received values (wrap-safe, since both are int16), so a stable running
// total is exactly what makes single lost frames self-heal — resetting it would itself look
// like a discontinuity to the receiver. int16 wrap (~32k units, far beyond any real session)
// is fine by the same wrap-safe-diff argument.
static int16_t  s_lvl_cum;
static int16_t  s_ct_cum;

// Coalescer curve configs (dial_logic.h dial_curve_cfg_t), built per-tick from the runtime
// config cache (dial_config.c; 0xFC00 server attrs + NVM3). window_ms is the configurable
// emit_window_ms VERBATIM (wall-clock — 2026-07-11 wake-tick fix, see dial_logic.h);
// size_max stays the compile-time axis constant (254 level / 1000 CT — internal per-emit
// magnitude clamps, not configurable). 8-byte struct-by-value return is fine on this MCU.
static dial_curve_cfg_t lvl_cfg(void)
{
  const dial_config_t *c = dial_config();
  dial_curve_cfg_t cfg = {
    .gain_x16      = c->lvl_gain_x16,
    .accel_max_x10 = c->lvl_accel_max_x10,
    .c_slow        = c->accel_c_slow,
    .c_fast        = c->accel_c_fast,
    .window_ms     = c->emit_window_ms,
    .size_max      = 254,
    .start_confirm_ms = 0,  // dir filter upstream already rejects retracting starts
  };
  return cfg;
}

static dial_curve_cfg_t ct_cfg(void)
{
  const dial_config_t *c = dial_config();
  dial_curve_cfg_t cfg = {
    .gain_x16      = c->ct_gain_x16,
    .accel_max_x10 = c->ct_accel_max_x10,
    .c_slow        = c->accel_c_slow,
    .c_fast        = c->accel_c_fast,
    .window_ms     = c->emit_window_ms,
    .size_max      = 1000,
    .start_confirm_ms = 0,  // dir filter upstream already rejects retracting starts
  };
  return cfg;
}

// CUSTOM scene cycle index (§4.1): 1-based, wraps at SCENE_CYCLE_N; reset to 1 on reboot/mode switch.
static uint8_t  s_scene_idx = 1;

// Per-press precedence latches (§4.2). Reset on each HELD rising edge.
//   s_ct_latched    — sustained turn: coalescer emitted before hold threshold; CT wins.
//   s_hold_committed — hold gesture arrived with no prior sustained turn; hold wins.
// Exactly one is set per press (or neither for a short plain press).
static bool     s_ct_latched;
static bool     s_hold_committed;
static bool     s_prev_held;           // previous-tick held state for edge detection
// Ticks since each axis's last Step emit (saturating) — cold-start detection for
// the APS-retry armor above. Aged every custom tick regardless of held state.
static uint16_t s_lvl_emit_age = 0xFFFF;
static uint16_t s_ct_emit_age = 0xFFFF;

// --- bring-up instrumentation (read over SWD) ---
volatile uint32_t g_act_custom_calls;  // dispatches routed to CUSTOM path
// Coalesced-delta level instrumentation (halt-read over SWD). g_lvl_steps climbs once per
// coalescer emit; g_lvl_step_dir = last emit direction (0=up/brighter,1=down).
volatile uint32_t g_lvl_steps;         // count of coalescer emits (rotation, level axis)
volatile uint8_t  g_lvl_step_dir;      // last emit direction (LVL_UP=0 / LVL_DOWN=1)
volatile uint32_t g_lvl_counts_total;  // sum of |d| over all !held CUSTOM ticks (raw input)
volatile int32_t  g_lvl_size_total;    // sum of signed coalescer output r (encoder-frame sign:
                                        // negative = CW = up); diverges from g_lvl_steps times
                                        // a nominal size due to per-window curve/remainder
volatile uint8_t  g_lvl_last_size;     // |r| of the last coalescer emit (output units, level scale)
// Coalesced-delta CT instrumentation (halt-read over SWD); mirrors the level counterparts above.
volatile uint32_t g_ct_counts_total;   // sum of |d| over held, non-hold-committed CUSTOM ticks
volatile int32_t  g_ct_size_total;     // sum of signed coalescer output r (encoder-frame sign:
                                        // negative = CW = warmer)
volatile uint16_t g_ct_last_size;      // |r| of the last coalescer emit (output units, CT mireds scale)
volatile uint32_t g_act_scene_sends;   // CUSTOM: genScenes RecallScene frames sent (double/triple)
volatile uint32_t g_act_manuf_sends;   // CUSTOM: manuf 0xFC00 gesture frames sent (hold events)
// v2.1 cumulative-position rotation transport (halt-read over SWD). g_rot_sends is the total
// manuf 0xFC00 `rotation` frame count across BOTH axes; g_lvl_cum_mirror/g_ct_cum_mirror are
// volatile mirrors of the (non-volatile) s_lvl_cum/s_ct_cum running positions, updated at
// every emit, so a halt-read sees a stable, reliably-visible snapshot.
volatile uint32_t g_rot_sends;

// WAKE TRACE (B3.2 hand-path instrumentation, 2026-07-13): per wake — first
// nonzero count after >=2s of count-silence — latch the count's dial-millis
// and the millis of the FIRST rotation frame submission that follows. Both
// ends share the dial's clock, so the LFRCO skew (docs/reference/hardware.md) cancels exactly:
// pair difference = true input->submission wake latency. 8-deep ring so a
// human can spin at leisure and the bench reads once afterward (no timed
// windows). A wake whose counts never produce a send (pure absorbed bounce)
// is overwritten by the next wake — only completed pairs advance the ring.
// M16: instrumentation only — no behavior/emission/radio change, wall-clock
// millis only. Injection feeds the same path (machine-verifiable).
#define WAKE_TRACE_LEN 8u
volatile uint32_t g_wake_first_count_ms[WAKE_TRACE_LEN];
volatile uint32_t g_wake_first_send_ms[WAKE_TRACE_LEN];
volatile uint32_t g_wake_trace_wr;      // completed pairs (advances at send)
static uint32_t s_wake_last_count_ms;   // wall millis of last nonzero count
static bool     s_wake_send_pending;
volatile int16_t  g_lvl_cum_mirror;
volatile int16_t  g_ct_cum_mirror;

// Must run before the first input tick (app.c emberAfMainInitCallback, via
// dial_action_init()): a zeroed dial_coal_t reads ms_since_emit==0, which
// dial_coal_busy() (below) sees as "not idle" and reports busy forever.
void dial_custom_init(void)
{
  dial_coal_init(&s_lvl_coal);
  dial_coal_init(&s_ct_coal);
  dial_dir_init(&s_dir_filter);
}

// True while either coalescer still needs ticks to reach its next/final emit — see
// dial_action_busy() in dial_action.c.
// --- Test stimulus (docs/explanation/architecture.md §5.0): synthetic encoder counts fed into the REAL input
// tick, spread evenly over a commanded duration. Exercises everything downstream of
// the PCNT silicon: tick, coalescer, curve, sends, radio, receivers. Armed by a write
// to 0xFC00 attr 0x0007 (dial_config.c); produces no EXTI edge, so arming also kicks
// the fast tick (button_wake_input) and holds it via dial_custom_busy().
static int16_t  s_inj_counts_rem;
static uint16_t s_inj_ticks_rem;
// Delayed start (cold-start rig), MILLIS-DEADLINE (2026-07-09): the old tick
// countdown burned at the 15ms warm cadence — arming warms the dial, so a
// "10s" delay elapsed in ~300ms and every "cold" injection ran warm (the
// db31f95-logged rig gap; S4 was delivery-only because of it). Now: SWD writes
// s_inj_delay_ms; the first drain latches a millis deadline; feeding starts
// only at/after the deadline regardless of tick cadence. Drain granularity at
// idle is the 500ms input backstop — S4's latency math budgets for it.
static uint32_t s_inj_delay_ms;       // SWD-written; consumed at first drain
static uint32_t s_inj_deadline_ms;    // 0 = not latched yet
// Deadline expiry must WAKE the chip: a real detent wakes via EXTI edge, but
// the synthetic feed has no edge — a fully-asleep dial otherwise waits for the
// next long-poll (measured 2794ms of phantom "latency", 2026-07-09). This
// event fires at the deadline and kicks the input tick, EXTI-equivalently.
sl_zigbee_event_t g_inj_wake_event;
void dial_custom_inj_wake_handler(sl_zigbee_event_t *e)
{
  (void)e;
  button_wake_input();
}
static int32_t  s_inj_acc_x16;
static int32_t  s_inj_per_tick_x16;
volatile uint32_t g_inject_runs;
volatile uint32_t g_inj_feed_start_ms; // millis when feeding actually began (SWD-read)
volatile uint32_t g_inj_deadline_mirror; // deadline as latched (SWD-read; survives feed)

void dial_custom_inject(int16_t counts, uint16_t duration_ms)
{
  if (counts == 0 || duration_ms == 0) return;
  uint16_t ticks = duration_ms / TICK_MS;
  if (ticks == 0) ticks = 1;
  s_inj_counts_rem   = counts;
  s_inj_ticks_rem    = ticks;
  s_inj_acc_x16      = 0;
  s_inj_per_tick_x16 = ((int32_t)counts << 4) / (int32_t)ticks;
  s_inj_deadline_ms  = 0;   // re-latch delay (if any) against fresh millis
  g_inj_feed_start_ms = 0;
  g_inject_runs++;
  if (s_inj_delay_ms != 0) {
    sl_zigbee_event_set_delay_ms(&g_inj_wake_event, s_inj_delay_ms);
  }
  button_wake_input();
}

// SLOT-VERIFY HOOK (OTA campaign 2026-07-13, injector pattern): poke
// g_slotver_go=1 over SWD to re-run the bootloader's image validation on
// slot 0 (e.g. on a preserved failed download — pair with the
// DELETE_FAILED_DOWNLOADS=0 policy override). One validation chunk per input
// tick; dial_custom_busy() holds the fast tick while running. Results in
// g_slotver_status (raw sl_status: 0=OK, 5=IN_PROGRESS while running,
// bootloader parse/CRC errors otherwise) + g_slotver_iters.
#ifdef SL_CATALOG_SLOT_MANAGER_PRESENT
#include "slot-manager.h"
#include "api/btl_interface.h"
volatile uint32_t g_slotver_go;
volatile uint32_t g_slotver_state;   // 0 idle, 1 running, 2 done
volatile int32_t  g_slotver_status;
volatile uint32_t g_slotver_iters;
static void slotver_tick(void)
{
  if (!g_slotver_go && g_slotver_state != 1) return;
  if (g_slotver_state != 1) {
    g_slotver_go = 0;
    g_slotver_iters = 0;
    emberAfEepromInitCallback();  // sleepy: re-init storage after naps (DPD)
    sl_status_t rst = emberAfPluginSlotManagerImageIsValidReset(0);
    g_slotver_status = (int32_t)rst;
    if (rst != SL_STATUS_OK) {
      g_slotver_state = 2;
      return;
    }
    g_slotver_state = 1;
    return;
  }
  sl_status_t st = emberAfPluginSlotManagerImageIsValid();
  g_slotver_status = (int32_t)st;
  g_slotver_iters++;
  if (st != SL_STATUS_IN_PROGRESS) g_slotver_state = 2;
}
static bool slotver_busy(void) { return g_slotver_state == 1 || g_slotver_go; }

// SLOT-READ HOOK: poke g_slotread_off (byte offset into slot 0) then
// g_slotread_go=1; 64 bytes land in g_slotread_buf (SWD-readable), state 2
// when done, g_slotread_status = sl_status of the read.
volatile uint32_t g_slotread_go;
volatile uint32_t g_slotread_off;
volatile uint32_t g_slotread_state;
volatile int32_t  g_slotread_status;
volatile uint8_t  g_slotread_buf[64];
static void slotread_tick(void)
{
  if (!g_slotread_go) return;
  g_slotread_go = 0;
  emberAfEepromInitCallback();  // sleepy: re-init storage after naps (DPD)
  g_slotread_status = (int32_t)emberAfPluginSlotManagerReadExtFlash(
      g_slotread_off, (uint8_t *)g_slotread_buf, sizeof(g_slotread_buf));
  g_slotread_state = 2;
}

// Raw SPI (forensics only): the bootloader driver exposes no status-register
// or reset access — SUS/WEL/BP were invisible the whole campaign. The
// bootloader's spi_init has already configured USART1 + PB11 CS by the time
// any hook runs (emberAfEepromInitCallback below), so drive them directly.
#include "em_usart.h"
#include "em_gpio.h"
#include "em_cmu.h"

static void sring_raw_cmd(uint8_t cmd)
{
  GPIO_PinOutClear(gpioPortB, 11);
  (void)USART_SpiTransfer(USART1, cmd);
  GPIO_PinOutSet(gpioPortB, 11);
}

static uint8_t sring_raw_cmd_read(uint8_t cmd)
{
  GPIO_PinOutClear(gpioPortB, 11);
  (void)USART_SpiTransfer(USART1, cmd);
  uint8_t v = (uint8_t)USART_SpiTransfer(USART1, 0xFFu);
  GPIO_PinOutSet(gpioPortB, 11);
  return v;
}

// SLOT-WRITE HOOK (forensic repair): fill g_slotread_buf with data over SWD,
// set g_slotwrite_off + g_slotwrite_len, poke g_slotwrite_go=1; status in
// g_slotwrite_status. NOR semantics: target bytes must be erased (0xFF).
volatile uint32_t g_slotwrite_go;
volatile uint32_t g_slotwrite_off;
volatile uint32_t g_slotwrite_len;
volatile int32_t  g_slotwrite_status;
static void slotwrite_tick(void)
{
  if (!g_slotwrite_go) return;
  g_slotwrite_go = 0;
  emberAfEepromInitCallback();  // sleepy: re-init storage after naps (DPD)
  uint32_t len = g_slotwrite_len;
  if (len == 0xEEEEu) {   // magic: 4KB sector erase at g_slotwrite_off
    g_slotwrite_status = bootloader_eraseRawStorage(g_slotwrite_off, 4096u);
    return;
  }
  if (len == 0xCCCCu) {   // magic: FULL-CHIP erase (0xC7 path — no address
    // bytes on the wire; discriminates command/address corruption from
    // pump/protection classes. Wipes the whole slot.)
    g_slotwrite_status = bootloader_eraseRawStorage(0, 262144u);
    return;
  }
  if (len == 0x5050u) {   // magic: raw status read — SR(05h) | FR(48h)<<8.
    // The driver exposes WIP only; SUS/WEL/BP were invisible all campaign.
    g_slotwrite_status = (int32_t)(sring_raw_cmd_read(0x05u)
                                   | ((uint32_t)sring_raw_cmd_read(0x48u) << 8));
    return;
  }
  if (len == 0x9999u) {   // magic: flash SOFTWARE RESET (66h enable + 99h)
    sring_raw_cmd(0x66u);
    sring_raw_cmd(0x99u);
    g_slotwrite_status = 0;
    return;
  }
  if (len == 0x7A7Au) {   // magic: erase/program RESUME, both opcode dialects
    sring_raw_cmd(0x7Au);
    sring_raw_cmd(0x30u);
    g_slotwrite_status = 0;
    return;
  }
  bool unchunked = (len & 0x4000u) != 0;  // 0x4000 flag: bypass the armor
  len &= 0x3FFFu;
  if (len > sizeof(g_slotread_buf)) len = sizeof(g_slotread_buf);
  if (unchunked) {
    // Slot-manager path is table-dispatched past the __wrap armor: one
    // whole PAGE_PROG on the wire — chip-truth for content-shape tests.
    g_slotwrite_status = (int32_t)emberAfPluginSlotManagerWriteToSlot(
        0, g_slotwrite_off, (uint8_t *)g_slotread_buf, len);
    return;
  }
  // Raw path (slot 0 base = raw 0): rides the __wrap write armor, so bench
  // matrix writes exercise the exact machinery the OTA download uses.
  g_slotwrite_status = bootloader_writeRawStorage(
      g_slotwrite_off, (uint8_t *)g_slotread_buf, len);
}
#else
static void slotver_tick(void) {}
static bool slotver_busy(void) { return false; }
static void slotread_tick(void) {}
static void slotwrite_tick(void) {}
#endif

// STORAGE-WRITE FORENSIC RING (OTA campaign step 1b, 2026-07-13):
// every app->bootloader storage call is interposed via linker --wrap (flags
// injected by firmware/build.sh into the generated dial.project.mak) and
// logged as a 12-byte event:
//   head log     = first SRING_HEAD_N events since boot (download-start order
//                  is where the sector-0/1 holes must be explained)
//   anomaly ring = all erases + inits + any write with nonzero status, busy
//                  storage at entry, or a failed post-write readback compare
// The readback compare is the tripwire for the observed defect class: a write
// whose status says OK but whose first 4 bytes don't read back is the silent
// swallow caught in the act, with a timestamp to line up against erase events.
// Read/clear with tools/hil/slothooks.py ring.
#include "api/btl_interface.h"
#include <string.h>

#define SRING_OP_WRITE_RAW   1u
#define SRING_OP_ERASE_RAW   2u
#define SRING_OP_INIT        3u
#define SRING_OP_WRITE_SLOT  4u
#define SRING_FL_BUSY_AT_ENTRY 0x10u
#define SRING_FL_READBACK_DIFF 0x20u
#define SRING_FL_READBACK_SKIP 0x40u

typedef struct {
  uint32_t ms;    // halCommonGetInt32uMillisecondTick at log time
  uint32_t off;   // raw storage address (op 4: slot-relative offset)
  uint16_t len;   // clamped at 0xFFFF
  uint8_t  opfl;  // op in low nibble, SRING_FL_* in high nibble
  uint8_t  st;    // 0 = OK, else ((status>>8)&0xF)<<4 | (status&0xF)
} sring_ev_t;

#define SRING_HEAD_N 96u
#define SRING_ANOM_N 160u
volatile sring_ev_t g_sring_head[SRING_HEAD_N];
volatile uint32_t   g_sring_head_n;
volatile sring_ev_t g_sring_anom[SRING_ANOM_N];
volatile uint32_t   g_sring_anom_i;  // total anomalies ever; slot = i % N
volatile uint32_t   g_sring_w_total, g_sring_e_total, g_sring_i_total;
volatile uint32_t   g_sring_diff_total, g_sring_busy_total;
volatile uint32_t   g_sring_retry_total, g_sring_heal_total, g_sring_giveup_total;
volatile int32_t    g_sring_last_err;
static bool s_sring_init_ok;
// sl_platform_init runs bootloader_init BEFORE sl_sleeptimer_init; millis
// asserts (base-replacement.c:82) until the sleeptimer is up, so the very
// first init event logs ms=0 and everything after uses the real clock.
// PAID FOR 2026-07-13: this exact call boot-looped the dial into the
// bootloader's reset-counter park (PC 0x8d0, all app counters zero).
static bool s_sring_ms_ok;

static uint32_t sring_ms(void)
{
  return s_sring_ms_ok ? halCommonGetInt32uMillisecondTick() : 0;
}

static uint8_t sring_pack_status(int32_t st)
{
  if (st == 0) return 0;
  return (uint8_t)(((((uint32_t)st >> 8) & 0xFu) << 4) | ((uint32_t)st & 0xFu));
}

static void sring_log(uint8_t opfl, uint32_t off, uint32_t len, int32_t st)
{
  sring_ev_t ev;
  ev.ms   = sring_ms();
  ev.off  = off;
  ev.len  = (len > 0xFFFFu) ? 0xFFFFu : (uint16_t)len;
  ev.opfl = opfl;
  ev.st   = sring_pack_status(st);
  if (st != 0) g_sring_last_err = st;
  if (g_sring_head_n < SRING_HEAD_N) {
    memcpy((void *)&g_sring_head[g_sring_head_n], &ev, sizeof ev);
    g_sring_head_n++;
  }
  uint8_t op = opfl & 0x0Fu;
  if ((opfl & 0xF0u) != 0 || ev.st != 0
      || op == SRING_OP_ERASE_RAW || op == SRING_OP_INIT) {
    memcpy((void *)&g_sring_anom[g_sring_anom_i % SRING_ANOM_N], &ev, sizeof ev);
    g_sring_anom_i++;
  }
}

// Both probes touch the SPI bus and must never run before the first
// successful bootloader_init (unclocked USART hangs the status poll).
static uint8_t sring_busy_at_entry(void)
{
  if (!s_sring_init_ok) return 0;
  return bootloader_storageIsBusy() ? SRING_FL_BUSY_AT_ENTRY : 0;
}

// Bounded WIP wait; false = chip still claims busy at the bound (the status
// line itself goes bad during swallow storms — never spin unbounded here).
static bool sring_wait_idle(uint32_t bound_ms)
{
  uint32_t t0 = halCommonGetInt32uMillisecondTick();
  while (bootloader_storageIsBusy()) {
    if ((halCommonGetInt32uMillisecondTick() - t0) > bound_ms) {
      return false;
    }
  }
  return true;
}

// FULL-length readback compare. The 2026-07-13 forensic download proved a
// 4-byte probe is not enough: a page-boundary-split write can land its first
// chunk and lose the second (the canonical 42-byte hole at 0x1000).
static bool sring_verify(uint32_t address, const uint8_t *data, size_t length)
{
  uint8_t back[64];
  size_t done = 0;
  while (done < length) {
    size_t n = length - done;
    if (n > sizeof back) n = sizeof back;
    if (bootloader_readRawStorage(address + done, back, n) != BOOTLOADER_OK) {
      return false;
    }
    if (memcmp(back, data + done, n) != 0) {
      return false;
    }
    done += n;
  }
  return true;
}

extern int32_t __real_bootloader_init(void);
extern int32_t __real_bootloader_writeRawStorage(uint32_t address,
                                                 uint8_t *buffer,
                                                 size_t length);
extern int32_t __real_bootloader_eraseRawStorage(uint32_t address,
                                                 size_t length);
extern int32_t __real_bootloader_writeStorage(uint32_t slotId, uint32_t offset,
                                              uint8_t *buffer, size_t length);

// ICC-A-1: PF3 IS THE EXTERNAL FLASH'S POWER (basilfx TRADFRI-Hacking:
// "PF3 enables the SPI NOR flash"; bench-proven 2026-10-09 on a second dial — PF3
// low: JEDEC 00 00 00, PF3 high: 9D 40 12). Unpowered, the chip limps on
// leakage through the SPI lines: reads mostly work, erase/program starve —
// the entire July "brownout wedge / dying die" saga. Drive it high before
// the bootloader's first storage access and never low (a bench dial's hand-wired VCC
// rework sits on the same net). Strong drive: program current comes through it.
static void flash_power_on(void)
{
  CMU_ClockEnable(cmuClock_GPIO, true);
  GPIO_DriveStrengthSet(gpioPortF, gpioDriveStrengthStrongAlternateStrong);
  GPIO_PinModeSet(gpioPortF, 3, gpioModePushPull, 1);
}

int32_t __wrap_bootloader_init(void)
{
  flash_power_on();
  int32_t st = __real_bootloader_init();
  if (st == BOOTLOADER_OK) {
    s_sring_init_ok = true;
  }
  g_sring_i_total++;
  sring_log(SRING_OP_INIT, 0, 0, st);
  // sl_platform_init inits the sleeptimer immediately after this returns,
  // before any other storage op can run.
  s_sring_ms_ok = true;
  return st;
}

// A dead/absent external flash must cost OTA only, never the product.
// PAID FOR 2026-10-07: with storage init failed the bootloader reports
// partSize 0 and ota-storage-eeprom.c:179 asserts partSize >= slot size
// on every boot -> app boot loop. Failing driver init makes the storage
// layer report ERROR instead; refusing invalidate makes startDownload
// abort before the page-erase loop (which would spin on pageSize 0).
extern bool __real_emberAfOtaStorageDriverInitCallback(void);
extern EmberAfOtaStorageStatus
__real_emberAfOtaStorageDriverInvalidateImageCallback(void);

bool __wrap_emberAfOtaStorageDriverInitCallback(void)
{
  if (!s_sring_init_ok) return false;
  return __real_emberAfOtaStorageDriverInitCallback();
}

EmberAfOtaStorageStatus __wrap_emberAfOtaStorageDriverInvalidateImageCallback(void)
{
  if (!s_sring_init_ok) return EMBER_AF_OTA_STORAGE_ERROR;
  return __real_emberAfOtaStorageDriverInvalidateImageCallback();
}

// IKEA's stock bootloader declares a slot bigger than its flash part (see
// dial_slot_clamp_len). Clamp what the slot manager sees, so a dial taken over
// by OTA keeps running — and keeps OTA — on the stock bootloader.
extern int32_t __real_bootloader_getStorageSlotInfo(uint32_t slotId,
                                                    BootloaderStorageSlot_t *slot);

int32_t __wrap_bootloader_getStorageSlotInfo(uint32_t slotId,
                                             BootloaderStorageSlot_t *slot)
{
  int32_t st = __real_bootloader_getStorageSlotInfo(slotId, slot);
  if (st == BOOTLOADER_OK) {
    BootloaderStorageInformation_t info;
    bootloader_getStorageInfo(&info);
    if (info.info != NULL) {
      slot->length = dial_slot_clamp_len(slot->address, slot->length,
                                         info.info->partSize);
    }
  }
  return st;
}

// WRITE ARMOR v2 (campaign 1c; 2026-07-13
// evening): this unit's flash programs UNRELIABLY under load — larger
// PAGE_PROGs stochastically land weak (failed-to-program 1-bits) or get
// refused outright, while 1-byte programs measured 8/8 clean. NOR repair
// is reprogram-accumulation: failed bits are 1s that each pass pulls
// toward 0; identical-data rewrites can never need a 0->1. So: write in
// SRING_CHUNK-byte chunks (small per-op pump load), full-verify each, and
// re-program a failing chunk with escalating backoff until it converges.
// verifyErased in OUR bootloader is permissive (build-bootloader.sh) so
// accumulation is not blocked by NEEDS_ERASE over a weak landing. No
// convergence -> LOUD abort (STORAGE_GENERIC): the OTA client fails in
// seconds, resumably, instead of storing garbage for the verifier.
#define SRING_CHUNK 4u
#define SRING_CHUNK_RETRIES 6u
#define SRING_IDLE_BOUND_MS 50u

int32_t __wrap_bootloader_writeRawStorage(uint32_t address, uint8_t *buffer,
                                          size_t length)
{
  uint8_t fl = sring_busy_at_entry();
  int32_t st;
  if (!s_sring_init_ok || !s_sring_ms_ok || length == 0) {
    st = __real_bootloader_writeRawStorage(address, buffer, length);
  } else {
    st = BOOTLOADER_OK;
    bool healed = false;
    for (size_t done = 0; done < length && st == BOOTLOADER_OK; ) {
      size_t n = length - done;
      if (n > SRING_CHUNK) n = SRING_CHUNK;
      uint32_t tries = 0;
      for (;;) {
        st = __real_bootloader_writeRawStorage(address + done,
                                               buffer + done, n);
        if (st != BOOTLOADER_OK) break;  // range/driver error: real, loud
        if (!sring_wait_idle(SRING_IDLE_BOUND_MS)) {
          st = BOOTLOADER_ERROR_STORAGE_GENERIC;
          fl |= SRING_FL_READBACK_SKIP;
          g_sring_giveup_total++;
          break;
        }
        if (sring_verify(address + done, buffer + done, n)) {
          if (tries > 0) healed = true;
          break;
        }
        if (tries >= SRING_CHUNK_RETRIES) {
          st = BOOTLOADER_ERROR_STORAGE_GENERIC;
          fl |= SRING_FL_READBACK_DIFF;
          g_sring_giveup_total++;
          break;
        }
        tries++;
        g_sring_retry_total++;
        halCommonDelayMilliseconds((uint16_t)(5u << (tries - 1u)));
      }
      done += n;
    }
    if (healed && st == BOOTLOADER_OK) {
      fl |= SRING_FL_READBACK_DIFF;  // converged after retries (ring-visible)
      g_sring_heal_total++;
    }
  }
  g_sring_w_total++;
  if (fl & SRING_FL_READBACK_DIFF) g_sring_diff_total++;
  if (fl & SRING_FL_BUSY_AT_ENTRY) g_sring_busy_total++;
  sring_log((uint8_t)(SRING_OP_WRITE_RAW | fl), address, length, st);
  return st;
}

int32_t __wrap_bootloader_eraseRawStorage(uint32_t address, size_t length)
{
  uint8_t fl = sring_busy_at_entry();
  int32_t st = __real_bootloader_eraseRawStorage(address, length);
  g_sring_e_total++;
  if (fl & SRING_FL_BUSY_AT_ENTRY) g_sring_busy_total++;
  sring_log((uint8_t)(SRING_OP_ERASE_RAW | fl), address, length, st);
  return st;
}

int32_t __wrap_bootloader_writeStorage(uint32_t slotId, uint32_t offset,
                                       uint8_t *buffer, size_t length)
{
  (void)slotId;  // always 0 on this device (single slot)
  uint8_t fl = sring_busy_at_entry();
  int32_t st = __real_bootloader_writeStorage(slotId, offset, buffer, length);
  g_sring_w_total++;
  if (fl & SRING_FL_BUSY_AT_ENTRY) g_sring_busy_total++;
  sring_log((uint8_t)(SRING_OP_WRITE_SLOT | fl), offset, length, st);
  return st;
}

int16_t dial_custom_inject_drain(void)
{
  slotver_tick();
  slotread_tick();
  slotwrite_tick();
  if (s_inj_delay_ms != 0) {
    uint32_t now = halCommonGetInt32uMillisecondTick();
    if (s_inj_deadline_ms == 0) {
      s_inj_deadline_ms = now + s_inj_delay_ms;
      g_inj_deadline_mirror = s_inj_deadline_ms;
      // Schedule the cold-wake HERE, not in dial_custom_inject(): SWD arming
      // writes the injector variables directly and never calls that function.
      // This first drain runs within ~15ms of the post-arm resume (dial still
      // warm), so the event lands within one tick of the true deadline.
      sl_zigbee_event_set_delay_ms(&g_inj_wake_event, s_inj_delay_ms);
      return 0;
    }
    if ((int32_t)(now - s_inj_deadline_ms) < 0) return 0;
    s_inj_delay_ms = 0;
    s_inj_deadline_ms = 0;
  }
  if (s_inj_ticks_rem == 0) return 0;
  if (g_inj_feed_start_ms == 0 && s_inj_counts_rem != 0)
    g_inj_feed_start_ms = halCommonGetInt32uMillisecondTick();
  s_inj_ticks_rem--;
  int16_t out;
  if (s_inj_ticks_rem == 0) {
    out = s_inj_counts_rem;              // final tick flushes the remainder exactly
  } else {
    s_inj_acc_x16 += s_inj_per_tick_x16;
    out = (int16_t)(s_inj_acc_x16 >> 4);
    s_inj_acc_x16 -= ((int32_t)out << 4);
  }
  s_inj_counts_rem = (int16_t)(s_inj_counts_rem - out);
  return out;
}

bool dial_custom_busy(void)
{
  dial_curve_cfg_t lc = lvl_cfg();
  dial_curve_cfg_t cc = ct_cfg();
  // NOTE: s_inj_delay_ticks deliberately NOT here — during the delay the dial must
  // sleep normally (backstop ticks burn the delay); busy would keep it warm and
  // defeat the cold-start rig.
  return s_inj_ticks_rem != 0
    || slotver_busy()
    || dial_coal_busy(&s_lvl_coal, &lc)
    || dial_coal_busy(&s_ct_coal, &cc);
}

// Cumulative rotation position frame (CUSTOM rotation, v2.1 — see the rationale above).
// axis: ROT_AXIS_LEVEL or ROT_AXIS_CT. pos: the axis's new running cumulative position
// (s_lvl_cum/s_ct_cum), already updated by the caller BEFORE this call. Sent EXACTLY like
// send_gesture() further below (direct unicast to the coordinator, explicit endpoints, no
// binding walker — 0xFC00 has no binding). Fire-and-forget. RENDER-CRITICAL since
// 2026-07-09 (db31f95 healed-delta verdict; docs/explanation/architecture.md §3.1 revised 2026-07-13): the converter
// diffs these cumulative positions into action_delta, which is what the HA forwarder
// renders — any arriving frame heals all prior FaF loss (M6: render paths consume
// healed/absolute signals). Standard Steps are parked (level_step_sized below) pending
// the P2 binding-walker fix, so this is currently the ONLY rotation wire.
static void rotation_send(uint8_t axis, int16_t pos)
{
  emberAfFillCommandSymfoniskGestureClusterrotation(axis, pos);
  emberAfGetCommandApsFrame()->sourceEndpoint = DIAL_ENDPOINT;
  clear_aps_retry();
  emberAfSetCommandEndpoints(DIAL_ENDPOINT, 1 /* coordinator ep */);
  emberAfSendCommandUnicast(EMBER_OUTGOING_DIRECT, 0x0000 /* ZC */);
  g_rot_sends++;
  if (s_wake_send_pending) {   // wake trace: close the pair at first frame
    g_wake_first_send_ms[g_wake_trace_wr & (WAKE_TRACE_LEN - 1u)] =
      halCommonGetInt32uMillisecondTick();
    g_wake_trace_wr++;
    s_wake_send_pending = false;
  }
}

// docs/explanation/architecture.md §3.1 (P1): each coalescer emit renders as ONE standard ZCL Step carrying a
// fixture-side fade time ≈ the emit window — the same wire any Zigbee bulb understands
// (direct binding) and the thin HA forwarder maps onto the lamp's glide_step service.
// The transition time is the window in deciseconds (ZCL 0.1s units), floor 1: the
// fixture's fade engine bridges between emits, so the network cadence never shows.
static uint16_t __attribute__((unused)) window_transtime_ds(const dial_curve_cfg_t *cfg)
{
  uint16_t ds = (uint16_t)((cfg->window_ms + 50) / 100);
  return ds ? ds : 1;
}

// Level Step to bindings (genLevelCtrl 0x02). mode 0 = up, 1 = down.
// FIRE-AND-FORGET (2026-07-09 feel-session trace): sustained ACK-awaiting sends from
// a sleepy device serialize the TX queue into 0.8-1.4s flush bursts — the measured
// "APS-ACK saturates at rotation rates" failure (docs/reference/hardware.md) that clear_aps_retry()
// exists for on the 0x01 path. The OEM's own Move/Stop frames are FaF; a lost Step
// costs one detent of travel (accepted trade, docs/explanation/architecture.md §3.3).
volatile uint32_t g_step_sends;   // submission-side counter (SWD-diffed in signal checks)

// cold = first emit after coalescer idle: KEEP the APS retry bit — the historical
// cold-start armor (the deleted twin re-fires' lesson, ported): the first frames
// after EM2 wake die at the MAC (measured); APS retries of the SAME frame are
// deduplicated by the coordinator, so unlike a re-fired relative Step this cannot
// double-apply. Sustained emits stay FaF (retry saturates at rotation rates).
static void __attribute__((unused)) level_step_sized(uint8_t mode, uint8_t size, uint16_t transtime_ds, bool cold)
{
  emberAfFillCommandLevelControlClusterStep(mode, size, transtime_ds, 0, 0);
  if (!cold) clear_aps_retry();
  send_to_bindings();
  g_step_sends++;
}

// CT Step to bindings (colorCtrl stepColorTemperature). mode 1 = up (warmer/more
// mireds), 3 = down. min/max 0 = no constraint (the fixture applies its own limits).
// Fire-and-forget — same rationale as level_step_sized().
static void __attribute__((unused)) ct_step_sized(uint8_t mode, uint16_t size, uint16_t transtime_ds, bool cold)
{
  emberAfFillCommandColorControlClusterStepColorTemperature(mode, size, transtime_ds,
                                                            0, 0, 0, 0);
  if (!cold) clear_aps_retry();
  send_to_bindings();
}

// CUSTOM rotation: coalesced-delta cumulative position on both axes — level (not held) and
// CT (held). Precedence (§4.2): a coalescer emit on the CT axis before the hold gesture fires
// → s_ct_latched (CT wins); hold gesture with no prior CT emit → s_hold_committed (hold wins,
// any subsequent turns are inert). Rotation is processed BEFORE the gesture switch each tick,
// so a turn that emits on the same tick the hold fires still wins for CT
// ("turn-before-or-at-threshold → CT").
static void custom_rotation_lvl(int16_t d, bool held)
{
  // Wall-clock elapsed since the previous input tick (same pattern as emulate's
  // decay fix): EXTI wake ticks run far faster than TICK_MS during hand rotation,
  // and EM2 sleep gaps run far slower — the coalescer needs real time, not call
  // counts (2026-07-11 wake-tick window collapse; see dial_logic.h). First call
  // reads as "long idle" (matches dial_coal_init state).
  static uint32_t s_last_ms;
  uint32_t now = halCommonGetInt32uMillisecondTick();
  uint32_t el32 = s_last_ms ? (now - s_last_ms) : 0xFFFF;
  s_last_ms = now;
  uint16_t elapsed_ms = (el32 > 0xFFFF) ? 0xFFFF : (uint16_t)el32;

  // Wake trace (see the ring's comment above): open a pair on the first
  // nonzero count after >=2s of count-silence. Runs BEFORE the direction
  // filter/axis split so the latency it measures spans the whole app path.
  if (d != 0) {
    if (s_wake_last_count_ms == 0 || (now - s_wake_last_count_ms) >= 2000u) {
      g_wake_first_count_ms[g_wake_trace_wr & (WAKE_TRACE_LEN - 1u)] = now;
      g_wake_first_send_ms[g_wake_trace_wr & (WAKE_TRACE_LEN - 1u)] = 0;
      s_wake_send_pending = true;
    }
    s_wake_last_count_ms = now;
  }

  // Direction filter BEFORE the axis split (direction invariant — see the state
  // declaration above). Downstream (coalescer, both axes) only ever sees
  // direction-consistent flow.
  d = dial_dir_tick(&s_dir_filter, d, DIR_FILTER_DEADBAND, DIR_FILTER_FLIP,
                    DIR_FILTER_DECAY_MS, elapsed_ms);

  if (s_lvl_emit_age < 0xFFFF) s_lvl_emit_age++;
  if (s_ct_emit_age < 0xFFFF) s_ct_emit_age++;
  // Rising edge: new press — reset per-press latches and both axes' coalescer state.
  if (held && !s_prev_held) {
    s_ct_latched = false; s_hold_committed = false;
    dial_coal_init(&s_ct_coal);
    dial_coal_init(&s_lvl_coal);  // press = user intent changed; discard pending level counts
  }
  // Falling edge: button released — clear the latch and discard any un-flushed CT
  // remainder/net (nothing is emitted on release).
  if (!held && s_prev_held) {
    s_ct_latched = false;
    dial_coal_init(&s_ct_coal);
  }
  s_prev_held = held;

  if (!held) {
    // Level axis: COALESCED-DELTA. Feed raw per-tick counts to the coalescer (dial_logic.c
    // dial_coal_tick); it accumulates net rotation and emits at most one sized delta per
    // ~80ms window, sized by the acceleration curve. r's sign is encoder-frame (matches d):
    // CW (d<0) = brighter, so r<0 -> LVL_UP; r>0 -> LVL_DOWN.
    g_lvl_counts_total += (uint32_t)IABS(d);
    dial_curve_cfg_t lc = lvl_cfg();
    int16_t r = dial_coal_tick(&s_lvl_coal, &lc, d, elapsed_ms);
    if (r != 0) {
      g_lvl_size_total += r;
      g_lvl_steps++;
      g_lvl_step_dir  = (r < 0) ? LVL_UP : LVL_DOWN;
      g_lvl_last_size = (uint8_t)IABS(r); // safe: lvl_cfg().size_max=254 bounds |r|
      // Wire convention (manuf 0xFC00 `rotation`, v2.1) is positive = CW = brighter; r is
      // encoder-frame (negative = CW) — negate on accumulate.
      s_lvl_cum -= r;
      g_lvl_cum_mirror = s_lvl_cum;
      // 2026-07-09 DIFFERENTIAL FIX: Step emission via the binding walker DISABLED.
      // The old (fast, 98ms-median) stack sent only direct-to-ZC unicasts; bound
      // sends from a sleepy device stall on stale address/route state after idle
      // and head-of-line-block the TX queue — delaying the telemetry frames the
      // healed-delta renderer feeds on (every laggy hand session). Nothing consumes
      // Steps today; P2 re-enables them with the walker path properly measured.
      // bool cold = (s_lvl_emit_age > (1000u / TICK_MS));
      s_lvl_emit_age = 0;
      // level_step_sized((r < 0) ? 0 : 1, (uint8_t)IABS(r), window_transtime_ds(&lc), cold);
      rotation_send(ROT_AXIS_LEVEL, s_lvl_cum);  // telemetry (feelscore ground truth)
    }
  } else {
    // Held: CT axis takes over (coalesced-delta, mirrors the level axis above).
    // s_hold_committed && !s_ct_latched: turns are inert (hold won the press) — do not feed
    // the coalescer.
    if (!s_hold_committed) {
      g_ct_counts_total += (uint32_t)IABS(d);
      dial_curve_cfg_t cc = ct_cfg();
      int16_t r = dial_coal_tick(&s_ct_coal, &cc, d, elapsed_ms);
      if (r != 0) {
        if (!s_ct_latched) {
          // Race not yet decided: the first coalescer emit confirms a sustained turn and
          // latches CT (§4.2 precedence: rotation is processed BEFORE the gesture switch in
          // custom_update, so a turn that emits on the same tick the hold gesture would fire
          // still wins for CT).
          s_ct_latched = true;
        }
        g_ct_size_total += r;
        g_ct_last_size = (uint16_t)IABS(r); // safe: ct_cfg().size_max=1000 bounds |r|
        // Wire sign is opposite of encoder-frame r — see the level axis above.
        s_ct_cum -= r;
        g_ct_cum_mirror = s_ct_cum;
        // Step emission disabled — see the level-axis differential-fix note above.
        s_ct_emit_age = 0;
        // ct_step_sized((r < 0) ? 1 : 3, (uint16_t)IABS(r), window_transtime_ds(&cc), ct_cold);
        rotation_send(ROT_AXIS_CT, s_ct_cum);  // telemetry
      }
    }
  }
}

// Manuf 0xFC00 hold gesture: direct unicast to the coordinator (NOT the binding walker —
// 0xFC00 has no binding; these are HA-only events). Endpoints must be set explicitly before
// EMBER_OUTGOING_DIRECT or the send is rejected (no binding entry to infer them from).
static void send_gesture(uint8_t gesture_id, uint16_t duration_ms)
{
  emberAfFillCommandSymfoniskGestureClustergesture(gesture_id, duration_ms);
  emberAfGetCommandApsFrame()->sourceEndpoint = DIAL_ENDPOINT;
  emberAfSetCommandEndpoints(DIAL_ENDPOINT, 1 /* coordinator ep */);
  emberAfSendCommandUnicast(EMBER_OUTGOING_DIRECT, 0x0000 /* ZC */);
  g_act_manuf_sends++;
}

// CUSTOM: expanded vocabulary, diverging from EMULATE per spec §4.
//   Coalesced-delta cumulative-position rotation on both axes (custom_rotation_lvl, v2.1):
//   level when not held, colour-temp (§4.2 latch) when held+turned — manuf 0xFC00 `rotation`
//   telemetry only (docs/explanation/architecture.md §3.1). genScenes RecallScene for double/triple; manuf 0xFC00 hold
//   frames.
void dial_custom_update(int16_t d, bool held, button_event_t ev)
{
  g_act_custom_calls++;
  // Rotation FIRST: may set s_ct_latched before the gesture switch sees HOLD/CLICK_HOLD.
  // A turn that emits on the same tick the hold gesture fires still wins for CT
  // (§4.2 "turn-before-or-at-threshold → CT").
  custom_rotation_lvl(d, held);

  switch (ev.type) {
    case BUTTON_GESTURE_CLICK:
      onoff_toggle();
      break;
    case BUTTON_GESTURE_DOUBLE: {
      // Reset cycle index; recall scene 1 (double = "go to favourite").
      uint16_t grp = dial_scene_group_get();
      s_scene_idx = 1;
      emberAfFillCommandScenesClusterRecallScene(grp, 1, 0);
      send_to_bindings();
      g_act_scene_sends++;
      break;
    }
    case BUTTON_GESTURE_MULTI: {
      // Advance cycle index (wraps 1..SCENE_CYCLE_N); recall that scene.
      uint16_t grp = dial_scene_group_get();
      s_scene_idx = dial_scene_next(s_scene_idx, SCENE_CYCLE_N);
      emberAfFillCommandScenesClusterRecallScene(grp, s_scene_idx, 0);
      send_to_bindings();
      g_act_scene_sends++;
      break;
    }
    case BUTTON_GESTURE_HOLD:
      // Hold fires at T_HOLD_MS. CT latch means a turn won this press — suppress hold.
      if (!s_ct_latched) { s_hold_committed = true; send_gesture(GESTURE_HOLD, 0); }
      break;
    case BUTTON_GESTURE_CLICK_HOLD:
      if (!s_ct_latched) { s_hold_committed = true; send_gesture(GESTURE_CLICK_HOLD, 0); }
      break;
    case BUTTON_GESTURE_HOLD_RELEASE:
      // CT release handled by falling edge in custom_rotation_lvl (latch clear + coalescer
      // discard; v2 has no Stop frame).
      if (s_hold_committed) send_gesture(GESTURE_HOLD_REL, ev.duration_ms);
      break;
    case BUTTON_GESTURE_CLICK_HOLD_RELEASE:
      if (s_hold_committed) send_gesture(GESTURE_CLICK_HOLD_REL, ev.duration_ms);
      break;
    default: break;
  }
}

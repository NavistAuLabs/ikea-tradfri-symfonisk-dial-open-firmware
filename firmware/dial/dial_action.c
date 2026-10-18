/***************************************************************************//**
 * @file dial_action.c
 * @brief Gesture/encoder -> ZCL command mapping.
 *
 * EMULATE (0) — strict E1744 parity: rotation uses LevelControl Move + Stop (NOT
 * Step-per-detent): one frame starts continuous dimming, the light interpolates
 * internally, one Stop ends it — 2 frames per gesture at any spin speed, and it's
 * the verified IKEA E1744 pattern. A new Move supersedes an in-flight Move (ZCL),
 * so direction reversal just sends a new Move. click->Toggle, double->Step up,
 * triple->Step down; no hold output, no CT. All EMULATE commands go to the binding
 * table (see send_to_bindings() below). See dial_emulate.c.
 *
 * CUSTOM (1) — expanded vocabulary (§4): rotation on BOTH axes is coalesced-delta
 * (dial_logic.h dial_coal_t) — net encoder rotation accumulates and emits a sized
 * delta once per ~80ms window, an acceleration curve sizing it instead of a
 * time-based ramp. Each emit updates a per-axis running CURVED CUMULATIVE position
 * and sends the new absolute position over the manuf 0xFC00 `rotation` command
 * (direct-to-coordinator unicast, fire-and-forget — see rotation_send() in
 * dial_custom.c). docs/explanation/architecture.md §3.1: this is telemetry only for now; standard ZCL Step
 * emission lands in P1. Also: genScenes double/triple, manuf-0xFC00 hold frames
 * (also direct ZC unicast). See dial_custom.c.
 *
 * EMULATE/toggle/scenes/gesture commands are dual-sent to the binding table:
 * emberAfSendCommandMulticastToBindings (group bindings -> direct APS multicast to
 * the light group, coordinator out of the data path = low latency) AND
 * emberAfSendCommandUnicastToBindings (unicast bindings -> coordinator, so z2m still
 * sees every action). The unicast-only walker SKIPS group bindings (af-common.c:560
 * filters to EMBER_UNICAST_BINDING), so the multicast call is required for group
 * control. One command fill feeds both sends (the buffer mutations in send() are
 * idempotent). Each walker no-ops harmlessly when no binding of its type exists, so
 * this self-adapts to whatever bindings z2m has configured. The bindings themselves
 * (light group + coordinator) are set up on the z2m side after join. CUSTOM rotation
 * and manuf gesture frames bypass this entirely (direct unicast — 0xFC00 has no
 * binding; these are HA-only events).
 ******************************************************************************/
#include "dial_action.h"
#include "dial_action_internal.h"
#include "dial_mode.h"

#include "app/framework/include/af.h"

// Defined in app.c. When set, mode-switch LED confirm is playing and a reset
// is imminent — suppress all ZCL output until the scheduled reset fires.
extern volatile bool g_mode_switch_pending;

// Tuning. RATE is LevelControl level-units/sec (0-254 scale); 195 matches the
// stock E1744 dial (emulate parity).
#define LVL_RATE             195
// Double/triple-click = LevelControl Step up/down — emulate parity with the real
// E1744 dial (HIL-captured side-by-side: brightness_step_up on double,
// brightness_step_down on triple; step_size 1, transition_time 0).
#define STEP_SIZE            1
#define STEP_TRANSITION_DS   0

// --- bring-up instrumentation (read over SWD) ---
// Count-stream tap: 1024 ticks (~15s) of per-tick deltas, SWD-read corpus.
#define COUNT_TRACE_LEN 1024
volatile int8_t   g_count_trace[COUNT_TRACE_LEN];
volatile uint32_t g_count_trace_wr;
volatile uint32_t g_act_calls;        // dial_action_update invocations
volatile uint32_t g_act_joined;       // invocations seen as JOINED (gate passed)
volatile uint32_t g_act_sends;        // gesture dispatches (one per command, not per APS frame)
volatile uint8_t  g_act_netstate;     // last emberAfNetworkState()
// Per-path return status of the last dual-send. EMBER_INVALID_BINDING_INDEX (0x70) is the
// EXPECTED "no binding of that type" value, not an error. EMBER_SUCCESS (0x00) = sent.
volatile uint8_t  g_act_mc_status;    // last emberAfSendCommandMulticastToBindings() status (group)
volatile uint8_t  g_act_uc_status;    // last emberAfSendCommandUnicastToBindings()  status (coordinator)
volatile uint32_t g_act_mc_ok;        // count of multicast sends that returned SUCCESS
volatile uint32_t g_act_uc_ok;        // count of unicast   sends that returned SUCCESS
volatile uint8_t  g_act_mode;         // last mode dispatched (0=EMULATE, 1=CUSTOM)

// Dual-send: offer the just-filled command to BOTH binding walkers. Multicast first (the
// latency-critical direct-to-group path), then unicast (coordinator visibility). One fill
// feeds both — send() only mutates idempotent state (msg[0] disable-default-response bit,
// apsFrame options/groupId/destEp re-set per binding) so no re-fill is needed.
void send_to_bindings(void)
{
  emberAfGetCommandApsFrame()->sourceEndpoint = DIAL_ENDPOINT;
  g_act_mc_status = emberAfSendCommandMulticastToBindings();
  if (g_act_mc_status == EMBER_SUCCESS) g_act_mc_ok++;
  g_act_uc_status = emberAfSendCommandUnicastToBindings();
  if (g_act_uc_status == EMBER_SUCCESS) g_act_uc_ok++;
  g_act_sends++;
}

void level_move(uint8_t dir)
{
  if (dir == LVL_UP) {
    emberAfFillCommandLevelControlClusterMoveWithOnOff(LVL_UP, LVL_RATE);
  } else {
    // Plain Move (not WithOnOff) for down: don't switch an off light on just to
    // immediately dim it. optionMask/optionOverride = 0.
    emberAfFillCommandLevelControlClusterMove(LVL_DOWN, LVL_RATE, 0, 0);
  }
  send_to_bindings();
}

void level_stop(void)
{
  emberAfFillCommandLevelControlClusterStop(0, 0);
  send_to_bindings();
}

void level_step(uint8_t dir)
{
  // Plain Step (not WithOnOff), optionMask/optionOverride = 0 — matches the E1744.
  emberAfFillCommandLevelControlClusterStep(dir, STEP_SIZE, STEP_TRANSITION_DS, 0, 0);
  send_to_bindings();
}

void onoff_toggle(void)
{
  emberAfFillCommandOnOffClusterToggle();
  send_to_bindings();
}

// CUMULATIVE-POSITION ROTATION TRANSPORT (spec v2.1 addendum, 2026-07-03): rotation no longer
// emits ZCL relative Steps (LevelControl/ColorControl) at all — docs/explanation/architecture.md §3.1: this is telemetry
// only for now; standard ZCL Step emission lands in P1. Each coalescer emit (custom_rotation_lvl
// in dial_custom.c) updates a per-axis running CURVED CUMULATIVE position (s_lvl_cum/s_ct_cum) and
// sends the new absolute position over the manuf 0xFC00 `rotation` command (rotation_send() in
// dial_custom.c) — fire-and-forget, full window rate, both axes. Bench
// 2026-07-02/03 found BOTH failure modes of the old delta-Step transport unacceptable:
// APS-ACK retry saturates the in-flight window at rotation rates (~40-60% submission
// failures), while fire-and-forget silently drops frames at the MAC level (post-EM2-wake on
// the level axis, and generally on the low-rate CT axis) — and because Steps are RELATIVE,
// any lost frame is missing travel, felt as dead zones/jumps. Cumulative position fixes this
// at the root: we own both ends (dial firmware + z2m converter), so a dropped frame simply
// never arrives — the NEXT arriving frame carries the correct absolute (wrap-safe-diffed)
// position and the light catches up in one step. Loss becomes latency, never missing travel.
// This retires the commit-on-success/uncommit/reliable-first-emit machinery entirely (see
// bf27c0b/47e5d46) — there is nothing to retry or roll back when every frame is self-healing.
//
// Verified the APS-retry clear below survives to the radio: every emberAfFillCommand*() call
// resets apsFrame->options = EMBER_AF_DEFAULT_APS_OPTIONS (includes EMBER_APS_OPTION_RETRY —
// config.h) UNCONDITIONALLY, so the clear must happen AFTER the fill (done in rotation_send()
// in dial_custom.c). rotation_send(), like send_gesture() in dial_custom.c, uses
// emberAfSendCommandUnicast(...) -> emberAfSendCommandUnicastWithCallback() ->
// emberAfSendUnicastWithCallback() (NOT the binding-walker path) -> the same static send()
// (af-common.c:1024) that the binding-walker unicast path also funnels through. send() only
// re-forces the retry bit via sli_zigbee_af_apply_retry_override() if the app has called
// emberAfSetRetryOverride() (util.c) to set a global override — this app never does (its
// default is EMBER_AF_RETRY_OVERRIDE_NONE, a no-op), so the bit we clear here is untouched
// all the way to sli_zigbee_af_send().
void clear_aps_retry(void)
{
  emberAfGetCommandApsFrame()->options &= ~EMBER_APS_OPTION_RETRY;
}

// Must run before the first input tick (app.c emberAfMainInitCallback, alongside
// dial_mode_init_cache()/button_init()): a zeroed dial_coal_t reads ms_since_emit==0,
// which dial_coal_busy() (in dial_custom.c) sees as "not idle" and reports busy forever.
void dial_action_init(void)
{
  dial_custom_init();
}

// True while a LevelControl Move is in flight (Stop still pending), OR either coalescer
// still needs ticks to reach its next/final emit (button.c:306 gates the fast input tick on
// this return — a coalescer only advances on ticks it receives). Relies on dial_action_init()
// having run (see above for why: a zeroed s_lvl_coal/s_ct_coal reads busy).
bool dial_action_busy(void)
{
  return dial_emulate_busy() || dial_custom_busy();
}

void dial_action_update(int16_t d, bool held, button_event_t ev)
{
  if (g_mode_switch_pending) return;   // mode-switch confirm window: suppress all output
  g_act_calls++;
  g_act_netstate = (uint8_t)emberAfNetworkState();

  // No network yet => nothing to control; don't emit commands. State self-heals
  // on the next press once joined. (Pairing is the PB12 back button, handled in
  // button.c regardless of join state.)
  if (emberAfNetworkState() != EMBER_JOINED_NETWORK) {
    return;
  }
  g_act_joined++;

  dial_mode_t mode = dial_mode_cached();
  // Test stimulus (docs/explanation/architecture.md §5.0): synthetic counts join the real per-tick delta here —
  // everything below this line treats them identically to hardware rotation.
  d = (int16_t)(d + dial_custom_inject_drain());
  g_act_mode = (uint8_t)mode;

  // Count-stream tap (2026-07-09): rolling per-tick delta trace, read over SWD
  // (tools/hil/counttrace.py). Every hand gesture becomes a replayable host-
  // test corpus — real detent bounce and grab rock, which the injector cannot
  // produce (the input defects found so far were all injector-invisible).
  g_count_trace[g_count_trace_wr & (COUNT_TRACE_LEN - 1)] =
      (int8_t)((d > 127) ? 127 : (d < -128) ? -128 : d);
  g_count_trace_wr++;

  if (mode == DIAL_MODE_CUSTOM) {
    dial_custom_update(d, held, ev);
  } else {
    dial_emulate_update(d, held, ev);
  }
}

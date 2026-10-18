/***************************************************************************//**
 * @file dial_emulate.c
 * @brief EMULATE dial mode — E1744 WIRE contract (not byte-parity; docs/explanation/lessons.md M14).
 *
 * Contract (2026-07-09): emulate's only job is the wire —
 * same external API and events as the OEM E1744 (pinned: LVL_RATE 195,
 * Move/Stop shapes, 105ms stop, fingerprint). Internals (direction machine,
 * decay, confirm gates) are ours and are NOT the OEM's. The only true E1744
 * is the stock IKEA dial. Role: working fallback for stock blueprints.
 *
 * Rotation uses LevelControl Move + Stop (NOT Step-per-detent): one frame starts
 * continuous dimming, the light interpolates internally, one Stop ends it — 2
 * frames per gesture at any spin speed, and it's the verified IKEA E1744 pattern.
 * A new Move supersedes an in-flight Move (ZCL), so direction reversal just sends
 * a new Move. click->Toggle, double->Step up, triple->Step down; no hold output,
 * no CT. All EMULATE commands go to the binding table (see send_to_bindings() in
 * dial_action.c).
 ******************************************************************************/
#include "dial_action.h"
#include "dial_action_internal.h"
#include "dial_logic.h"

// IDLE_MS = quiet time after the last rotation pulse before Stop.
// (The old "the real dial Stops on release" theory behind 350ms was FALSIFIED —
// OEM measured <=~103ms, docs/explanation/research/oem-characterization.md.)
// DIR_DEADBAND = signed counts of sustained rotation needed to
// start/reverse a Move; filters the per-tick encoder sign-dither at detent
// boundaries that flooded Move/Stop frames.
// 2026-07-09 (2): 105ms = black's measured law (AB capture: <=~103ms min
// move->stop cycle). At 150 the 103-150ms detent-gap band — slow deliberate
// turning — stayed continuous/time-based instead of fragmenting into per-
// detent nudges; that fragmentation IS black's angle-emergent feel (s24) and
// the hand called 150 "too insensitive" at slow speeds. Direction machine is
// built for the heavier fragmentation (accumulator persists across stops).
#define ROTATE_IDLE_MS       105
#define ROTATE_IDLE_TICKS    (ROTATE_IDLE_MS / TICK_MS)
#define DIR_DEADBAND         3
// Direction-memory decay: 1 accum count per 500ms of post-stop stillness ->
// neutral from a full clamp in ~1.5s. Spans hand-hesitation fragments (150-
// 400ms) but a gesture after real idle re-earns its direction (see
// dial_logic.h, 2026-07-09).
#define DIR_DECAY_TICKS      (500 / TICK_MS)

// Rotation state machine lives in dial_logic.c (host-tested; extracted
// 2026-07-09 after the accumulator-reset-on-stop regression — see
// dial_logic.h for the pinned invariant). Zero-init == dial_emu_rot_init.
static dial_emu_rot_t s_rot;

// --- bring-up instrumentation (read over SWD) ---
volatile uint32_t g_act_emulate_calls; // dispatches routed to EMULATE path

// True while a LevelControl Move is in flight (Stop still pending) — see
// dial_action_busy() in dial_action.c.
bool dial_emulate_busy(void)
{
  return s_rot.moving;
}

// EMULATE rotation: fixed-rate (LVL_RATE 195) level Move/Stop. Direction/stop
// decisions delegate to dial_emu_rot_tick (dial_logic.c — host-tested; the
// bounce-persistence invariant is pinned by test_dial_logic.c).
static void rotation_lvl(int16_t d, bool held)
{
  // Wall-clock elapsed ticks: EM2 sleep stops the input tick, so decay must
  // see real elapsed time (2026-07-09 eve — stale-clamp-across-sleep defect).
  static uint32_t s_last_ms;
  uint32_t now = halCommonGetInt32uMillisecondTick();
  uint32_t elapsed = s_last_ms ? (now - s_last_ms) / TICK_MS : 1;
  if (elapsed < 1) elapsed = 1;
  s_last_ms = now;
  switch (dial_emu_rot_tick(&s_rot, d, held, ROTATE_IDLE_TICKS, DIR_DEADBAND, DIR_DECAY_TICKS, elapsed)) {
    case DIAL_EMU_ROT_START_CW:   level_move(LVL_UP);    break;
    case DIAL_EMU_ROT_START_CCW:  level_move(LVL_DOWN);  break;
    case DIAL_EMU_ROT_STOP:       level_stop();          break;
    default: break;
  }
}

// EMULATE: the E1744 wire contract (not byte-parity — see file header / docs/explanation/lessons.md M14).
// Rotation -> level Move/Stop at LVL_RATE. Click -> Toggle. Double -> Step up.
// Triple/multi -> Step down. Hold / hold+turn -> nothing (factory E1744 has neither).
void dial_emulate_update(int16_t d, bool held, button_event_t ev)
{
  g_act_emulate_calls++;
  rotation_lvl(d, held);

  // Discrete gestures: click/double/multi only — hold output is not in factory E1744.
  // HOLD / HOLD_RELEASE / CLICK_HOLD / CLICK_HOLD_RELEASE: fall through to default (nothing).
  switch (ev.type) {
    case BUTTON_GESTURE_CLICK:   onoff_toggle();        break;
    case BUTTON_GESTURE_DOUBLE:  level_step(LVL_UP);    break;  // E1744: brightness_step_up
    case BUTTON_GESTURE_MULTI:   level_step(LVL_DOWN);  break;  // E1744: brightness_step_down
    default: break;
  }
}

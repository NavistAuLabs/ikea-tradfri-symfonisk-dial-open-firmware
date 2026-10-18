/***************************************************************************//**
 * @file dial_action.h
 * @brief Maps dial input (encoder + button gestures) to ZCL/manuf commands.
 *
 * Branches on the persisted dial mode (RAM cache via dial_mode_cached()):
 *   EMULATE (0) — strict E1744 factory parity: rotate->level Move/Stop,
 *                 click->Toggle, double->Step up, triple->Step down; no hold output.
 *   CUSTOM  (1) — expanded vocabulary: coalesced-delta CUMULATIVE-POSITION rotation on
 *                 both axes (level when not held, colour-temp when held+turned, §4.2
 *                 latch) — manuf 0xFC00 `rotation`, v2.1 — genScenes double/triple,
 *                 manuf-0xFC00 holds.
 *
 * EMULATE/toggle/scenes commands go to the binding table (set up via z2m): bind to the
 * light group for direct ~15ms control AND to the coordinator so z2m sees every action.
 * CUSTOM rotation and manuf-0xFC00 hold frames bypass the binding table entirely (direct
 * unicast to the coordinator — 0xFC00 has no binding).
 *
 * EMULATE rotation = 2 frames (one Move, one Stop) regardless of speed. CUSTOM rotation
 * (both axes) = one cumulative-position frame per ~80ms coalescer emit window,
 * fire-and-forget (any lost frame self-heals at the next arrival).
 ******************************************************************************/
#ifndef DIAL_ACTION_H
#define DIAL_ACTION_H

#include <stdint.h>
#include <stdbool.h>
#include "button.h"   // button_event_t

/** One-time init: must run before the first input tick (see app.c
 *  emberAfMainInitCallback, alongside dial_mode_init_cache()/button_init()). */
void dial_action_init(void);

/** Drive one tick of the action layer. Called by the input tick with this
 *  tick's signed encoder delta, the live button-held state, and the gesture
 *  event (type + hold duration) the button state machine resolved this tick
 *  (ev.type == BUTTON_GESTURE_NONE if none; duration_ms non-zero only on
 *  *_RELEASE gestures).
 *  Emits ZCL/manuf commands (to the binding table or direct-unicast, depending on
 *  command) as the rotation/gesture state evolves. */
void dial_action_update(int16_t enc_delta, bool button_is_held,
                        button_event_t ev);

/** True while a LevelControl Move is in flight and a Stop is still pending.
 *  The input tick uses this to stay on the fast cadence until the gesture
 *  settles (see button.c idle-tick gating). */
bool dial_action_busy(void);

// --- per-path instrumentation (halt-read over SWD) ---
extern volatile uint8_t  g_act_mode;           // last mode dispatched (0=EMULATE, 1=CUSTOM)
extern volatile uint32_t g_act_emulate_calls;  // dispatches routed to EMULATE path
extern volatile uint32_t g_act_custom_calls;   // dispatches routed to CUSTOM path
extern volatile uint32_t g_lvl_steps;          // CUSTOM: coalescer emits, level axis (rotation-proportional)
extern volatile uint8_t  g_lvl_step_dir;       // CUSTOM: last level emit direction (0=up/brighter, 1=down/dimmer)
extern volatile uint32_t g_act_scene_sends;    // CUSTOM: genScenes RecallScene frames sent
extern volatile uint32_t g_act_manuf_sends;    // CUSTOM: manuf 0xFC00 gesture frames sent

#endif // DIAL_ACTION_H

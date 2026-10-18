/***************************************************************************//**
 * @file button.h
 * @brief PB13 push-button input + gesture detection for the SYMFONISK dial.
 *
 * Raw both-edge interrupt on PB13 (active-low) feeds a small state machine that
 * resolves semantic gestures in firmware: single / double / multi click and
 * hold (long press). `button_held` is exposed for the encoder's turn-while-held
 * fusion. Timing runs in main-loop context via the Zigbee event framework, so
 * the ISR stays tiny and there's no interrupt-context shared state.
 *
 * PB12 (back admin button) counts raw press + release edges in its ISR; the
 * tick consumes the delta with 40 ms debounce and fires dial_start_commissioning
 * on ≥4 presses. A PB12+PB13 4 s combo fires dial_mode_toggle_request.
 ******************************************************************************/
#ifndef BUTTON_H
#define BUTTON_H

#include <stdint.h>
#include <stdbool.h>

/** Resolved button gestures. */
typedef enum {
  BUTTON_GESTURE_NONE = 0,
  BUTTON_GESTURE_CLICK,              // one press+release, no second within the window
  BUTTON_GESTURE_DOUBLE,             // two clicks within the double-click window
  BUTTON_GESTURE_MULTI,              // three or more clicks in one burst
  BUTTON_GESTURE_HOLD,               // held past the hold threshold
  BUTTON_GESTURE_HOLD_RELEASE,       // released after a hold
  BUTTON_GESTURE_CLICK_HOLD,         // click burst then hold (≥1 click before threshold)
  BUTTON_GESTURE_CLICK_HOLD_RELEASE  // released after a click-hold
} button_gesture_t;

/** Gesture plus measured hold duration (non-zero only for *_RELEASE gestures). */
typedef struct { button_gesture_t type; uint16_t duration_ms; } button_event_t;

/** Configure PB13 + the gesture state machine. Call once at init (after the
 *  Zigbee event framework is up — i.e. from emberAfMainInitCallback). */
void button_init(void);

/** Service a pending input wake (P-LP): if an input ISR fired while the tick was
 *  on its slow idle cadence, re-arm the fast tick immediately. Call every pass of
 *  the main super-loop (from app_process_action), non-ISR context. */
void button_service_wake(void);

// Test tooling (docs/explanation/architecture.md §5.0): force the input tick back to fast cadence NOW — used by
// the inject_rotation stimulus, whose synthetic counts produce no encoder EXTI edge.
void button_wake_input(void);

/** True while the dial-press button (PB13) is physically pressed (active-low,
 *  filtered). Read by the encoder layer for turn-while-held. */
extern volatile bool button_held;

/** True while the back pairing button (PB12) is pressed. */
extern volatile bool button_pair_held;
extern volatile uint32_t button_pair_press_count;   // raw press-edge count (ISR)
extern volatile uint32_t button_pair_release_count; // raw release-edge count (ISR)

/** Most recently resolved gesture (latches; cleared to NONE on read via
 *  button_take_gesture()). */
button_gesture_t button_take_gesture(void);

/** Encoder rotation accumulated by the input tick, split by whether the button
 *  was held at the moment of rotation. Signed counts (CW negative, CCW positive).
 *  For bring-up validation (halt-read). */
extern volatile int32_t input_rotate_accum;
extern volatile int32_t input_turn_while_held_accum;

/** Per-gesture counters + raw edge counters — for bring-up validation. */
extern volatile uint32_t button_click_count;
extern volatile uint32_t button_double_count;
extern volatile uint32_t button_multi_count;
extern volatile uint32_t button_hold_count;
extern volatile uint32_t button_hold_release_count;
extern volatile uint32_t button_click_hold_count;
extern volatile uint32_t button_click_hold_release_count;
extern volatile uint16_t button_last_hold_ms;
extern volatile uint32_t button_press_count;
extern volatile uint32_t button_release_count;

#endif // BUTTON_H

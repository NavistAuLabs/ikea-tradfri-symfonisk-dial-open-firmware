/***************************************************************************//**
 * @file led.h
 * @brief Back-panel status LED (PB15) for the SYMFONISK dial.
 *
 * Single LED owner: all callers set a state or fire a one-shot; the engine
 * picks the highest-priority active pattern and drives PB15 (active-low).
 * Priority (highest wins): mode-switch > error > leave > just-joined >
 * pairing > unjoined heartbeat > joined-idle (off).
 ******************************************************************************/
#ifndef LED_H
#define LED_H
#include <stdint.h>
typedef enum {                 // an active overlay always wins over the steady state
  LED_ST_JOINED_IDLE = 0,      // off
  LED_ST_UNJOINED,             // heartbeat
  LED_ST_PAIRING,              // 500ms blink
  LED_ST_JUST_JOINED,          // 2s solid one-shot -> JOINED_IDLE
  LED_ST_LEAVE,                // fast flashes one-shot
  LED_ST_ERROR,                // fast flashes one-shot
  LED_ST_COMBO_SLOW,           // mode-combo hold build-up: slow flash (overlay)
  LED_ST_COMBO_FAST,           // mode-combo hold build-up: fast flash (overlay)
  LED_ST_COMBO_SOLID,          // mode-combo committed: solid until reset (overlay)
} led_state_t;

/** Configure PB15 + the pattern engine timer. Call once at init. */
void led_init(void);

/** Set the steady state (off / heartbeat / pairing blink). */
void led_set_state(led_state_t s);

/** Play a timed one-shot (just-joined / leave / error).
 *  Returns to the current steady state when the one-shot completes. */
void led_oneshot(led_state_t s);

/** Live mode-combo hold overlay, driven by the input layer as the user holds:
 *  phase 0 = clear (revert to steady / abort), 1 = slow flash, 2 = fast flash,
 *  3 = solid (committed). Unlike led_oneshot these do NOT self-clear — the caller
 *  drives the build-up and clears on release. */
void led_combo(uint8_t phase);

#endif // LED_H

/***************************************************************************//**
 * @file dial_action_internal.h
 * @brief Shared seams between dial_action.c (dispatch + ZCL primitives),
 * dial_emulate.c (EMULATE mode) and dial_custom.c (CUSTOM mode).
 *
 * Not part of the public API — see dial_action.h for what app.c/button.c call.
 * These declarations exist so the per-mode logic can live in its own
 * translation unit without exposing file-local statics across files.
 ******************************************************************************/
#ifndef DIAL_ACTION_INTERNAL_H
#define DIAL_ACTION_INTERNAL_H

#include <stdint.h>
#include <stdbool.h>
#include "button.h"   // button_event_t

#define DIAL_ENDPOINT        1
#define IABS(x)              ((x) < 0 ? -(x) : (x))

// LevelControl move_mode
#define LVL_UP   0
#define LVL_DOWN 1

#define TICK_MS              15      // must match button.c's input tick

// --- shared ZCL primitives (defined in dial_action.c) ---
void send_to_bindings(void);
void clear_aps_retry(void);
void level_move(uint8_t dir);
void level_stop(void);
void level_step(uint8_t dir);
void onoff_toggle(void);

// --- per-mode entry points ---
void dial_emulate_update(int16_t d, bool held, button_event_t ev);
bool dial_emulate_busy(void);

void dial_custom_init(void);
void dial_custom_inject(int16_t counts, uint16_t duration_ms);
int16_t dial_custom_inject_drain(void);
void dial_custom_update(int16_t d, bool held, button_event_t ev);
bool dial_custom_busy(void);

#endif // DIAL_ACTION_INTERNAL_H

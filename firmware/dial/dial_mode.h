#ifndef DIAL_MODE_H
#define DIAL_MODE_H
#include <stdint.h>
#include <stdbool.h>

typedef enum { DIAL_MODE_EMULATE = 0, DIAL_MODE_CUSTOM = 1 } dial_mode_t;

// Read the persisted mode (validated; defaults to EMULATE on missing/corrupt).
dial_mode_t dial_mode_get(void);
// Persist + read-back-verify. Returns true only if the durable value == m.
bool dial_mode_set(dial_mode_t m);
// Apply the mode's Basic identity at boot (overwrite to custom; emulate = baked default).
void dial_mode_apply_identity(void);
// Read NVM3 once into the RAM cache; call before button_init().
void        dial_mode_init_cache(void);
// RAM cache (no NVM3 read); used by the per-tick action layer.
dial_mode_t dial_mode_cached(void);
// Configured scene group id (NVM3); 0x0000 = unset.
uint16_t    dial_scene_group_get(void);

// Instrumentation (halt-read).
extern volatile uint8_t  g_dial_mode;          // last dial_mode_get()
extern volatile uint32_t g_dial_mode_set_ok;   // successful sets
extern volatile uint32_t g_dial_mode_set_fail; // failed sets/readbacks
extern volatile uint16_t g_scene_group;        // last dial_scene_group_get()
// identity-apply instrumentation (halt-read): confirms the deferred Basic-string
// write ran for the right mode and succeeded.
extern volatile uint8_t  g_dm_apply_mode;     // mode seen by apply_identity
extern volatile uint32_t g_dm_apply_status;   // last emberAfWriteAttribute status (0=ok)
#endif

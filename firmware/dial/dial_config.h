#ifndef DIAL_CONFIG_H
#define DIAL_CONFIG_H
#include <stdint.h>

// Runtime feel-curve config for the two rotation coalescers (dial_logic.h
// dial_curve_cfg_t), exposed as seven writable attributes on the 0xFC00
// manufacturer cluster (mfgCode 0x1002) and persisted to NVM3. See
// dial_config.c for the load/sync/write sequencing (clobber-trap notes).
// The dflt values below are the runtime defaults; the ZCL xml attribute defaults
// differ on purpose (static table initialisers, overwritten at boot by the sync).
typedef struct {
  uint16_t lvl_gain_x16;       // dflt 36
  uint8_t  lvl_accel_max_x10;  // dflt 10 (accel off), clamp >= 10
  uint16_t ct_gain_x16;        // dflt 64
  uint8_t  ct_accel_max_x10;   // dflt 20, clamp >= 10
  uint8_t  accel_c_slow;       // dflt 2
  uint8_t  accel_c_fast;       // dflt 6, must be > accel_c_slow
  uint8_t  emit_window_ms;     // dflt 100, clamp 30..250
} dial_config_t;

// NVM3 -> RAM cache. Call from emberAfMainInitCallback, after NVM3 is up and
// BEFORE dial_action_init() (the cache must be authoritative for the
// coalescers from tick zero). Does NOT touch the ZCL attribute store — see
// dial_config_sync_attributes() for why.
void dial_config_init(void);

// RAM cache -> ZCL attribute store. Call from the SAME deferred post-init
// event that runs dial_mode_apply_identity() (~250ms after MainInit) — the
// app framework loads generated attribute defaults AFTER MainInit returns,
// which would otherwise clobber these values back to the XML defaults.
void dial_config_sync_attributes(void);

// RAM cache read; coalescer-tick safe (no NVM3 access).
const dial_config_t *dial_config(void);

// NOTE: the single-attribute-write handler (dial_config_attr_changed) is
// file-static in dial_config.c — its only caller is that file's own
// emberAfPostAttributeChangeCallback filter, so it is not exposed here.

// Instrumentation (halt-read over SWD).
extern volatile uint8_t  g_cfg_loaded;          // 1 once dial_config_init() has run
extern volatile uint32_t g_cfg_writes_ok;        // accepted attribute writes (post-sync)
extern volatile uint32_t g_cfg_writes_rejected;  // rejected writes (accel_c_fast <= accel_c_slow)
extern volatile uint8_t  g_cfg_window_ms;        // live mirror of cached emit_window_ms
extern volatile uint8_t  g_cfg_write_status;     // last attribute-store write status (0=success)
#endif

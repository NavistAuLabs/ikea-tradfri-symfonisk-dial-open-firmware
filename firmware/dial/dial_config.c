/***************************************************************************//**
 * @file dial_config.c
 * @brief Runtime feel-curve config: 0xFC00 server attrs <-> NVM3 <-> RAM cache.
 *
 * Sequencing (the "clobber trap" — see fix commit 7f9bda2 for
 * the Basic-cluster precedent this mirrors):
 *
 *   1. emberAfMainInitCallback calls dial_config_init(): NVM3 -> s_cfg_cache
 *      ONLY. No ZCL attribute-store writes here. The cache is authoritative
 *      for the coalescers (dial_action.c) from tick zero, regardless of
 *      attribute-store state.
 *   2. AFTER MainInit returns, the app framework loads its generated
 *      attribute DEFAULTS into the attribute store. This fires
 *      emberAfPostAttributeChangeCallback for our 7 attributes with the XML
 *      defaults (56/30/160/20/2/6/80) — NOT the persisted values. s_cfg_synced
 *      is still false at this point, so dial_config_attr_changed() ignores
 *      these calls (see step 4).
 *   3. ~250ms later, the SAME deferred zigbee event that runs
 *      dial_mode_apply_identity() (app.c identity_event_handler) also calls
 *      dial_config_sync_attributes(): s_cfg_cache -> attribute store, so z2m
 *      reads show the persisted values, not the XML defaults. This sets
 *      s_cfg_synced = true only after all 7 writes complete.
 *   4. From then on, dial_config_attr_changed() (forwarded from
 *      emberAfPostAttributeChangeCallback, below) processes real writes:
 *      range-clamp lvl/ct_accel_max_x10 and emit_window_ms, and reject (keep
 *      cached value, write it back to the attribute store) any write that
 *      would break accel_c_fast > accel_c_slow.
 ******************************************************************************/
#include "dial_config.h"
#include "dial_logic.h"
#include "dial_mode.h"
#include "nvm3.h"
#include "nvm3_default.h"
#include "app/framework/include/af.h"
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define DIAL_CONFIG_NVM3_KEY (NVM3KEY_DOMAIN_USER | 0x4D03U)
#define DIAL_CONFIG_VERSION  1u

extern void dial_mode_toggle_request(void);  // app.c (combo path)
#define SYMFONISK_MFG_CODE   0x1002u
#define SYMFONISK_ENDPOINT   1u   // mirrors dial_action.c's DIAL_ENDPOINT

// Attribute codes, matching tools/zcl/symfonisk-gesture-cluster.xml / the .zap.
#define ATTR_LVL_GAIN_X16      0x0000u
#define ATTR_LVL_ACCEL_MAX_X10 0x0001u
#define ATTR_CT_GAIN_X16       0x0002u
#define ATTR_CT_ACCEL_MAX_X10  0x0003u
#define ATTR_ACCEL_C_SLOW      0x0004u
#define ATTR_ACCEL_C_FAST      0x0005u
#define ATTR_EMIT_WINDOW_MS    0x0006u
#define ATTR_INJECT_ROTATION   0x0007u  // write-only test stimulus (docs/explanation/architecture.md §5.0)
#define ATTR_SET_MODE          0x0008u  // write-only remote mode switch (bench tooling)

typedef struct {
  uint8_t        version;
  dial_config_t  cfg;
} dial_config_blob_t;

static const dial_config_t DIAL_CONFIG_DEFAULTS = {
  .lvl_gain_x16      = 36,
  .lvl_accel_max_x10 = 10,
  .ct_gain_x16       = 64,
  .ct_accel_max_x10  = 20,
  .accel_c_slow      = 2,
  .accel_c_fast      = 6,
  .emit_window_ms    = 100,
};

static dial_config_t s_cfg_cache;
static bool          s_cfg_synced;   // true once dial_config_sync_attributes() has run

volatile uint8_t  g_cfg_loaded;
volatile uint32_t g_cfg_writes_ok;
volatile uint32_t g_cfg_writes_rejected;
volatile uint8_t  g_cfg_window_ms;
volatile uint8_t  g_cfg_write_status;   // last emberAfWriteManufacturerSpecificServerAttribute status (0=success)

// Clamp logic lives in dial_logic.c (dial_config_sanitize — host-tested; see
// test/test_dial_config.c) so the bound checks and the accel_c pair's
// wholesale-reset-on-violation behavior are machine-verified.
static bool sanitize(dial_config_t *c)
{
  return dial_config_sanitize(c, &DIAL_CONFIG_DEFAULTS);
}

static void persist(const dial_config_t *c)
{
  dial_config_blob_t blob;
  blob.version = DIAL_CONFIG_VERSION;
  blob.cfg = *c;
  (void)nvm3_writeData(nvm3_defaultHandle, DIAL_CONFIG_NVM3_KEY, &blob, sizeof(blob));
}

void dial_config_init(void)
{
  dial_config_t c = DIAL_CONFIG_DEFAULTS;
  bool need_write = true;

  uint32_t type; size_t len;
  Ecode_t e = nvm3_getObjectInfo(nvm3_defaultHandle, DIAL_CONFIG_NVM3_KEY, &type, &len);
  if (e == ECODE_NVM3_OK && type == NVM3_OBJECTTYPE_DATA && len == sizeof(dial_config_blob_t)) {
    dial_config_blob_t blob;
    if (nvm3_readData(nvm3_defaultHandle, DIAL_CONFIG_NVM3_KEY, &blob, sizeof(blob)) == ECODE_NVM3_OK
        && blob.version == DIAL_CONFIG_VERSION) {
      c = blob.cfg;
      need_write = sanitize(&c);          // only rewrite if load was corrupt
    }
    // else: type/version OK but read failed -> fall through, defaults + write-back
  }
  // else: missing / wrong type / wrong len -> defaults + write-back (need_write stays true)

  if (need_write) {
    persist(&c);
  }
  s_cfg_cache = c;
  g_cfg_window_ms = c.emit_window_ms;
  g_cfg_loaded = 1;
}

static void write_u8(uint16_t attr_id, uint8_t v)
{
  g_cfg_write_status = (uint8_t)emberAfWriteManufacturerSpecificServerAttribute(
                                    SYMFONISK_ENDPOINT, ZCL_SYMFONISK_GESTURE_CLUSTER_ID,
                                    attr_id, SYMFONISK_MFG_CODE, &v, ZCL_INT8U_ATTRIBUTE_TYPE);
}

static void write_u16(uint16_t attr_id, uint16_t v)
{
  g_cfg_write_status = (uint8_t)emberAfWriteManufacturerSpecificServerAttribute(
                                    SYMFONISK_ENDPOINT, ZCL_SYMFONISK_GESTURE_CLUSTER_ID,
                                    attr_id, SYMFONISK_MFG_CODE, (uint8_t *)&v, ZCL_INT16U_ATTRIBUTE_TYPE);
}

void dial_config_sync_attributes(void)
{
  // s_cfg_synced is still false through all 7 of these writes, so the
  // emberAfPostAttributeChangeCallback firings they trigger are ignored by
  // dial_config_attr_changed() below (step 3/4 in the file header).
  write_u16(ATTR_LVL_GAIN_X16,      s_cfg_cache.lvl_gain_x16);
  write_u8 (ATTR_LVL_ACCEL_MAX_X10, s_cfg_cache.lvl_accel_max_x10);
  write_u16(ATTR_CT_GAIN_X16,       s_cfg_cache.ct_gain_x16);
  write_u8 (ATTR_CT_ACCEL_MAX_X10,  s_cfg_cache.ct_accel_max_x10);
  write_u8 (ATTR_ACCEL_C_SLOW,      s_cfg_cache.accel_c_slow);
  write_u8 (ATTR_ACCEL_C_FAST,      s_cfg_cache.accel_c_fast);
  write_u8 (ATTR_EMIT_WINDOW_MS,    s_cfg_cache.emit_window_ms);
  s_cfg_synced = true;
}

const dial_config_t *dial_config(void)
{
  return &s_cfg_cache;
}

static void dial_config_attr_changed(uint16_t attr_id, const uint8_t *value, uint8_t size)
{
  // Pre-sync churn (framework's generated-default load, or our own sync
  // writes above) must not overwrite the NVM3-persisted cache.
  if (!s_cfg_synced) return;

  // Test stimulus: (counts & 0xFFFF) << 16 | duration_ms. Fire-and-forget trigger —
  // never cached, never persisted, no write-back. Handled before the config switch.
  // Remote mode switch (bench tooling): write 0=EMULATE / 1=CUSTOM. Reuses the
  // combo path verbatim (persist + lock + LED confirm + clean reboot). No-op if
  // already in the requested mode.
  if (attr_id == ATTR_SET_MODE) {
    if (size != 1) return;
    uint8_t want = value[0];
    if (want > 1) return;
    if ((dial_mode_t)want != dial_mode_get()) dial_mode_toggle_request();
    return;
  }

  if (attr_id == ATTR_INJECT_ROTATION) {
    if (size != 4) return;
    uint32_t v = emberAfGetInt32u(value, 0, size);
    dial_custom_inject((int16_t)(uint16_t)(v >> 16), (uint16_t)(v & 0xFFFFu));
    return;
  }

  dial_config_t c = s_cfg_cache;    // candidate
  bool reject = false;

  switch (attr_id) {
    case ATTR_LVL_GAIN_X16:
      if (size != 2) return;
      c.lvl_gain_x16 = emberAfGetInt16u(value, 0, size);
      break;
    case ATTR_LVL_ACCEL_MAX_X10:
      if (size != 1) return;
      c.lvl_accel_max_x10 = value[0];
      if (c.lvl_accel_max_x10 < 10) c.lvl_accel_max_x10 = 10;
      break;
    case ATTR_CT_GAIN_X16:
      if (size != 2) return;
      c.ct_gain_x16 = emberAfGetInt16u(value, 0, size);
      break;
    case ATTR_CT_ACCEL_MAX_X10:
      if (size != 1) return;
      c.ct_accel_max_x10 = value[0];
      if (c.ct_accel_max_x10 < 10) c.ct_accel_max_x10 = 10;
      break;
    case ATTR_ACCEL_C_SLOW:
      if (size != 1) return;
      c.accel_c_slow = value[0];
      if (c.accel_c_fast <= c.accel_c_slow) reject = true;
      break;
    case ATTR_ACCEL_C_FAST:
      if (size != 1) return;
      c.accel_c_fast = value[0];
      if (c.accel_c_fast <= c.accel_c_slow) reject = true;
      break;
    case ATTR_EMIT_WINDOW_MS:
      if (size != 1) return;
      c.emit_window_ms = value[0];
      if (c.emit_window_ms < 30)  c.emit_window_ms = 30;
      if (c.emit_window_ms > 250) c.emit_window_ms = 250;
      break;
    default:
      return;    // not one of ours
  }

  // Review 2026-07-08: LIVE writes get the same full sanitize as the boot load —
  // previously the ceilings only applied at boot, so a raw out-of-range write was
  // accepted into the cache and NVM3 until the next reboot. (The per-attr floors
  // above are now redundant with sanitize but harmless.)
  if (!reject) (void)sanitize(&c);

  // Candidate identical to the cache: either a client re-wrote the value
  // that's already current, or (the case this actually exists for) this call
  // is the reject branch's OWN write-back below re-entering via
  // emberAfPostAttributeChangeCallback — its candidate recomputes to exactly
  // the unchanged cache. Returning here avoids both a redundant NVM3 persist
  // and (the real bug) double-counting: without this check the reentrant
  // call falls into the accept path and increments g_cfg_writes_ok even
  // though the original write was rejected. NOTE what this does NOT do: it
  // is NVM3/counter hygiene only, not a clobber-safety mechanism — the
  // s_cfg_synced guard above is what actually keeps the framework's pre-sync
  // default-load from stomping the persisted cache.
  if (memcmp(&c, &s_cfg_cache, sizeof(c)) == 0) return;

  if (reject) {
    g_cfg_writes_rejected++;
    // Attribute store already holds the rejected value (the framework writes
    // it before calling this callback) — overwrite with the still-valid
    // cached value so subsequent ZCL reads reflect reality. This write
    // re-enters this function (s_cfg_synced already true); the recomputed
    // candidate there matches the unchanged cache, so the memcmp check above
    // catches it and it returns without touching counters/NVM3.
    switch (attr_id) {
      case ATTR_ACCEL_C_SLOW: write_u8(ATTR_ACCEL_C_SLOW, s_cfg_cache.accel_c_slow); break;
      case ATTR_ACCEL_C_FAST: write_u8(ATTR_ACCEL_C_FAST, s_cfg_cache.accel_c_fast); break;
      default: break;
    }
    return;
  }

  s_cfg_cache = c;
  g_cfg_window_ms = s_cfg_cache.emit_window_ms;
  persist(&s_cfg_cache);
  g_cfg_writes_ok++;
}

// No other file in firmware/dial/ defines this (checked). Filters to our
// cluster/mfg/side and forwards to dial_config_attr_changed() above — this
// filter must stay the sole entry point into dial_config_attr_changed()
// (it's static; nothing else can call it), so the cluster/mfg/mask checks
// here are the only gate on what reaches it.
void emberAfPostAttributeChangeCallback(uint8_t endpoint,
                                        EmberAfClusterId clusterId,
                                        EmberAfAttributeId attributeId,
                                        uint8_t mask,
                                        uint16_t manufacturerCode,
                                        uint8_t type,
                                        uint8_t size,
                                        uint8_t *value)
{
  (void)endpoint; (void)type;
  if (clusterId != ZCL_SYMFONISK_GESTURE_CLUSTER_ID) return;
  if (manufacturerCode != SYMFONISK_MFG_CODE) return;
  if (mask != CLUSTER_MASK_SERVER) return;
  dial_config_attr_changed(attributeId, value, size);
}

// External ZCL Write Attributes (e.g. z2m's `set`) are gated BEFORE the write
// even reaches attribute storage by this callback (sli_zigbee_af_read_or_write_attribute
// in the SDK's attribute-storage.c: `if (!emberAfAttributeWriteAccessCallback(...))
// return EMBER_ZCL_STATUS_NOT_AUTHORIZED;`). HIL 2026-07-02: z2m `set emit_window_ms`
// came back NOT_AUTHORIZED from the device. The SDK ships this as a WEAK stub (default
// ALLOW-all) in global-callback.c, which our own writes never exercised (dial_config.c's
// internal emberAfWriteManufacturerSpecificServerAttribute calls bypass it entirely — only
// the OTA ZCL Write Attributes path in process-global-message.c goes through
// emberAfWriteAttributeExternal -> ... -> this callback). We provide a strong override so
// authorization for our cluster's writes is explicit and doesn't depend on whatever the
// weak default happens to resolve to; everything else keeps the SDK's ALLOW-all default.
bool emberAfAttributeWriteAccessCallback(uint8_t endpoint,
                                         EmberAfClusterId clusterId,
                                         uint16_t manufacturerCode,
                                         uint16_t attributeId)
{
  (void)attributeId;
  if (clusterId == ZCL_SYMFONISK_GESTURE_CLUSTER_ID
      && manufacturerCode == SYMFONISK_MFG_CODE
      && endpoint == SYMFONISK_ENDPOINT) {
    return true;    // authorize: our 7 config attributes are meant to be externally writable
  }
  return true;    // delegate: preserve the SDK's default ALLOW-all for every other cluster
}

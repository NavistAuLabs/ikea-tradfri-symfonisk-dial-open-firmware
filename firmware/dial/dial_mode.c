#include "dial_mode.h"
#include "dial_logic.h"
#include "nvm3.h"
#include "nvm3_default.h"
#include "app/framework/include/af.h"
#include <string.h>

#define DIAL_MODE_NVM3_KEY        (NVM3KEY_DOMAIN_USER | 0x4D01U)
#define DIAL_SCENE_GROUP_NVM3_KEY (NVM3KEY_DOMAIN_USER | 0x4D02U)

volatile uint8_t  g_dial_mode;
volatile uint32_t g_dial_mode_set_ok;
volatile uint32_t g_dial_mode_set_fail;
volatile uint16_t g_scene_group;

static dial_mode_t s_mode_cache;

dial_mode_t dial_mode_get(void)
{
  uint32_t type; size_t len; uint8_t v = DIAL_MODE_EMULATE;
  Ecode_t e = nvm3_getObjectInfo(nvm3_defaultHandle, DIAL_MODE_NVM3_KEY, &type, &len);
  if (e == ECODE_NVM3_OK && type == NVM3_OBJECTTYPE_DATA && len == 1) {
    if (nvm3_readData(nvm3_defaultHandle, DIAL_MODE_NVM3_KEY, &v, 1) != ECODE_NVM3_OK) v = DIAL_MODE_EMULATE;
  }
  // Sanitize-on-read logic lives in dial_logic.c (dial_mode_sanitize — host-tested;
  // see test/test_dial_config.c): corrupt/out-of-range v -> EMULATE fallback.
  bool needs_writeback;
  dial_mode_t m = dial_mode_sanitize(v, &needs_writeback);
  if (needs_writeback) {
    uint8_t w = (uint8_t)m;
    (void)nvm3_writeData(nvm3_defaultHandle, DIAL_MODE_NVM3_KEY, &w, 1);
  }
  g_dial_mode = (uint8_t)m;
  return m;
}

static bool nvm3_write_mode(uint8_t v)
{
  return nvm3_writeData(nvm3_defaultHandle, DIAL_MODE_NVM3_KEY, &v, 1) == ECODE_NVM3_OK;
}

static bool nvm3_read_mode(uint8_t *v)
{
  return nvm3_readData(nvm3_defaultHandle, DIAL_MODE_NVM3_KEY, v, 1) == ECODE_NVM3_OK;
}

static const dial_mode_nvm_ops_t s_mode_nvm_ops = { nvm3_write_mode, nvm3_read_mode };

bool dial_mode_set(dial_mode_t m)
{
  uint8_t prior = (uint8_t)dial_mode_get();                   // capture for rollback
  // Verified-write-with-rollback decision logic lives in dial_logic.c
  // (dial_mode_set_logic — host-tested; see test/test_dial_config.c).
  dial_mode_set_result_t res = dial_mode_set_logic(prior, (uint8_t)m, &s_mode_nvm_ops);
  switch (res) {
    case DIAL_MODE_SET_OK:
      g_dial_mode_set_ok++; g_dial_mode = (uint8_t)m; s_mode_cache = m; return true;
    case DIAL_MODE_SET_ROLLED_BACK:
      g_dial_mode_set_fail++; g_dial_mode = prior; return false;      // rolled back, durable state known
    case DIAL_MODE_SET_WRITE_FAILED:
    case DIAL_MODE_SET_INDETERMINATE:
    default:
      g_dial_mode_set_fail++; return false;    // persistent-indeterminate (caller aborts with error LED, no reset)
  }
}

volatile uint8_t  g_dm_apply_mode;     // mode seen by apply_identity
volatile uint32_t g_dm_apply_status;   // last emberAfWriteAttribute status (0 = success)

void dial_mode_init_cache(void)
{
  s_mode_cache = dial_mode_get();
}

dial_mode_t dial_mode_cached(void)
{
  return s_mode_cache;
}

uint16_t dial_scene_group_get(void)
{
  uint32_t type; size_t len; uint16_t v = 0x0000;
  Ecode_t e = nvm3_getObjectInfo(nvm3_defaultHandle, DIAL_SCENE_GROUP_NVM3_KEY, &type, &len);
  if (e == ECODE_NVM3_OK && type == NVM3_OBJECTTYPE_DATA && len == 2) {
    if (nvm3_readData(nvm3_defaultHandle, DIAL_SCENE_GROUP_NVM3_KEY, &v, 2) != ECODE_NVM3_OK) v = 0x0000;
  }
  g_scene_group = v;
  return v;
}

static void write_char_string(uint16_t attrId, const char *s)
{
  uint8_t buf[33]; size_t n = strlen(s); if (n > 32) n = 32;
  buf[0] = (uint8_t)n; memcpy(&buf[1], s, n);               // length-prefixed ZCL char string
  g_dm_apply_status = (uint32_t)emberAfWriteAttribute(1, ZCL_BASIC_CLUSTER_ID, attrId,
                              CLUSTER_MASK_SERVER, buf, ZCL_CHAR_STRING_ATTRIBUTE_TYPE);
}

void dial_mode_apply_identity(void)
{
  dial_mode_t m = dial_mode_get();
  g_dm_apply_mode = (uint8_t)m;
  if (m == DIAL_MODE_CUSTOM) {                               // emulate is the GENERATED_DEFAULTS
    write_char_string(ZCL_MODEL_IDENTIFIER_ATTRIBUTE_ID,  "SYMFONISK Dial Custom");
    write_char_string(ZCL_MANUFACTURER_NAME_ATTRIBUTE_ID, "NavistAuLabs");
  }
}

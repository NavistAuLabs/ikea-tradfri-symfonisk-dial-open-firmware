/***************************************************************************//**
 * @file app.c
 * @brief Commissioning state machine, mode-switch flow, and framework callbacks
 *        for the SYMFONISK dial firmware.
 *
 * Commissioning states: IDLE -> STEERING (unjoined 4-press), or
 * IDLE -> LEAVE_PENDING -> STEERING (joined 4-press). NETWORK_UP/DOWN
 * events drive LED state; leave-timeout bounds LEAVE_PENDING.
 *
 * Mode-switch: PB12+PB13 4 s combo -> dial_mode_toggle_request() ->
 * persist NVM3 flag -> LED confirm (rapid 2s + solid 1s) -> NVIC_SystemReset
 * via timed event. g_mode_switch_pending locks all input + ZCL output
 * during the confirm window.
 *******************************************************************************
 * # License
 * <b>Copyright 2021 Silicon Laboratories Inc. www.silabs.com</b>
 *******************************************************************************
 *
 * The licensor of this software is Silicon Laboratories Inc. Your use of this
 * software is governed by the terms of Silicon Labs Master Software License
 * Agreement (MSLA) available at
 * www.silabs.com/about-us/legal/master-software-license-agreement. This
 * software is distributed to you in Source Code format and is governed by the
 * sections of the MSLA applicable to Source Code.
 *
 ******************************************************************************/

#include "app/framework/include/af.h"
#include "network-steering.h"
#include "zll-commissioning.h"
#include "find-and-bind-initiator.h"
#include "pcnt_encoder.h"
#include "button.h"
#include "led.h"
#include "battery.h"
#include "dial_mode.h"
#include "dial_config.h"
#include "dial_action.h"
#include "em_device.h"                 // NVIC_SystemReset

#define FINDING_AND_BINDING_DELAY_MS 3000
#define SWITCH_ENDPOINT              1
#define LEAVE_TIMEOUT_MS             5000u   // bound on LEAVE_PENDING waiting for NETWORK_DOWN
#define MODE_SWITCH_CONFIRM_MS        800u   // solid-LED hold after commit before the reboot

// --- Join-path instrumentation (halt-read over SWD; addresses in dial.map) ---
// g_steer_total_beacons distinguishes "dial hears coordinator" (>0) from "hears
// nothing" (==0) — the key RF vs association/key failure discriminant.
volatile uint32_t g_steer_start_count;     // steer started (commission or re-steer)
volatile uint8_t  g_steer_start_status;    // last emberAfPluginNetworkSteeringStart() return
volatile uint32_t g_steer_complete_count;  // steering-complete callback fired
volatile uint8_t  g_steer_complete_status; // its status arg (0x00 = SUCCESS)
volatile uint8_t  g_steer_total_beacons;   // beacons heard during steering
volatile uint8_t  g_steer_join_attempts;   // join attempts made
volatile uint8_t  g_steer_final_state;     // steering state-machine final state
volatile uint32_t g_stack_status_count;    // emberAfStackStatusCallback fired
volatile uint8_t  g_stack_status_last;     // last stack status
volatile uint32_t g_leave_count;           // leave initiated (joined 4-press)

// --- P-LP sleep-decision instrumentation (halt-read over SWD) ---
// The zigbee sleep framework calls OkToSleepCallback ONLY on the branch where it
// has decided deep sleep is permitted (sleep_allowed && duration >= min, then it
// removes its EM1 requirement). So a GROWING g_sleep_ok_calls with a large
// g_sleep_ok_max_ms proves the device reaches the EM2-allowed state between polls
// — i.e. any residual EM1 seen over SWD is the attached-debugger artifact (a
// debugger blocks EM2 on EFR32-S1). If g_sleep_ok_calls stays 0, sleep is never
// permitted (emberOkToNap false) = a real blocker to chase. Returns true = default.
volatile uint32_t g_sleep_ok_calls;
volatile uint32_t g_sleep_ok_last_ms;
volatile uint32_t g_sleep_ok_max_ms;
bool emberAfPluginIdleSleepOkToSleepCallback(uint32_t durationMs)
{
  g_sleep_ok_calls++;
  g_sleep_ok_last_ms = durationMs;
  if (durationMs > g_sleep_ok_max_ms) { g_sleep_ok_max_ms = durationMs; }
  return true;
}

// Separates the two reasons sleep_allowed can be false (sleep.c:205):
//   g_cur_sleep_ctrl == EMBER_AF_STAY_AWAKE (3) => an active event forces awake
//     (a REAL, fixable bug; NOT debugger-confounded — app-framework state).
//   g_cur_sleep_ctrl == OK_TO_SLEEP(0) but g_ok_to_nap == 0 => emberOkToNap() false
//     (closed-source MAC state; likely the attached-debugger artifact).
// Sampled every super-loop pass via dial_lp_diag() from app_process_action.
volatile uint8_t  g_cur_sleep_ctrl;
volatile uint8_t  g_ok_to_nap;
volatile uint32_t g_nap_true_cnt;   // super-loop passes seeing emberOkToNap()==true
volatile uint32_t g_nap_false_cnt;  // ... ==false. Ratio tells us if nap is the blocker.
volatile uint32_t g_next_evt_min_ms; // min emberMsToNextStackEvent() seen (init below)
volatile uint8_t  g_lp_net_state;    // live emberAfNetworkState()
void dial_lp_diag(void)
{
  g_cur_sleep_ctrl = (uint8_t)emberAfGetCurrentSleepControlCallback();
  bool nap = emberOkToNap();
  g_ok_to_nap = (uint8_t)nap;
  if (nap) { g_nap_true_cnt++; } else { g_nap_false_cnt++; }
  uint32_t n = emberMsToNextStackEvent();
  if (g_next_evt_min_ms == 0u || n < g_next_evt_min_ms) { g_next_evt_min_ms = n; }
  // The likely real blocker: STAY_AWAKE_WHEN_NOT_JOINED keeps the device awake
  // whenever netstate != EMBER_JOINED_NETWORK(2). 3 = JOINED_NO_PARENT (sleepy lost
  // parent) => stays awake. Sample it live.
  g_lp_net_state = (uint8_t)emberAfNetworkState();
}

// --- Commissioning state machine ---
typedef enum {
  COMMISSION_IDLE,
  COMMISSION_STEERING,
  COMMISSION_LEAVE_PENDING,
  COMMISSION_FIND_BIND
} commission_state_t;

static commission_state_t s_cstate = COMMISSION_IDLE;
volatile uint8_t g_cstate;                 // halt-read

// True while actively commissioning or TC key update pending — gates mode-switch
// and prevents re-entrant leave/steer.
bool commission_busy(void)
{
  return s_cstate != COMMISSION_IDLE
      || (emberAfCurrentAppTasks() & EMBER_AF_WAITING_FOR_TC_KEY_UPDATE);
}

static void set_cstate(commission_state_t s)
{
  s_cstate = s;
  g_cstate = (uint8_t)s;
}

// --- Mode-switch pending lock ---
// Set true when mode-switch LED confirm is playing; suppresses all input (button.c)
// and ZCL output (dial_action.c) until the scheduled NVIC_SystemReset fires.
volatile bool g_mode_switch_pending;

// --- Events ---
static sl_zigbee_event_t finding_and_binding_event;
static sl_zigbee_event_t leave_timeout_event;
static sl_zigbee_event_t mode_reset_event;
static sl_zigbee_event_t identity_event;

// --- Event handlers ---

// Apply the persisted mode's Basic identity AFTER init (deferred): if done inside
// emberAfMainInitCallback the framework loads the generated attribute defaults
// afterwards and clobbers the custom strings back to emulate.
static void identity_event_handler(sl_zigbee_event_t *event)
{
  (void)event;
  dial_mode_apply_identity();
  // Same clobber-trap deferral as dial_mode_apply_identity() above: the
  // framework's generated attribute defaults load AFTER MainInit, so the
  // feel-curve cache -> attribute-store sync has to happen here too (see
  // dial_config.c file header for the full sequencing).
  dial_config_sync_attributes();
}

static void finding_and_binding_event_handler(sl_zigbee_event_t *event)
{
  EmberStatus status = emberAfPluginFindAndBindInitiatorStart(SWITCH_ENDPOINT);
  (void)status;
  sl_zigbee_app_debug_println("Find and bind initiator %s: 0x%02X", "start", status);
}

// Bounds LEAVE_PENDING: if NETWORK_DOWN doesn't arrive in LEAVE_TIMEOUT_MS,
// go back to IDLE with an error LED so the dial doesn't hang off-network silently.
static void leave_timeout_handler(sl_zigbee_event_t *e)
{
  (void)e;
  if (s_cstate == COMMISSION_LEAVE_PENDING) {
    set_cstate(COMMISSION_IDLE);
    led_oneshot(LED_ST_ERROR);
    led_set_state(LED_ST_UNJOINED);
  }
}

// Fires after the LED confirm window completes; resets into the new identity.
static void mode_reset_handler(sl_zigbee_event_t *e)
{
  (void)e;
  NVIC_SystemReset();
}

// --- Mode-switch flow ---

// Called by button.c when PB12+PB13 4 s combo fires. Persists the toggled mode,
// plays the LED confirm, and schedules a clean reboot.
void dial_mode_toggle_request(void)
{
  if (commission_busy() || g_mode_switch_pending) return;
  dial_mode_t next = (dial_mode_get() == DIAL_MODE_CUSTOM) ? DIAL_MODE_EMULATE : DIAL_MODE_CUSTOM;
  if (!dial_mode_set(next)) { led_oneshot(LED_ST_ERROR); return; }  // write+readback verified
  g_mode_switch_pending = true;                    // lock all input + ZCL output
  // LED is already solid (button.c pushed led_combo(3) at the commit point).
  sl_zigbee_event_set_delay_ms(&mode_reset_event, MODE_SWITCH_CONFIRM_MS);
}

// --- Commissioning ---

// Called by button.c on >=4 rapid PB12 presses. Unjoined -> steer; joined ->
// async leave, then re-steer from the NETWORK_DOWN callback (single-flight).
void dial_start_commissioning(void)
{
  if (commission_busy()) return;                            // single-flight
  EmberNetworkStatus ns = emberAfNetworkState();
  bool joined = (ns == EMBER_JOINED_NETWORK || ns == EMBER_JOINED_NETWORK_NO_PARENT);
  if (joined) {
    g_leave_count++;
    set_cstate(COMMISSION_LEAVE_PENDING);
    if (emberLeaveNetwork() != EMBER_SUCCESS) {
      set_cstate(COMMISSION_IDLE);
      led_oneshot(LED_ST_ERROR);
      return;
    }
    sl_zigbee_event_set_delay_ms(&leave_timeout_event, LEAVE_TIMEOUT_MS);
    led_oneshot(LED_ST_LEAVE);
  } else {
    EmberStatus ss = (EmberStatus)emberAfPluginNetworkSteeringStart();
    g_steer_start_status = (uint8_t)ss;
    g_steer_start_count++;
    if (ss == EMBER_SUCCESS) {
      set_cstate(COMMISSION_STEERING);
      led_set_state(LED_ST_PAIRING);
    } else {
      led_oneshot(LED_ST_ERROR);
    }
  }
}

//----------------------
// Implemented Callbacks

void emberAfMainInitCallback(void)
{
  sl_zigbee_event_init(&finding_and_binding_event, finding_and_binding_event_handler);
  sl_zigbee_event_init(&leave_timeout_event, leave_timeout_handler);
  sl_zigbee_event_init(&mode_reset_event, mode_reset_handler);
  sl_zigbee_event_init(&identity_event, identity_event_handler);
  // Injector cold-wake event (dial_custom.c): deadline expiry must wake the
  // chip EXTI-equivalently or "cold" injections wait for the next long-poll.
  {
    extern sl_zigbee_event_t g_inj_wake_event;
    extern void dial_custom_inj_wake_handler(sl_zigbee_event_t *e);
    sl_zigbee_event_init(&g_inj_wake_event, dial_custom_inj_wake_handler);
  }

  // Back-panel status LED (PB15).
  led_init();
  // CR2032 supply (AVDD) measurement -> genPowerCfg battery attributes.
  battery_init();
  // Bring up the PA0/PA1 quadrature encoder (PCNT0, hardware decode).
  pcnt_encoder_init();
  // Cache the persisted mode into RAM before button_init() starts the 15 ms tick;
  // the tick's action layer reads dial_mode_cached() — no per-tick NVM3 read.
  dial_mode_init_cache();
  // Cache the persisted feel-curve config into RAM (NVM3 -> RAM only, no ZCL
  // attribute-store writes yet — see dial_config.c file header). Must run
  // before dial_action_init() below: the coalescers read dial_config() from
  // tick zero.
  dial_config_init();
  // Init the action layer's level coalescer before the tick can query dial_action_busy()
  // (a zeroed dial_coal_t would otherwise read as busy forever). No ordering constraint
  // vs dial_mode_init_cache() above, only "before button_init()" below.
  dial_action_init();
  // Bring up PB13 + PB12 edge interrupts + 15 ms gesture tick.
  button_init();

  // Apply the persisted mode's reported identity AFTER init completes (deferred so
  // the framework's generated attribute defaults don't clobber the custom strings).
  sl_zigbee_event_set_delay_ms(&identity_event, 250);

  // NOTE: no auto-join on boot. The dial boots IDLE (radio off) and only steers
  // on the explicit PB12 >=4-press gesture. Rationale: auto-steer-on-boot brought
  // the radio up by itself, which (a) made SWD halt/flash fail while the radio was
  // active and (b) caused confused rejoins. Booting idle keeps the radio quiet so
  // the dial stays reliably flashable.
}

/** @brief Stack Status
 *
 * This function is called by the application framework from the stack status
 * handler.  This callbacks provides applications an opportunity to be notified
 * of changes to the stack status and take appropriate action. The framework
 * will always process the stack status after the callback returns.
 */
void emberAfStackStatusCallback(EmberStatus status)
{
  g_stack_status_count++;
  g_stack_status_last = (uint8_t)status;

  if (status == EMBER_NETWORK_DOWN) {
    led_set_state(LED_ST_UNJOINED);
    if (s_cstate == COMMISSION_LEAVE_PENDING) {             // leave complete -> re-steer
      sl_zigbee_event_set_inactive(&leave_timeout_event);
      EmberStatus ss = (EmberStatus)emberAfPluginNetworkSteeringStart();
      g_steer_start_status = (uint8_t)ss;
      g_steer_start_count++;
      if (ss == EMBER_SUCCESS) {
        set_cstate(COMMISSION_STEERING);
        led_set_state(LED_ST_PAIRING);
      } else {
        set_cstate(COMMISSION_IDLE);
        led_oneshot(LED_ST_ERROR);
      }
    } else {
      set_cstate(COMMISSION_IDLE);
    }
  } else if (status == EMBER_NETWORK_UP) {
    led_oneshot(LED_ST_JUST_JOINED);
    led_set_state(LED_ST_JOINED_IDLE);
    set_cstate(COMMISSION_IDLE);
  }
}

/** @brief Complete network steering.
 *
 * This callback is fired when the Network Steering plugin is complete.
 *
 * @param status On success this will be set to EMBER_SUCCESS to indicate a
 * network was joined successfully. On failure this will be the status code of
 * the last join or scan attempt.
 *
 * @param totalBeacons The total number of 802.15.4 beacons that were heard,
 * including beacons from different devices with the same PAN ID.
 *
 * @param joinAttempts The number of join attempts that were made to get onto
 * an open Zigbee network.
 *
 * @param finalState The finishing state of the network steering process. From
 * this, one is able to tell on which channel mask and with which key the
 * process was complete.
 */
void emberAfPluginNetworkSteeringCompleteCallback(EmberStatus status,
                                                  uint8_t totalBeacons,
                                                  uint8_t joinAttempts,
                                                  uint8_t finalState)
{
  sl_zigbee_app_debug_println("%s network %s: 0x%02X", "Join", "complete", status);

  g_steer_complete_count++;
  g_steer_complete_status = (uint8_t)status;
  g_steer_total_beacons   = totalBeacons;
  g_steer_join_attempts   = joinAttempts;
  g_steer_final_state     = finalState;

  if (status != EMBER_SUCCESS) {
    // Success path: NETWORK_UP handles state + LED. Failure: back to idle.
    set_cstate(COMMISSION_IDLE);
    led_set_state(LED_ST_UNJOINED);
  } else {
    // Optionally kick find-and-bind (non-blocking; not a commissioning gate).
    sl_zigbee_event_set_delay_ms(&finding_and_binding_event, FINDING_AND_BINDING_DELAY_MS);
  }
}

/** @brief Touch Link Complete
 *
 * This function is called by the ZLL Commissioning Common plugin when touch linking
 * completes.
 *
 * @param networkInfo The ZigBee and ZLL-specific information about the network
 * and target. Ver.: always
 * @param deviceInformationRecordCount The number of sub-device information
 * records for the target. Ver.: always
 * @param deviceInformationRecordList The list of sub-device information
 * records for the target. Ver.: always
 */
void emberAfPluginZllCommissioningCommonTouchLinkCompleteCallback(const EmberZllNetwork *networkInfo,
                                                                  uint8_t deviceInformationRecordCount,
                                                                  const EmberZllDeviceInfoRecord *deviceInformationRecordList)
{
  sl_zigbee_app_debug_println("%s network %s: 0x%02X",
                              "Touchlink",
                              "complete",
                              EMBER_SUCCESS);

  sl_zigbee_event_set_delay_ms(&finding_and_binding_event, FINDING_AND_BINDING_DELAY_MS);
}

/** @brief Touch Link Failed
 *
 * This function is called by the ZLL Commissioning Client plugin if touch linking
 * fails.
 *
 * @param status The reason the touch link failed. Ver.: always
 */
void emberAfPluginZllCommissioningClientTouchLinkFailedCallback(EmberAfZllCommissioningStatus status)
{
  sl_zigbee_app_debug_println("%s network %s: 0x%02X",
                              "Touchlink",
                              "complete",
                              EMBER_ERR_FATAL);
}

/** @brief Find and Bind Complete
 *
 * This callback is fired by the initiator when the Find and Bind process is
 * complete.
 *
 * @param status Status code describing the completion of the find and bind
 * process Ver.: always
 */
void emberAfPluginFindAndBindInitiatorCompleteCallback(EmberStatus status)
{
  sl_zigbee_app_debug_println("Find and bind initiator %s: 0x%02X", "complete", status);
}

#ifndef SL_CATALOG_ZIGBEE_EZSP_PRESENT
/** @brief
 *
 * Application framework equivalent of ::emberRadioNeedsCalibratingHandler
 */
void emberAfRadioNeedsCalibratingCallback(void)
{
  sl_mac_calibrate_current_channel();
}
#endif //SL_CATALOG_ZIGBEE_EZSP_PRESENT

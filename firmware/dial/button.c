/***************************************************************************//**
 * @file button.c
 * @brief PB13 push-button: edge interrupt + click/double/hold gesture machine.
 *        PB12 back button: ISR press-count + debounce -> >=4-press commission.
 *        PB12+PB13 combo: 4 s hold -> mode toggle.
 *
 * ISR is PURE — only updates `button_held`, `button_pair_held`, and raw edge
 * counters. The Zigbee event framework must NOT be called from a raw GPIO ISR
 * (causes a fault/reset). All gesture and combo logic runs in the 15 ms tick
 * (main-loop, non-ISR context).
 *
 * PB12 detection uses ISR press-count consumption (not sampled level) to catch
 * rapid presses that fall entirely between ticks. Each accepted press requires
 * >= PB12_DEBOUNCE_MS since the prior one to reject contact bounce.
 *
 * Boot-inhibit: the combo does not arm until both buttons are observed released
 * at least once after boot, so holding through a reset does not re-toggle.
 ******************************************************************************/
#include "button.h"
#include "pcnt_encoder.h"
#include "dial_action.h"
#include "led.h"

#include "app/framework/include/af.h"
#include "sl_sleeptimer.h"
#include "sl_power_manager.h"   // app_is_ok_to_sleep / app_sleep_on_isr_exit hooks
#include "em_device.h"
#include "em_cmu.h"
#include "em_gpio.h"
#include "gpiointerrupt.h"

// Defined in app.c.
extern void dial_start_commissioning(void);
extern bool commission_busy(void);
extern void dial_mode_toggle_request(void);
extern volatile bool g_mode_switch_pending;

#define BTN_PORT         gpioPortB
#define BTN_PIN          13          // PB13, active-low — dial-press button
#define PAIR_PORT        gpioPortB
#define PAIR_PIN         12          // PB12, active-low — back admin button
// Encoder pins (mirror pcnt_encoder.c) — used here only for wake-on-rotation EXTI.
#define ENC_PORT         gpioPortA
#define ENC_PIN_A        0           // PA0
#define ENC_PIN_B        1           // PA1

#define TICK_MS          15u         // ACTIVE gesture sampling period
#define IDLE_BACKSTOP_MS 500u        // IDLE cadence: nothing in progress. A GPIO/encoder edge wakes
                                     // the CPU and re-arms the fast tick PROMPTLY (see s_wake_pending
                                     // + button_service_wake + sl_power_manager_is_ok_to_sleep), so
                                     // this 500ms tick is only an insurance backstop: if a wake is
                                     // ever missed, input still recovers within 500ms instead of the
                                     // dial going dead. PCNT counts rotation in EM2 regardless.
#define T_HOLD_MS        500u        // press this long => HOLD
#define T_DOUBLE_MS      300u        // gap allowed between clicks in a burst
#define PAIR_GAP_MS      700u        // max gap between rapid PB12 presses
#define PAIR_CLICKS      4u          // >=4 rapid PB12 presses => pair / factory reset
#define PB12_DEBOUNCE_MS 40u         // min inter-press interval (contact bounce guard)
#define COMBO_DEAD_MS     1000u      // PB12+PB13 hold: front dead zone (no LED/action; noise filter)
#define COMBO_SLOW_END_MS 2500u      // slow-flash build-up runs DEAD..here
#define COMBO_COMMIT_MS   4000u      // PB12+PB13 held this long => commit mode toggle (solid)

volatile bool     button_held;
volatile bool     button_pair_held;
volatile uint32_t button_pair_press_count;
volatile uint32_t button_pair_release_count;
volatile uint32_t button_press_count;
volatile uint32_t button_release_count;
volatile uint32_t button_click_count;
volatile uint32_t button_double_count;
volatile uint32_t button_multi_count;
volatile uint32_t button_hold_count;
volatile uint32_t button_hold_release_count;
volatile uint32_t button_click_hold_count;
volatile uint32_t button_click_hold_release_count;
volatile uint16_t button_last_hold_ms;

volatile int32_t input_rotate_accum;
volatile int32_t input_turn_while_held_accum;

static volatile button_gesture_t s_last_gesture;

typedef enum { BG_IDLE, BG_PRESSED, BG_WAIT, BG_HELD } bg_state_t;
static bg_state_t s_state;
static bool       s_prev_level;
static uint32_t   s_t_down_ms;
static uint32_t   s_t_release_ms;
static uint8_t    s_click_burst;
static bool       s_was_click_hold;  // distinguishes CLICK_HOLD vs plain HOLD on release

// PB12 commission: ISR press-count delta consumption + debounce.
static uint32_t s_pair_seen;       // last consumed button_pair_press_count
static uint32_t s_pair_last_ms;    // time of last debounce-qualified press
static uint8_t  s_pair_burst;      // press count in current burst

// PB12+PB13 combo state.
static bool     s_combo_active;    // both held in a valid combo window
static uint32_t s_combo_start_ms;
static bool     s_boot_released;   // require both released once after boot
static bool     s_combo_latched;   // one-shot: re-arm only after full release
static uint8_t  s_combo_led_phase; // last led_combo() phase pushed (0/1/2/3)

static sl_zigbee_event_t button_tick_event;

// Set by any input ISR (button edge or encoder edge) to mean "input arrived while
// the tick was idle/slow — wake and service it now." Read by button_service_wake()
// (re-arms the fast tick) and sl_power_manager_is_ok_to_sleep() (vetoes re-sleep
// until serviced, closing the wake-vs-sleep race). Single word => atomic r/w.
static volatile bool s_wake_pending;

void button_wake_input(void) { s_wake_pending = true; }

static uint32_t now_ms(void)
{
  return sl_sleeptimer_tick_to_ms(sl_sleeptimer_get_tick_count());
}

// --- Pure GPIO ISR: no event-framework calls (those fault from a raw ISR) ---
static void btn_irq_cb(uint8_t pin)
{
  (void)pin;
  bool down = (GPIO_PinInGet(BTN_PORT, BTN_PIN) == 0); // active-low
  button_held = down;
  if (down) button_press_count++; else button_release_count++;
  s_wake_pending = true;
}

// PB12 (back admin button) — pure ISR: tracks state + counts both edges.
// Gesture logic + commissioning calls run in the tick (non-ISR context).
static void pair_irq_cb(uint8_t pin)
{
  (void)pin;
  bool down = (GPIO_PinInGet(PAIR_PORT, PAIR_PIN) == 0); // active-low
  button_pair_held = down;
  if (down) button_pair_press_count++; else button_pair_release_count++;
  s_wake_pending = true;
}

// PA0/PA1 encoder edges — pure ISR, wake-only. PCNT does the actual decode (and
// keeps counting in EM2 on LFACLK); this EXTI exists solely to wake the CPU on
// rotation so the tick re-arms and reads the accumulated delta. No PCNT access here.
static void enc_wake_cb(uint8_t pin)
{
  (void)pin;
  s_wake_pending = true;
}

// --- Gesture state machine: sampled in main-loop context every TICK_MS -------
static void button_tick_handler(sl_zigbee_event_t *event)
{
  // Lock out all input while mode switch is pending (reset fires in ~3 s).
  if (g_mode_switch_pending) {
    sl_zigbee_event_set_delay_ms(&button_tick_event, TICK_MS);
    return;
  }

  bool     level = button_held;          // true = pressed (dial-press, PB13)
  uint32_t now   = now_ms();

  // --- PB12+PB13 combo: hold-to-commit mode toggle with LED build-up ----------
  // 0..DEAD_MS: nothing happens (no LED, no action) so brief accidental presses /
  // noise are filtered. Then the build-up WHILE you hold: slow flash -> fast flash
  // -> (at COMMIT) solid = committed. Releasing before solid aborts (LED reverts,
  // no toggle). Boot-inhibit: require both released once after boot before arming.
  bool both_down = button_pair_held && button_held;
  if (!s_boot_released && !button_pair_held && !button_held) s_boot_released = true;
  if (both_down && s_boot_released && !commission_busy()) {
    if (!s_combo_active) {
      s_combo_active = true;
      s_combo_start_ms = now;
      s_combo_led_phase = 0;
      // Reset PB13 state on entry (unless a HOLD already fired — clears on release).
      if (s_state != BG_HELD) { s_state = BG_IDLE; s_click_burst = 0; }
    }
    s_pair_burst = 0;                          // cancel any in-progress PB12 burst
    uint32_t held = now - s_combo_start_ms;
    uint8_t want = (held >= COMBO_COMMIT_MS)   ? 3   // solid = commit
                 : (held >= COMBO_SLOW_END_MS) ? 2   // fast build-up
                 : (held >= COMBO_DEAD_MS)     ? 1   // slow build-up
                 : 0;                                // dead zone: no LED/action
    if (want != s_combo_led_phase) {
      s_combo_led_phase = want;
      led_combo(want);                         // 0 none -> 1 slow -> 2 fast -> 3 solid
      if (want == 3 && !s_combo_latched) {     // held through to commit
        s_combo_latched = true;
        dial_mode_toggle_request();            // persist + lock + schedule reset
      }
    }
  } else {
    if (s_combo_active && !s_combo_latched && s_combo_led_phase != 0) {  // released mid-build-up -> ABORT
      led_combo(0);                            // clear overlay -> revert to steady state
      s_combo_led_phase = 0;
    }
    s_combo_active = false;
    // Re-arm the latch only after both buttons fully release.
    if (!button_pair_held && !button_held) s_combo_latched = false;
  }

  // --- PB12 commission: consume ISR press deltas, debounce, fire >=4 on settle ---
  uint32_t pc = button_pair_press_count;
  if (pc != s_pair_seen) {
    if (now - s_pair_last_ms >= PB12_DEBOUNCE_MS) {             // debounce qualify
      s_pair_burst = (s_pair_burst && (now - s_pair_last_ms) <= PAIR_GAP_MS)
                     ? s_pair_burst + 1 : 1;
      s_pair_last_ms = now;
    }
    s_pair_seen = pc;                                            // always consume
  }
  if (s_pair_burst && (now - s_pair_last_ms) > PAIR_GAP_MS) {   // settled
    uint8_t n = s_pair_burst; s_pair_burst = 0;
    if (n >= PAIR_CLICKS && !s_combo_active) dial_start_commissioning();
  }

  // Encoder fusion: classify this tick's rotation as turn-while-held vs normal.
  int16_t d = pcnt_encoder_poll_delta();
  if (d != 0) {
    if (level) input_turn_while_held_accum += d;
    else       input_rotate_accum += d;
  }
  bool pressed_edge  = level && !s_prev_level;
  bool released_edge = !level && s_prev_level;
  s_prev_level = level;

  // --- PB13 gesture machine: gated during combo (PB13 is the combo partner) ---
  if (!s_combo_active) {
    switch (s_state) {
      case BG_IDLE:
        if (pressed_edge) {
          s_state = BG_PRESSED;
          s_t_down_ms = now;
        }
        break;

      case BG_PRESSED:
        if (released_edge) {                 // short press -> a click in the burst
          s_click_burst++;
          s_t_release_ms = now;
          s_state = BG_WAIT;
        } else if (level && (now - s_t_down_ms >= T_HOLD_MS)) {
          if (s_click_burst > 0) {
            button_click_hold_count++;
            s_last_gesture = BUTTON_GESTURE_CLICK_HOLD;
            s_was_click_hold = true;
          } else {
            button_hold_count++;
            s_last_gesture = BUTTON_GESTURE_HOLD;
            s_was_click_hold = false;
          }
          s_click_burst = 0;
          s_state = BG_HELD;
        }
        break;

      case BG_WAIT:
        if (pressed_edge) {                  // another press within the window
          s_state = BG_PRESSED;
          s_t_down_ms = now;
        } else if (now - s_t_release_ms >= T_DOUBLE_MS) {   // resolve the burst
          if (s_click_burst == 1) {
            button_click_count++;
            s_last_gesture = BUTTON_GESTURE_CLICK;
          } else if (s_click_burst == 2) {
            button_double_count++;
            s_last_gesture = BUTTON_GESTURE_DOUBLE;
          } else {
            button_multi_count++;
            s_last_gesture = BUTTON_GESTURE_MULTI;
          }
          s_click_burst = 0;
          s_state = BG_IDLE;
        }
        break;

      case BG_HELD:
        if (released_edge) {
          uint32_t held = now - s_t_down_ms;
          button_last_hold_ms = (held > 65535u) ? 65535u : (uint16_t)held;
          if (s_was_click_hold) {
            button_click_hold_release_count++;
            s_last_gesture = BUTTON_GESTURE_CLICK_HOLD_RELEASE;
          } else {
            button_hold_release_count++;
            s_last_gesture = BUTTON_GESTURE_HOLD_RELEASE;
          }
          s_state = BG_IDLE;
        }
        break;
    }
  }

  // Hand this tick's resolved input to the ZCL action layer: per-tick encoder
  // delta, live held state, and any gesture the state machine just resolved.
  button_gesture_t g = s_last_gesture;
  s_last_gesture = BUTTON_GESTURE_NONE;
  button_event_t ev = { .type = g, .duration_ms = 0 };
  if (g == BUTTON_GESTURE_HOLD_RELEASE || g == BUTTON_GESTURE_CLICK_HOLD_RELEASE) {
    ev.duration_ms = button_last_hold_ms;
  }
  dial_action_update(d, level, ev);

  // Tick cadence (P-LP): fast while anything is in progress, else the slow
  // insurance backstop (a GPIO/encoder edge wakes + re-arms the fast tick
  // promptly via button_service_wake; the backstop only matters if that is ever
  // missed). "Active" = a button down, a PB13 gesture / PB12 burst mid-resolution,
  // a combo, commissioning, or a rotation Move still settling.
  bool active = button_held || button_pair_held
             || s_state != BG_IDLE || s_click_burst != 0 || s_pair_burst != 0
             || s_combo_active || commission_busy() || dial_action_busy();
  sl_zigbee_event_set_delay_ms(&button_tick_event, active ? TICK_MS : IDLE_BACKSTOP_MS);
}

// Called from the main super-loop (app_process_action, non-ISR). If an input ISR
// fired while idle, re-arm the fast tick immediately so the gesture machine samples
// the still-pressed button before it can be released (the sample-based machine
// would otherwise miss a click that fell between slow ticks).
void button_service_wake(void)
{
  if (s_wake_pending) {
    s_wake_pending = false;
    sl_zigbee_event_set_active(&button_tick_event);
  }
}

// Power-manager app hooks (override the generated __WEAK stubs in
// autogen/sl_power_manager_handler.c, which the SDK calls inside the sleep
// critical section + on ISR exit). Together they close the ISR-sets-flag-vs-WFI
// race: while an input wake is pending-but-unserviced, veto sleep AND force a
// wake-to-main-loop after the ISR so button_service_wake runs instead of re-sleeping.
bool app_is_ok_to_sleep(void)
{
  return !s_wake_pending;
}

sl_power_manager_on_isr_exit_t app_sleep_on_isr_exit(void)
{
  return s_wake_pending ? SL_POWER_MANAGER_WAKEUP : SL_POWER_MANAGER_IGNORE;
}

button_gesture_t button_take_gesture(void)
{
  button_gesture_t g = s_last_gesture;
  s_last_gesture = BUTTON_GESTURE_NONE;
  return g;
}

void button_init(void)
{
  CMU_ClockEnable(cmuClock_GPIO, true);

  // Input with internal pull-up + glitch filter (matches stock PB13/PB12).
  GPIO_PinModeSet(BTN_PORT, BTN_PIN, gpioModeInputPullFilter, 1);
  GPIO_PinModeSet(PAIR_PORT, PAIR_PIN, gpioModeInputPullFilter, 1);

  GPIOINT_Init();
  GPIOINT_CallbackRegister(BTN_PIN, btn_irq_cb);
  GPIO_ExtIntConfig(BTN_PORT, BTN_PIN, BTN_PIN, true, true, true); // both edges
  GPIOINT_CallbackRegister(PAIR_PIN, pair_irq_cb);
  GPIO_ExtIntConfig(PAIR_PORT, PAIR_PIN, PAIR_PIN, true, true, true);

  // Encoder PA0/PA1 wake-only EXTI (lines 0/1; distinct from PB12/PB13 lines
  // 12/13). The pins are already inputs routed to PCNT (pcnt_encoder_init ran
  // first); this taps the same pins purely to wake the CPU on rotation so the
  // idle tick re-arms. EXTI int-number must equal the pin number on Series-1.
  GPIOINT_CallbackRegister(ENC_PIN_A, enc_wake_cb);
  GPIO_ExtIntConfig(ENC_PORT, ENC_PIN_A, ENC_PIN_A, true, true, true);
  GPIOINT_CallbackRegister(ENC_PIN_B, enc_wake_cb);
  GPIO_ExtIntConfig(ENC_PORT, ENC_PIN_B, ENC_PIN_B, true, true, true);

  button_held = (GPIO_PinInGet(BTN_PORT, BTN_PIN) == 0);
  button_pair_held = (GPIO_PinInGet(PAIR_PORT, PAIR_PIN) == 0);

  // Gesture machine state + start the periodic tick (non-ISR context).
  s_state = BG_IDLE;
  s_prev_level = button_held;
  s_click_burst = 0;
  s_last_gesture = BUTTON_GESTURE_NONE;
  sl_zigbee_event_init(&button_tick_event, button_tick_handler);
  sl_zigbee_event_set_delay_ms(&button_tick_event, TICK_MS);
}

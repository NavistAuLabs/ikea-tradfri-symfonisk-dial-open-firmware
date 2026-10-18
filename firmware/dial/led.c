/***************************************************************************//**
 * @file led.c
 * @brief Back-panel status LED on PB15 (active-low push-pull).
 *
 * Single LED owner with priority-resolved pattern engine. Callers set a
 * steady state (off/heartbeat/blink) or fire a one-shot (just-joined/leave/
 * error/mode-switch). The tick picks the highest-priority active pattern and
 * drives PB15. One-shots complete and return to the resolved steady state.
 ******************************************************************************/
#include "led.h"
#include "app/framework/include/af.h"
#include "em_cmu.h"
#include "em_gpio.h"

#define LED_PORT       gpioPortB
#define LED_PIN        15
#define HEARTBEAT_MS   3000u
#define BLINK_MS        500u
#define RAPID_MS        100u
#define JUST_JOINED_MS 2000u
// Mode-combo hold overlay flash half-periods (durations are owned by the input
// layer, which drives led_combo() by hold elapsed; here we only set the rates).
#define COMBO_SLOW_HALF 250u    // slow build-up flash (~2 Hz)
#define COMBO_FAST_HALF  75u    // fast build-up flash (~6-7 Hz)

static led_state_t s_steady = LED_ST_JOINED_IDLE;
static led_state_t s_oneshot = LED_ST_JOINED_IDLE;  // active overlay or JOINED_IDLE=none
static uint8_t  s_phase;
static uint32_t s_oneshot_until;
static sl_zigbee_event_t led_event;

static uint32_t now_ms(void)
{
  return sl_sleeptimer_tick_to_ms(sl_sleeptimer_get_tick_count());
}

// Active-low: drive LOW to light the LED.
static void drive(bool on)
{
  if (on) GPIO_PinOutClear(LED_PORT, LED_PIN);
  else    GPIO_PinOutSet(LED_PORT, LED_PIN);
}

static void led_tick(sl_zigbee_event_t *e)
{
  (void)e;
  uint32_t now = now_ms();
  uint32_t next = 100;
  led_state_t st = (s_oneshot != LED_ST_JOINED_IDLE) ? s_oneshot : s_steady;

  switch (st) {
    // Mode-combo hold overlay: the input layer selects the phase live; these do
    // NOT self-clear (no s_oneshot_until) — led_combo(0) clears on release/abort.
    case LED_ST_COMBO_SLOW:
      s_phase=!s_phase; drive(s_phase); next=COMBO_SLOW_HALF;
      break;
    case LED_ST_COMBO_FAST:
      s_phase=!s_phase; drive(s_phase); next=COMBO_FAST_HALF;
      break;
    case LED_ST_COMBO_SOLID:
      drive(true); next=200;
      break;
    case LED_ST_JUST_JOINED:
      drive(true);
      if (now >= s_oneshot_until) s_oneshot = LED_ST_JOINED_IDLE;
      next = 100;
      break;
    case LED_ST_LEAVE:
    case LED_ST_ERROR:
      s_phase=!s_phase; drive(s_phase); next=RAPID_MS;
      if (now >= s_oneshot_until) { drive(false); s_oneshot = LED_ST_JOINED_IDLE; }
      break;
    case LED_ST_PAIRING:
      s_phase=!s_phase; drive(s_phase); next=BLINK_MS;
      break;
    case LED_ST_UNJOINED:
      // Heartbeat: brief blip every ~3 s.
      if (s_phase) { drive(false); s_phase=0; next=HEARTBEAT_MS; }
      else         { drive(true);  s_phase=1; next=60; }
      break;
    case LED_ST_JOINED_IDLE:
    default:
      // Idle (P-LP): LED off and STOP the event — no periodic heartbeat wake.
      // Any state change (led_set_state/oneshot/combo) calls set_active and
      // restarts the tick, so stopping here is safe and loses no transitions.
      drive(false);
      return;
  }
  sl_zigbee_event_set_delay_ms(&led_event, next);
}

void led_set_state(led_state_t s)
{
  s_steady = s;
  sl_zigbee_event_set_active(&led_event);
}

void led_oneshot(led_state_t s)
{
  s_oneshot = s; s_phase = 0;
  uint32_t now = now_ms();
  if (s == LED_ST_JUST_JOINED) s_oneshot_until = now + JUST_JOINED_MS;
  else                         s_oneshot_until = now + 500;  // leave/error ~5 fast flashes
  sl_zigbee_event_set_active(&led_event);
}

// Live mode-combo overlay (non-self-clearing); driven by the input layer.
void led_combo(uint8_t phase)
{
  switch (phase) {
    case 1:  s_oneshot = LED_ST_COMBO_SLOW;  s_phase = 0; break;
    case 2:  s_oneshot = LED_ST_COMBO_FAST;  s_phase = 0; break;
    case 3:  s_oneshot = LED_ST_COMBO_SOLID;             break;
    default: s_oneshot = LED_ST_JOINED_IDLE;            break;  // 0 = clear -> steady
  }
  sl_zigbee_event_set_active(&led_event);
}

void led_init(void)
{
  CMU_ClockEnable(cmuClock_GPIO, true);
  GPIO_PinModeSet(LED_PORT, LED_PIN, gpioModePushPull, 1); // start high = off
  sl_zigbee_event_init(&led_event, led_tick);
  led_set_state(LED_ST_JOINED_IDLE);
}

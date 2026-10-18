/***************************************************************************//**
 * @file battery.c
 * @brief Measure AVDD (the CR2032 supply) on ADC0 -> genPowerCfg attributes.
 *
 * ADC0 single conversion, posSel=AVDD, 5V internal reference (no divider), so
 * mV = sample * 5000 / 4095. The supply is sampled when idle (every BATT_SAMPLE_MS,
 * not during a radio TX), oversampled to cut noise, then mapped through a CR2032
 * discharge curve to the Power Configuration battery voltage (0x20) + percentage-
 * remaining (0x21) attributes that z2m reports.
 *
 * P-LP: the ADC clock is gated except during a measurement (don't leave ADC0
 * clocked at idle). The conversion wait is bounded so a stuck ADC can't hang the
 * main loop.
 *
 * NOTE: on the bench the dial is powered at ~3.3 V (battery out), so this reads
 * ~3300 mV => 100%. The CR2032 curve breakpoints below + the (4 h) cadence are
 * a sensible default; tune them against a real dial for masquerade parity.
 ******************************************************************************/
#include "battery.h"

#include "dial_logic.h"
#include "app/framework/include/af.h"
#include "em_cmu.h"
#include "em_adc.h"

#define DIAL_ENDPOINT     1
#define CLK_ADC_FREQ      1000000u
#define BATT_SAMPLE_MS    (4u * 60u * 60u * 1000u)  // 4 h — a coin-cell remote's voltage
                                       // barely moves; sampling every few hours is plenty and
                                       // avoids needless wakes/reports. (Restored after an
                                       // accidental revert to 10min — e52182c.)
#define VREF_MV           5000u
#define ADC_FULLSCALE     4095u
#define ADC_OVERSAMPLE    8u           // average N single conversions (noise)
#define ADC_WAIT_GUARD    100000u      // bounded busy-wait (never hang the loop)

volatile uint32_t g_batt_mv;
volatile uint8_t  g_batt_pct;

static sl_zigbee_event_t battery_event;

// CR2032 discharge curve: voltage (mV) -> % remaining. A coin cell holds
// ~2.9-3.0 V for most of its life then knees down around ~2.7 V to a steep tail,
// so a linear 2.0-3.0 V map badly over-reports mid-life. Breakpoints approximate
// the CR2032 datasheet discharge shape under a Zigbee remote's pulsed load;
// monotonic descending in mV, linear-interpolated between points. Tunable.
// LUT + lookup live in dial_logic.c (dial_battery_cr2032_pct — host-tested;
// see test/test_dial_config.c) so the curve breakpoints are machine-verified.

static uint32_t read_avdd_mv(void)
{
  // Clock the ADC only for the measurement, then gate it back off (P-LP).
  CMU_ClockEnable(cmuClock_ADC0, true);

  ADC_Init_TypeDef init = ADC_INIT_DEFAULT;
  init.prescale = ADC_PrescaleCalc(CLK_ADC_FREQ, 0);
  init.timebase = ADC_TimebaseCalc(0);

  ADC_InitSingle_TypeDef single = ADC_INITSINGLE_DEFAULT;
  single.acqTime   = adcAcqTime4;
  single.reference = adcRef5V;        // 5V full scale (covers AVDD)
  single.posSel    = adcPosSelAVDD;   // measure the supply rail

  ADC_Init(ADC0, &init);
  ADC_InitSingle(ADC0, &single);

  uint32_t acc = 0;
  for (uint8_t i = 0; i < ADC_OVERSAMPLE; i++) {
    ADC_Start(ADC0, adcStartSingle);
    uint32_t guard = 0;
    while (!(ADC0->STATUS & ADC_STATUS_SINGLEDV)) {
      if (++guard > ADC_WAIT_GUARD) { break; }   // bounded: don't hang
    }
    acc += ADC_DataSingleGet(ADC0);
  }

  ADC_Reset(ADC0);                          // back to power-down state, then
  CMU_ClockEnable(cmuClock_ADC0, false);    // gate the clock until the next read

  uint32_t sample = acc / ADC_OVERSAMPLE;
  return (sample * VREF_MV + (ADC_FULLSCALE / 2)) / ADC_FULLSCALE;
}

uint32_t battery_read_avdd_mv(void)
{
  return read_avdd_mv();
}

static void battery_event_handler(sl_zigbee_event_t *event)
{
  (void)event;
  uint32_t mv = read_avdd_mv();
  g_batt_mv = mv;

  uint8_t pct = dial_battery_cr2032_pct(mv);
  g_batt_pct = pct;

  uint8_t pct_remaining = (uint8_t)(pct * 2);          // ZCL 0..200 (half-percent)
  uint8_t voltage_dv    = (uint8_t)((mv + 50) / 100);  // ZCL 100mV units

  emberAfWriteServerAttribute(DIAL_ENDPOINT, ZCL_POWER_CONFIG_CLUSTER_ID,
                              ZCL_BATTERY_VOLTAGE_ATTRIBUTE_ID,
                              &voltage_dv, ZCL_INT8U_ATTRIBUTE_TYPE);
  emberAfWriteServerAttribute(DIAL_ENDPOINT, ZCL_POWER_CONFIG_CLUSTER_ID,
                              ZCL_BATTERY_PERCENTAGE_REMAINING_ATTRIBUTE_ID,
                              &pct_remaining, ZCL_INT8U_ATTRIBUTE_TYPE);

  sl_zigbee_event_set_delay_ms(&battery_event, BATT_SAMPLE_MS);
}

void battery_init(void)
{
  sl_zigbee_event_init(&battery_event, battery_event_handler);
  sl_zigbee_event_set_active(&battery_event);   // first read promptly
}

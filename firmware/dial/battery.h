/***************************************************************************//**
 * @file battery.h
 * @brief CR2032 battery measurement for the SYMFONISK dial.
 *
 * The coin cell is the chip supply, so we measure AVDD via ADC0 and map it to
 * the genPowerCfg battery attributes (voltage 0x20, percentage 0x21) that z2m
 * reads. Replaces the static 100% default.
 ******************************************************************************/
#ifndef BATTERY_H
#define BATTERY_H

#include <stdint.h>

/** Configure ADC0 + start periodic battery sampling. Call once at init. */
void battery_init(void);

/** Last measured supply (mV) and percentage — exposed for bring-up validation. */
extern volatile uint32_t g_batt_mv;
extern volatile uint8_t  g_batt_pct;

/** One-shot AVDD read (mV) — storage forensics samples the shared VDD rail
 *  DURING flash ops (the MCU AVDD net sits downstream of the module's series
 *  R14 with the flash, docs/reference/hardware.md module schematic). */
uint32_t battery_read_avdd_mv(void);

#endif // BATTERY_H

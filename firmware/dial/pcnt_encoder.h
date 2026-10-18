/***************************************************************************//**
 * @file pcnt_encoder.h
 * @brief Quadrature encoder driver for the SYMFONISK E1744 dial.
 *
 * Reads the PA0/PA1 rotary encoder with the EFR32MG1 PCNT0 peripheral in
 * oversampled hardware quadrature (OVSQUAD) mode. Unlike the stock firmware
 * (EXTCLKQUAD, TOP=0,
 * one underflow/overflow interrupt per edge — which loses direction at speed),
 * this configures a full 16-bit free-running counter (TOP=0xFFFF) so the
 * application reads accumulated CNT *deltas* and never relies on per-edge ISR
 * servicing. Direction therefore survives fast spins.
 ******************************************************************************/
#ifndef PCNT_ENCODER_H
#define PCNT_ENCODER_H

#include <stdint.h>

/** Configure CMU/GPIO/PCNT0 for hardware quadrature decode of PA0/PA1.
 *  Call once at application init (after the LF clock tree is up). */
void pcnt_encoder_init(void);

/** Raw 16-bit hardware counter (PCNT0->CNT). Free-running, wraps mod 0x10000. */
uint16_t pcnt_encoder_get_count(void);

/** Signed quadrature delta since the previous call. Correct across the 16-bit
 *  wrap (interprets the difference as a signed 16-bit value), so it stays
 *  accurate at any spin rate as long as |delta| < 32768 between calls.
 *  Positive = CW, negative = CCW (subject to S0/S1 orientation; see .c). */
int16_t pcnt_encoder_poll_delta(void);

#endif // PCNT_ENCODER_H

/***************************************************************************//**
 * @file pcnt_encoder.c
 * @brief PA0/PA1 quadrature encoder via EFR32MG1 PCNT0 (EXTCLKQUAD).
 *
 * Hardware facts (recon, live-measured — see docs/reference/hardware.md):
 *   - Encoder A = PA0, B = PA1; external pull-ups; pins are plain INPUT.
 *   - Stock routes PA0/PA1 to PCNT0 S0IN/S1IN at ROUTELOC0 = LOC0, mode
 *     EXTCLKQUAD, FILT on. CW = PA1 leads PA0. ~36 counts per revolution.
 *   - Series-1 PCNT has NO ROUTEPEN register: routing is ROUTELOC0 only, and
 *     the pin (not PRS) is selected because INPUT.S{0,1}PRSEN default to 0.
 *   - PCNT is in the LF clock domain and write-synchronised: never write
 *     TOP/CNT directly; emlib PCNT_Init writes TOPB (loads into TOP on the
 *     next count event) and handles SYNCBUSY for us.
 *
 * The stock bug: TOP=0 makes every edge an under/overflow that must be
 * serviced by an ISR; at speed the ISR falls behind and net direction is lost.
 * Fix: TOP=0xFFFF so CNT free-runs as a 16-bit up/down counter and we read
 * signed deltas — no per-edge ISR in the hot path.
 ******************************************************************************/
#include "pcnt_encoder.h"

#include "em_device.h"
#include "em_cmu.h"
#include "em_gpio.h"
#include "em_pcnt.h"

// Encoder pins (recon-verified).
#define ENC_PORT   gpioPortA
#define ENC_PIN_A  0   // PA0 -> PCNT0 S0IN (LOC0)
#define ENC_PIN_B  1   // PA1 -> PCNT0 S1IN (LOC0)

// Set true to invert the reported direction if validation shows CW reads
// negative (i.e. S0/S1 orientation is opposite to our sign convention).
#define ENC_INVERT_DIRECTION  false

static uint16_t s_last_count;

void pcnt_encoder_init(void)
{
  // --- Clocks -------------------------------------------------------------
  // GPIO for the input pins; HFLE so the LF-domain PCNT registers are
  // accessible; PCNT0's own (LFA) clock for control-register sync. The LFA
  // source itself is already selected by sl_system_init (sleeptimer).
  CMU_ClockEnable(cmuClock_GPIO, true);
  CMU_ClockEnable(cmuClock_HFLE, true);
  CMU_ClockEnable(cmuClock_PCNT0, true);

  // --- Encoder GPIOs ------------------------------------------------------
  // Plain inputs; the board has external pull-ups (matches stock PA_MODEL).
  GPIO_PinModeSet(ENC_PORT, ENC_PIN_A, gpioModeInput, 0);
  GPIO_PinModeSet(ENC_PORT, ENC_PIN_B, gpioModeInput, 0);

  // Route the GPIO pins to PCNT0 S0IN/S1IN at LOC0 (stock's working location).
  // emlib's PCNT_Init does not touch ROUTELOC0 on Series 1, so set it here.
  PCNT0->ROUTELOC0 = PCNT_ROUTELOC0_S0INLOC_LOC0
                     | PCNT_ROUTELOC0_S1INLOC_LOC0;

  // --- PCNT0: hardware quadrature, free-running 16-bit counter ------------
  // Use OVSQUAD (oversampling quadrature), NOT stock's EXTCLKQUAD. EXTCLKQUAD
  // clocks off the S0 pin and is meant for fast, clean external clocks; on this
  // bouncy mechanical encoder it failed to resolve direction (counted DOWN for
  // both CW and CCW — verified live). OVSQUAD samples S0/S1 with LFACLK through
  // a true quadrature state machine with glitch filtering; a hand-spun dial is
  // far slower than LFACLK, so oversampling is robust at all real speeds.
  PCNT_Init_TypeDef init = PCNT_INIT_DEFAULT;
  // OvsQuad4 is the ONLY viable mode on this encoder (both alternatives
  // FAILED live): EXTCLKQUAD counted down for both directions (see above);
  // OvsQuad2 (experiment 2026-07-11, cd80006, reverted same session) was
  // direction-DEGENERATE — a deliberate hand down-rotation decoded as 63
  // CCW / 53 CW, near-zero net ("can't get it to zero, it keeps bouncing
  // back up"). With detents at half-cycle rest states (18 cycles/rev, 36
  // detents), x2's counted-transition subset cannot resolve direction on
  // this (marginal) channel pair. Cost of x4: every edge of the marginal
  // channel is counted — spurious counter-runs of 3-12 counts mid-flow at
  // slow speed (count-trace corpora; direction-asymmetric: up ~74/rev vs
  // down ~90/rev net). Those are handled DOWNSTREAM (dial_dir_tick filter,
  // deadband 3 / flip traversal 14) — do not re-run the mode experiments
  // without new evidence.
  init.mode     = pcntModeOvsQuad4;       // oversampled 4x quadrature decode
  init.top      = 0xFFFF;                 // THE FIX: full range, not 0
  init.negEdge  = ENC_INVERT_DIRECTION;   // ExtQuad: true inverts count dir
  init.countDown = false;
  // PCNT_INIT_DEFAULT sets s1CntDir=true (DEFAULT_CDIR). In EXTCLKQUAD that
  // bit (CTRL.S1CDIR) corrupts the direction decode for one rotation sense —
  // CCW wobbled and would not accumulate. Stock runs S1CDIR=0; match it.
  init.s1CntDir = false;
  init.filter   = true;                   // glitch filter on (matches stock)
  init.cntEvent = pcntCntEventBoth;       // count on up- and down-events
  init.auxCntEvent = pcntCntEventNone;

  PCNT_Init(PCNT0, &init);
  // No PCNT_Sync() here: in external-clock mode TOP/CTRL sync within a few
  // encoder edges (the clock rate is unknown, so a sync wait could stall).

  s_last_count = (uint16_t)PCNT_CounterGet(PCNT0);
}

uint16_t pcnt_encoder_get_count(void)
{
  return (uint16_t)PCNT_CounterGet(PCNT0);
}

int16_t pcnt_encoder_poll_delta(void)
{
  uint16_t now = (uint16_t)PCNT_CounterGet(PCNT0);
  int16_t delta = (int16_t)(now - s_last_count); // signed mod-2^16 difference
  s_last_count = now;
  return delta;
}

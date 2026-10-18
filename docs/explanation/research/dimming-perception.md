# Smooth LED Dimming: Psychophysics & Industry Practice

Research notes on smooth LED dimming. Confidence
tags: [VERIFIED] = primary text fetched; [CORROBORATED] = 2+ independent sources;
[UNVERIFIED] = plausible, unconfirmed; [GAP] = looked for, does not exist.

## 1. Step perceptibility

- Weber fraction for luminance discrimination at photopic levels: **ΔL/L ≈ 1–2%**
  [CORROBORATED — Poynton "Weber and contrast ratios"; Radiant Vision; ScienceDirect].
  Breaks down at very low luminance (De Vries–Rose 1/√L regime — below indoor LED
  levels, so plain Weber governs a room dimmer [VERIFIED mechanism, inference on range]).
- Lutron measured-vs-perceived: **Perceived% = 100·√(Measured%)** (1%→10%, 10%→32%)
  [VERIFIED — assets.lutron.com measured_vs_perceived.pdf].
- US Patent 7,994,732: "the human eye is... extraordinarily sensitive to abrupt
  intensity changes"; remedy = fixture-side sub-stepping of commanded transitions at
  higher internal resolution [VERIFIED].
- **No named "ramp-continuity fusion" threshold exists** in vision science [GAP]. An
  engineering bound must be derived: steps ≤~1–2% ΔL/L at an update rate high enough
  (order >60–80 Hz) that steps aren't individually resolvable. Adjacent bound: photopic
  critical flicker fusion ~60 Hz [VERIFIED — Webvision].

## 2. DALI (IEC 62386) logarithmic curve

- Formula: output fraction for level x∈1..254 = **10^(3(x−254)/253)**; 0.1%→100%;
  **adjacent steps differ by a constant 2.8%** [VERIFIED — TI SLAA422A §2.2.1;
  corroborated Wikipedia/DALI AG manual p.21]. 254 levels; 0=OFF; 255=MASK.
- Rationale: perceptually uniform steps (the "Weber-Fechner" name is third-party
  framing, NOT found in DALI Alliance/IEC primary text [FAIL on that attribution]).
- **The 2.8% adjacent-step ratio is the industry's de facto "imperceptible dimming
  quantum".**
- Fade tables: FADE RATE n=1..15 → 357.8 down to 2.8 steps/s (≈506/2^(n/2)); FADE TIME
  0.707–90.5 s (≈0.5·√2ⁿ) [VERIFIED via Beckhoff register docs + TI]. DALI-2 fast fade
  time down to 25 ms. Internal engine update rates are unspecified by the standard;
  one reference design: 1.6 kHz PWM, ~1 ms fade tick (TI MSP430) [VERIFIED, single
  data point].

## 3. Fade-engine update rates in practice

- DMX512: 250 kbit/s → ~44 Hz full-universe ceiling [CORROBORATED, ANSI E1.11];
  consoles often 25–30 Hz in practice.
- Lutron patent US 10,143,050: input at 10–50 Hz, **internal drive updates every
  5–10 ms (~100–200 Hz)** [VERIFIED, patent text].
- No IES/CIE/DiiA "fade engines must update ≥X Hz" rule exists [GAP].
- Distinguish PWM carrier frequency (flicker; IEEE 1789 low-risk >2 kHz, risk band
  100–400 Hz [CORROBORATED via secondary]) from fade-engine target-update rate
  (ramp smoothness) — separate artifacts.

## 4. Fixture-side interpolation is the universal industry pattern

- **Philips Hue**: `transitiontime` (100 ms units, default 400 ms) executed by the
  bulb; API guidance "stay roughly around 10 commands per second... as maximum"
  [VERIFIED — developers.meethue.com].
- **ZCL Level Control (0x0008)**: MoveToLevel/Move/Step/Stop (+WithOnOff variants,
  IDs 0x00–0x07 verified against zigbee-herdsman cluster definitions); commands carry
  level/rate + transition time in 0.1 s units; **the receiving device performs the
  ramp** [VERIFIED command set; Silabs docs: "gradually adjust from its current level
  to the specified target over the designated period"].
- **DALI**: fade time/rate stored and executed in the ballast; bus sustains only
  ~10–40 actions/s [CORROBORATED].
- **DMX**: no fade primitive; quality fixtures integrate/smooth the 44 Hz frames
  internally ("many cheap LEDs do not integrate the dimming curve... steps during
  dimming" — practitioner post [VERIFIED]); 14–16-bit/400+ Hz internal engines are
  commonly claimed [UNVERIFIED as single citation].
- No single document states the general principle in one quote [GAP]; it is a
  convergent pattern across four independently-designed protocols.

## 5. Latency and "feels hardwired"

| Range | Meaning | Source |
|---|---|---|
| ~15–25 ms | tightest engineered/measured simultaneity (ATSC audio-lead 15 ms; tap imperceptibility <24 ms) | ATSC IS-191; Jota et al. CHI'13 [CORROBORATED] |
| ~25–60 ms | direct-manipulation degradation begins (drag >25 ms; mouse median 54–60 ms) | CHI'13; HCII'17 [CORROBORATED] |
| ~100 ms | classic "feels instantaneous" usability ceiling | Nielsen/Miller [VERIFIED] |
| 100–200 ms | audiovisual/causal binding window; ITU lag detectability 125 ms | ITU-R BT.1359 [CORROBORATED] |

No study measures continuous-rotary-input → continuous-light-output synchrony
specifically [GAP]; treat numbers as extrapolation anchors. Design targets adopted:
first light response ≤~150 ms feels direct; ≤100 ms is the stretch goal; settle tails
≤~300 ms read as "stops with the hand".

## Design constants adopted from this research

- Ramp step quantum: ≤2.8% light-output ratio per step (DALI quantum), ideally ≤1–2%
  (Weber) at ≥60 Hz update.
- Fixture-side interpolation between network setpoints at 5–20 Hz is the correct,
  industry-proven division of labor.
- Fade engine internal update: ~60 Hz minimum (ESPHome loop), 100–200 Hz industry
  reference (Lutron patent).

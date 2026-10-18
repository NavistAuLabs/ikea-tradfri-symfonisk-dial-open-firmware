# ESPHome Light Subsystem — Source-Verified Report

Research notes, verified against `esphome/esphome` (dev) and `esp8266/Arduino`
(master) sources. Target hardware: the bench lamp — ESP8266 (esp12e), two
`esp8266_pwm` outputs (GPIO4/GPIO5) at 1000 Hz, `cwww` light, `constant_brightness:
true`, gamma default, native API only. All claims cite upstream paths/URLs.

## Q1 — Transition easing is smootherstep

`esphome/components/light/light_transformer.h`:
```cpp
// 6x^5 - 15x^4 + 10x^3 ... smooth sigmoid-like transition from 0 to 1
static float smoothed_progress(float x) { return x * x * x * (x * (x * 6.0f - 15.0f) + 10.0f); }
```
Applied in `LightTransitionTransformer::apply()` (`transformers.h`) via
`LightColorValues::lerp(start, end, smoothed_progress(p))`. Perlin smootherstep: first
AND second derivative zero at both ends.

## Q2 — Mid-flight retargeting: starts from live value, restarts at zero slope

`LightState::start_transition_()` (`light_state.cpp`): a new `turn_on` with transition
unconditionally replaces the transformer and `setup()`s it with `this->current_values`
(the last interpolated value written by `LightState::loop()`) as the start. Progress
restarts at p=0. Since d/dx smootherstep = 30x²(x−1)² = 0 at x=0, **every retargeted
transition begins with zero instantaneous slope — no velocity carry-over exists in the
code path**. Chained short transitions at interval T therefore produce a repeated
decelerate→accelerate pulse at frequency 1/T. (Community threads report the symptom —
community.home-assistant.io/t/617375, esphome/issues#2397 — without naming this
mechanism; the mechanism itself is direct from source.)

**Consequence for this project:** the HA-side "stepper" pattern (chained short
transitions) is structurally incapable of a constant-slope ramp on ESPHome. This is a
verified root cause of residual perceived steppiness independent of step size.

## Q3 — Options for linear/continuous slew

- No easing/curve config option exists (`light/__init__.py` schema has none); no
  community linear-transition component found (flagged not-found, not proven absent).
- `LightState::current_values` is public but documented read-only; `start_transition_`
  et al. are protected (friends: `LightCall`, `LightOutput`, `AddressableLight`).
  Direct writes don't schedule hardware writes. The sanctioned programmatic path is
  `LightCall`: `id(light).turn_on().set_brightness(x).set_transition_length(0).perform()`
  → `set_immediately_()` (instant, no easing).
- The generic **`lambda:` light effect** (`LambdaLightEffect`, `base_light_effects.h`;
  works on any light type, NOT addressable-only) with `update_interval: 0ms` runs every
  main-loop pass and is the canonical vehicle for a custom glide: issue zero-transition
  LightCalls each pass toward a slewed setpoint.
- Main loop target interval: **16 ms default (~62.5 Hz)** (`application.h`,
  `loop_interval_{16}`), adjustable; `HighFrequencyLoopRequester` exists.

## Q4 — esp8266_pwm resolution and the low-end floor

`esp8266_pwm.cpp` `write_state()`:
```cpp
auto total_time_us = static_cast<uint32_t>(roundf(1e6f / this->frequency_));
auto duty_on = static_cast<uint32_t>(roundf(total_time_us * state));
```
Duty is quantized to **whole microseconds**: at 1000 Hz → 1000 µs period → **1001
levels** (~10 bit). The underlying waveform generator works in CPU clock cycles (finer),
but esp8266_pwm's µs rounding is the exposed resolution. Lowering frequency raises
resolution proportionally (200 Hz → 5001 levels).

Gamma default **2.8** (`light/__init__.py`). Computed consequence: with
`state → state^2.8 → round(1000·state^2.8)`,

| linear brightness | duty @1kHz (µs) |
|---|---|
| 0.02 | 0 |
| 0.05 | 0 |
| 0.08 | 1 |
| 0.10 | 2 |

**→ ~3 distinguishable PWM levels across the entire bottom 10% of the brightness range
at 1 kHz.** The low-end dimming floor on this lamp is hardware quantization × gamma
compression — no protocol or renderer change can fix it. Mitigations: lower PWM
frequency (resolution ∝ 1/f; flicker trade — IEEE 1789 flags 100–400 Hz as a risk band,
low-risk zone >2 kHz), or a board with hardware PWM (ESP32 ledc). `constant_brightness:
true` changes the CW/WW combination formula but not the binding µs quantization.

## Q5 — api: + mqtt: coexistence on ESP8266

Officially supported simultaneously (esphome.io/components/mqtt). Gotchas: set
`mqtt.discovery: false` to avoid duplicate HA entities; ESP8266 free heap ~40 KB after
boot (RAM figures community-sourced, UNVERIFIED precisely). Native API remains the
lower-latency HA path.

## Q6 — Community rotary→light on-device patterns

All found examples chain built-in (smootherstep) transitions per encoder tick — i.e.
they all have the Q2 pulsing defect. No prior art found for an on-device linear glide.

## Q7 — Glide implementation notes

- Repeated `set_level` on esp8266_pwm does NOT restart the waveform mid-range: already-
  running pins get glitch-free in-place timing updates applied at the next period
  (`core_esp8266_waveform_pwm.cpp` `startWaveformClockCycles_weak`, staged via
  `waveformToChange`). Hard stop/start only at duty 0%/100% boundaries — a glide should
  clamp away from full-off while the light is logically on.
- Cleanest packaging: generic `lambda:` effect at `update_interval: 0ms` issuing
  zero-transition LightCalls toward a slew-limited target (~60 Hz, step ≈ rate/60).

Key sources: esphome components/light/{light_transformer.h, transformers.h,
light_state.{h,cpp}, light_call.cpp, base_light_effects.h, effects.py, __init__.py},
components/esp8266_pwm/esp8266_pwm.cpp, esp8266/Arduino cores/esp8266/
core_esp8266_waveform{,_pwm}.{h,cpp}, esphome/core/application.h, esphome.io/components/mqtt/.

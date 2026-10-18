# Online Research Sweep

Web sweep scoped to what the earlier research docs did NOT cover. Every claim
below is source-linked; items marked ACTIONABLE have a concrete next step. Nothing
found contradicts the fixture-side-interpolation / perceptual-quanta doctrine.

## 1. Prior art: SYMFONISK dial custom firmware

**No complete custom EFR32 firmware for this dial turned up in this survey; MattWestb's repository documents the module and offers firmware for it, but not a full replacement dial application.** All
community effort is HA blueprints/quirks consuming the OEM wire. No PTVO-class
project, no pinout/module publications, no PCNT writeups for this SoC.

- IKEA's own release notes show ZERO rotation/direction/encoder fixes across all
  E1744/E2123 firmware versions — the fast-spin bug is years old, cross-integration
  (z2m/deCONZ/ZHA), never fixed.
  https://ww8.ikea.com/ikeahomesmart/releasenotes/releasenotes.html
  https://github.com/dresden-elektronik/deconz-rest-plugin/issues/6187
- Stock E2123 (sound remote) firmware uses manuf cluster **0xFC7F** with Matter-1.0-style
  Switch semantics (InitialPress/LongPress/ShortRelease/MultiPressComplete) —
  different from E1744. Only relevant if emulate ever needs to mimic stock
  E2123 (it doesn't — emulate pins the E1744 wire).
  https://github.com/zigpy/zha-device-handlers/pull/2236 (superseded by #2273)
- OEM bug mechanism per herdsman maintainer thread: E1744 emits only at rotation
  start/stop, fixed rate 195, no mid-rotation updates; a never-merged converter-side
  200ms interpolation workaround validates (does not improve on) our approach.
  https://github.com/Koenkk/zigbee-herdsman-converters/issues/658

## 2. Competitor rotary→dimmer curves

Publicly undocumented across the board. Hue Tap Dial is confirmed velocity-adaptive
but publishes no numbers (z2m exposes raw action_rate 0-255). No Lutron Aurora curve
patent found. Shelly Pro Dimmer 2PM ships a user-facing **gamma knob** (exponent
0.4–4.0) — real-world precedent for exposing a perceptual-curve knob rather than
hand-tuning one constant. Our own captures remain the only ground truth.
https://kb.shelly.cloud/knowledge-base/shelly-pro-dimmer-2pm

## 3. ESPHome (glide engine substrate)

- **ACTIONABLE — WDT regression window.** ESPHome 2025.12.x broke `socket_delay(0)`
  yielding; continuous high-frequency PWM light effects on ESP8266 (exactly the
  glide pattern: 16ms interval lambda) caused WDT reboots every 2–5 min. Reported
  2026.1.1, **fixed 2026.1.3**. CHECK: lamp's ESPHome version must be outside
  2025.12.x–2026.1.2.
  https://github.com/esphome/esphome/issues/13527
  https://github.com/esphome/esphome/pull/13530
- 2026.3.0+: gamma `powf()` → PROGMEM LUT (8-10× faster transition frames),
  `lerp_fast` color interpolation. Pure perf; no curve-shape/semantic change.
  Free headroom on the ESP8266 loop if the server tree upgrades.
  https://esphome.io/changelog/2026.3.0/
- No new sanctioned externally-driven slew primitive beyond the lambda-effect
  pattern; no light.turn_on transition semantic changes 2025–2026.

## 4. z2m / herdsman (S2 read-path lead)

- **ACTIONABLE — 0xFC00 is NOT a free cluster ID.** herdsman's built-in cluster
  map defines 0xFC00 as `manuSpecificAssaDoorLock`. A user with our EXACT symptom
  (custom-cluster attribute writes work, reads fail) traced it to this collision:
  incoming readResponse frames get matched against the built-in definition unless
  the read path carries the explicit manufacturerCode. Strong candidate root cause
  for the S2 open item (0xFC00 readResponse never lands in custom mode; writes
  land). Check the converter's read-side manufacturerCode wiring before suspecting
  firmware.
  https://github.com/Koenkk/zigbee2mqtt/discussions/23562
  https://github.com/Koenkk/zigbee2mqtt/issues/23563
- herdsman <10.0.6 had a readRsp routing bug (read requests could echo the
  coordinator's CACHED attribute values; defaultRsp spec-compliance). Verify the
  bench z2m's herdsman ≥10.0.6 while investigating S2.
  https://github.com/Koenkk/zigbee-herdsman/pull/1716
- SED send timing: herdsman attempts sends immediately by default; `sendWhenActive`
  is opt-in per converter. Doesn't explain a read/write asymmetry by itself (both
  would fail) — the collision above is the better lead. Our converter already uses
  quirkCheckinInterval(300) for write queueing.
  https://github.com/Koenkk/zigbee-herdsman/issues/445

## 5. EmberZNet sleepy-device burst telemetry

- **Poll Control cluster (0x0020)** is the sanctioned burst mechanism: check-in →
  fast-poll window (~0.5s cadence) → Fast Poll Stop. The documented lever if the
  dial ever needs more downlink/uplink burst capacity than indirect-transmission
  buffering tolerates — not raw APS retries (M1).
  https://github.com/SiliconLabsSoftware/zigbee_applications/blob/master/zigbee_concepts/Zigbee%20Application-Layer/zigbee-3.0-poll-control-cluster.md
- **Parent indirect-transmission hold ≈ 7.68s** — hard ceiling on how long queued
  frames survive at the parent before being dropped. New number for the radio
  ledger.
  https://github.com/Koenkk/zigbee-herdsman/issues/445
- No Silabs buffer-exhaustion mitigation guidance beyond the above; the measured radio
  budget ([wire protocol reference](../../reference/wire-protocol.md#radio)) remains the governing constraint.

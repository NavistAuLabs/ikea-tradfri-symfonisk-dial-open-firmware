# Documentation

The docs follow the [Diátaxis](https://diataxis.fr/) map: how-to guides for
getting a task done, reference for looking things up, explanation for
understanding why.

Commit hashes cited in these documents refer to the project's pre-publication development history, which is not part of this repository.

## How-to guides

- [Build the firmware from source](how-to/build-from-source.md)
- [Flash the first install over SWD](how-to/flash-first-install-swd.md)
- [Enable OTA updates in Zigbee2MQTT](how-to/enable-ota-updates-z2m.md)
- [Switch modes](how-to/switch-modes.md)
- [Get smooth dimming in Home Assistant](how-to/smooth-dimming-home-assistant.md)
- [Change colour temperature with the dial](how-to/colour-temperature.md)

## Reference

- [Wire protocol](reference/wire-protocol.md) — frames, converter output and
  configuration attributes, custom and emulate modes.
- [Hardware](reference/hardware.md) — ICC-A-1 module identification, pinout,
  encoder, external flash and PF3, clocks, radio measurements.
- [Stock firmware](reference/stock-firmware.md) — IKEA 24.4.5 OTA install path and
  its ECDSA gate; why the first install is over SWD.
- [Invariants](reference/invariants.md) — the substrate test suite specification
  (tiers, budgets, checks).

## Explanation

- [Architecture](explanation/architecture.md) — standard ZCL with fixture-side
  interpolation, the healed-delta render path, the plan and the discipline.
- [Lessons](explanation/lessons.md) — design generations and the recurring
  mistake classes M1–M17, each with the rule it produced.

### Research notes

- [OEM (stock dial) characterization](explanation/research/oem-characterization.md)
- [Dimming perception and industry practice](explanation/research/dimming-perception.md)
- [ESPHome light internals](explanation/research/esphome-light-internals.md)
- [Online research sweep](explanation/research/online-research-sweep.md)
- [ICC-A-1 flash power research](explanation/research/icc-a-1-flash-power-research.md)
  (superseded by the PF3 finding)
- [ESP32-C6 lamp: latency, Zigbee-direct, ESPHome](explanation/research/c6-lamp-zigbee-esphome.md)

### Design records

Dated design documents, kept as records. Where they disagree with
[architecture](explanation/architecture.md), architecture wins.

- [Recon](explanation/design/symfonisk-dial-firmware-recon-design.md)
- [Commissioning and mode switch](explanation/design/commissioning-modeswitch-design.md)
- [Direct group binding](explanation/design/pbind-group-binding-design.md)
- [Sleepy / low-power operation](explanation/design/plp-sleepy-lowpower-design.md)
- [Custom behaviour profile](explanation/design/p4-custom-behaviour-design.md)
- [Rotation dimming v2: coalesced-delta steps](explanation/design/rotation-dimming-coalesced-delta-design.md)
- [Perceptual delta semantics (glide v8)](explanation/design/b1-perceptual-delta-design.md)

# Changelog

All notable changes to this project are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

Any change to emulate-mode wire output is called out regardless of size.

## [Unreleased]

## [0.15.0]

First public release. Custom Zigbee firmware for the IKEA SYMFONISK sound
controller (the dial), with a Zigbee2MQTT converter and Home Assistant parts.

### Added

- Firmware for the dial (Silicon Labs EFR32, EmberZNet) with two modes:
  - Emulate mode reproduces the wire of the OEM E1744 dial, so existing
    Zigbee2MQTT and Home Assistant setups keep working. Suite checks pin the
    wire.
  - Custom mode is rotation-proportional. It sends a curved cumulative position
    on a manufacturer-specific cluster and defines its own event schema.
- Healed-delta rotation. The converter diffs the cumulative position, so any
  arriving frame recovers the travel of earlier lost frames.
- Level rotation, a held colour-temperature axis, and a gesture vocabulary
  (click, double and triple click, hold).
- Live configuration attributes for gain, acceleration, and the emit window.
- Over-the-air updates through a Zigbee2MQTT override OTA index, with an OTA
  index generator and a semantic `VERSION`.
- A first-install image (`dial-swd-v<version>.s37`, bootloader and application)
  in each release, with a step-by-step SWD guide.
- A Zigbee2MQTT external converter for the dial.
- A glide ESPHome package (`common-light-glide.yaml`) that renders the deltas
  with a fixture-side fade engine.
- Home Assistant blueprints: one for emulate mode and one for custom-mode glide.
- A substrate test suite (host tests, build checks, and bench tiers) and
  documentation in the Diátaxis layout.

### Changed

- Custom-mode manufacturer-specific cluster 0xFC00 now uses manufacturer code
  0x1002 (was 0x1037, which is NXP's CSA-assigned code). Firmware and the
  Zigbee2MQTT converter must be updated together. Emulate mode is unchanged.
- In custom mode the Zigbee `manufacturerName` is now `NavistAuLabs`. Re-interview
  the device in Zigbee2MQTT to see it.

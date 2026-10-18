# ikea-tradfri-symfonisk-dial-open-firmware

[![CI](https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/actions/workflows/ci.yml/badge.svg)](https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](LICENSE)

Open replacement firmware for the IKEA SYMFONISK sound controller (E1744), the
round Zigbee rotary dial. The stock firmware only reports that you started
turning, in which direction, and when you stopped. It never reports how far or
how fast you turned, and a fast spin often comes through as the wrong direction.

This firmware has two modes:

- **Emulate mode** sends exactly what the stock dial sends, so existing
  Zigbee2MQTT, ZHA and deCONZ setups and blueprints keep working, minus the
  wrong-direction bug.
- **Custom mode** reports how far you turned, ten times a second while you turn.
  It adds colour temperature (press and turn) and hold gestures. It needs
  Zigbee2MQTT and the converter in this repository.

The first install is done once, over wires soldered to the dial's radio module.
After that, updates install over the air from Zigbee2MQTT.

Current version: see [`VERSION`](VERSION).

## How the firmware works

### Two modes

The dial runs one of two modes. The mode is stored in the dial's non-volatile
memory and survives reboots. A dial with no stored mode starts in emulate mode.

| | Emulate mode (default) | Custom mode |
|---|---|---|
| Identity | `IKEA of Sweden` / `SYMFONISK Sound Controller` | `NavistAuLabs` / `SYMFONISK Dial Custom` |
| Zigbee2MQTT definition | z2m's built-in E1744 | this repo's [external converter](deploy/z2m/external_converters/symfonisk-dial.mjs) |
| Rotation | genLevelCtrl Move at a fixed rate, then Stop | position stream proportional to rotation, with speed acceleration |
| Colour temperature | no | hold the button and turn |
| Hold gestures | no | hold, click-hold, each with a release event and duration |
| Direct binding to Zigbee lights | rotation, click, double, triple | click, double, triple (rotation goes to the coordinator only) |

Emulate mode exists for compatibility. It sends the same frames and events as
the stock E1744, so z2m, ZHA, deCONZ and the blueprints written for the stock
dial work unchanged. Its input handling is this project's own: a direction
filter that rejects detent bounce, and a 105 ms stop debounce that matches the
stock dial's measured timing.

Custom mode is the main product. Each 100 ms window that the dial is turning, it
sends its running position on a manufacturer cluster (`0xFC00`). The position is
cumulative, so the z2m converter turns it into a "healed" delta: if a frame is
lost on the radio, the next frame that arrives carries the missed travel. Radio
loss shows up as a little latency, never as lost brightness. The exact frames are
in the [wire protocol reference](docs/reference/wire-protocol.md); the reasoning
is in [architecture](docs/explanation/architecture.md).

### Switching modes

Hold the back (pair) button and the dial button together for 4 seconds. The LED
starts flashing slowly after 1 second, flashes fast after 2.5 seconds, and goes
solid at 4 seconds. The dial then reboots into the other mode. Release before
the LED goes solid to cancel. In custom mode you can also switch from z2m by
writing `{"set_mode": 0}` or `{"set_mode": 1}`. After a switch, re-interview the
dial in z2m. Details: [switch modes](docs/how-to/switch-modes.md).

### Gestures

The dial button is the push on the dial itself. The back button is the small
pair button on the back of the dial.

| Gesture | Emulate mode sends | Custom mode sends (z2m `action`) |
|---|---|---|
| Turn clockwise | Move up (`brightness_move_up`), then Stop | `rotation_level`, positive `action_delta` (brighter) |
| Turn counter-clockwise | Move down (`brightness_move_down`), then Stop | `rotation_level`, negative `action_delta` (dimmer) |
| Click | Toggle (`toggle`) | Toggle (`toggle`) |
| Double click | Step up (`brightness_step_up`) | Recall scene 1 (`double`) |
| Triple click or more | Step down (`brightness_step_down`) | Recall the next scene, cycling 2, 3, 4, 1 (`triple`) |
| Press and hold (500 ms) | nothing | `hold`, then `hold_release` with `action_duration` in ms |
| Click, then press and hold | nothing | `click_hold`, then `click_hold_release` with `action_duration` |
| Press and turn | stops any Move, sends nothing | `rotation_ct`, `action_delta` in mireds (clockwise = warmer) |
| Back button, 4 or more quick presses | pair (leave the current network first if joined) | same |
| Back button and dial button, 4 s | switch mode | same |

Clicks in a burst must be less than 300 ms apart. For press-and-turn, start
turning within 500 ms of pressing. If the hold fires first, turns during that
press do nothing. Back-button presses for pairing must be less than 700 ms
apart. The scene cycle starts again at scene 1 after a reboot. Scenes are
recalled on group `0x0000`.

### LED patterns

The LED is behind the back panel. Source: [`firmware/dial/led.c`](firmware/dial/led.c)
(pattern engine) with the triggers in `firmware/dial/app.c` and
`firmware/dial/button.c`. A one-shot pattern plays over the steady pattern and
then returns to it.

| Pattern | Meaning |
|---|---|
| Off | Idle. The dial is joined (or has not tried to pair since it booted). |
| Short blip every 3 s | Not joined: the dial left its network or a pairing attempt failed. |
| Blinking, 0.5 s on and 0.5 s off | Searching for a network to join (pairing). |
| Solid for 2 s, then off | Joined a network. This also shows after every reboot that rejoins. |
| Fast flashing (0.1 s) for about 0.5 s | Leaving the network (start of re-pairing), or an error: the leave failed or timed out after 5 s, pairing could not start, or the new mode could not be saved. |
| Slow flashing (about 2 Hz), both buttons held 1 to 2.5 s | Mode switch building up. Release to cancel. |
| Fast flashing (about 6 to 7 Hz), both buttons held 2.5 to 4 s | Mode switch building up. Release to cancel. |
| Solid, both buttons held 4 s | Mode switch committed. The dial reboots 0.8 s later. |

### Signal path

```mermaid
flowchart LR
  dial["Dial<br/>(custom mode)"] -- "Zigbee: 0xFC00 rotation<br/>position + gestures" --> z2m["Zigbee2MQTT<br/>external converter"]
  z2m -- "MQTT: rotation_level / rotation_ct<br/>healed action_delta" --> ha["Home Assistant<br/>symfonisk_custom_glide blueprint"]
  ha -- "ESPHome API:<br/>glide_step / glide_ct_step" --> lamp["ESPHome light<br/>glide fade engine"]
```

The dial sends sparse position updates. The light's own fade engine draws the
motion between them. Nothing in the chain has to detect a stop: when you stop
turning, the frames stop and the last fade finishes.

## Using it with Home Assistant

### Smooth dimming

The smoothest result needs three parts:

1. The dial in custom mode, with the [z2m external converter](deploy/z2m/external_converters/symfonisk-dial.mjs).
2. The [`symfonisk_custom_glide`](deploy/ha/blueprints/symfonisk_custom_glide.yaml)
   blueprint, which forwards each healed delta to the light.
3. The [ESPHome glide package](deploy/esphome/common-light-glide.yaml) on the
   light, which provides the `glide_step` and `glide_ct_step` actions.

The glide package matters because of how ESPHome transitions work. Each new
`light.turn_on` with a transition starts a fresh smootherstep curve, which
begins at zero slope. A controller that retargets the light ten times a second
therefore makes it slow down and speed up ten times a second, and you see a
pulse. The glide package instead slews the light linearly from its main loop
(every 16 ms), so new deltas extend the motion without restarting it. The
analysis is in
[ESPHome light internals](docs/explanation/research/esphome-light-internals.md).

Steps: [smooth dimming with Home Assistant](docs/how-to/smooth-dimming-home-assistant.md).

### Colour temperature

In custom mode, press the dial button and turn. Clockwise is warmer. The
blueprint forwards these deltas to `glide_ct_step`, and only while the light is
on. Steps: [colour temperature](docs/how-to/colour-temperature.md).

### Emulate mode with existing blueprints

In emulate mode z2m treats the dial as a stock E1744, so any blueprint or
automation written for that device works as is. This repo also ships
[`symfonisk_glide_dimmer`](deploy/ha/blueprints/symfonisk_glide_dimmer.yaml),
which renders the stock move/stop events through the ESPHome glide package. It
cannot be as accurate as custom mode, because the stock wire carries no speed
or distance.

### Other uses

- Bind the dial directly to a Zigbee light group. In emulate mode the lights
  then dim, toggle and step with no coordinator in the path. In custom mode,
  click and the scene recalls go to bindings; rotation does not.
- Use `hold` and `hold_release` for a room-off or momentary action. The
  `action_duration` field lets an automation tell a short hold from a long one.
- Use `click_hold` as a second, separate trigger.
- Store scenes 1 to 4 on group `0x0000` for the double and triple clicks.
- Drive a light that is not ESPHome from an automation on `rotation_level`. Use
  `action_delta` (brightness units, 0 to 254 scale) as a relative brightness step.
- Tune the response live from z2m. See [configuration](#configuration).

## Installing

### First install: over SWD

The stock firmware only installs OTA updates signed by IKEA (see the
[stock firmware reference](docs/reference/stock-firmware.md)), so the first
install is wired. The full guide, with the pad map, wiring tables, error
messages and how to restore the stock firmware, is
[flash the first install over SWD](docs/how-to/flash-first-install-swd.md). In
outline:

1. **Get the parts.** An FT2232H SWD adapter (the guide uses an ESP-Prog), a
   470 Ω resistor, thin wire and a fine soldering iron, a small Phillips and a
   small Torx screwdriver, and OpenOCD 0.12 or later.
2. **Get the image.** Download `dial-swd-v<version>.s37` and its `.sha256` from
   the [latest release](https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/releases/latest),
   and clone this repository for `tools/efr32-swd.cfg`.
3. **Prepare the dial.** Remove it from your Zigbee network. Open it, take out
   the CR2032, and lift out the circuit board.
4. **Wire it.** Solder wires to the ICC-A-1 module's pads 6 (SWCLK), 7 (SWDIO),
   11 (VDD) and 12 (GND). Connect them to the adapter's TCK, TDO (and TDI
   through the resistor), VJTAG and GND, with the adapter's JTAG power set to
   3.3 V.
5. **Back up the stock firmware:**

   ```sh
   openocd -f tools/efr32-swd.cfg -c "dump_image stock-backup.bin 0x0 0x40000" -c "shutdown"
   ```

6. **Flash:**

   ```sh
   openocd -f tools/efr32-swd.cfg -c "flash erase_sector 0 0 last" \
     -c "program dial-swd-v0.15.0.s37 verify" -c "reset run" -c "shutdown"
   ```

7. **Pair and check.** Permit joining in Zigbee2MQTT, press the back button 4
   times quickly, and turn the dial. Then remove the wires and reassemble.

### Updates: Zigbee2MQTT OTA

After the first install, the dial updates over the air. Point z2m at this
project's release index and install the external converter:

```yaml
ota:
  zigbee_ota_override_index_location: https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/releases/latest/download/index.json
```

The images use a private image type (`0xD1A1`), so no public index can offer the
dial an IKEA image, and IKEA dials are never offered this one. Steps:
[enable OTA updates in Zigbee2MQTT](docs/how-to/enable-ota-updates-z2m.md).

### Building from source

The build fetches its own toolchain: Gecko SDK 4.4.6, slc-cli, ZAP and Simplicity
Commander, each pinned by version and checksum in [`deps.lock`](deps.lock). The
ARM compiler comes from mise ([`mise.toml`](mise.toml)).

```sh
mise install
tools/fetch-toolchain.sh
firmware/build-bootloader.sh   # bootloader, needed for the first install only
firmware/build.sh              # application
firmware/package-ota.sh        # OTA image, index.json, first-install SWD image
```

On Linux, [`ci/Dockerfile`](ci/Dockerfile) gives a reproducible build. Steps and
known download problems: [build from source](docs/how-to/build-from-source.md).

## Configuration

The dial has live configuration attributes on cluster `0xFC00` (manufacturer
code `0x1002`). In custom mode the converter exposes them as numbers on the
dial's z2m page and on `zigbee2mqtt/<dial>/set`. Values persist on the dial. The
firmware clamps out-of-range writes. A write that would make `accel_c_fast` less
than or equal to `accel_c_slow` is rejected and the old value stays.

| Name | Type | Default | Firmware range | z2m range | Effect |
|---|---|---|---|---|---|
| `lvl_gain_x16` | uint16 | 36 | 0–512 | 8–512 | Brightness units per encoder count, ×16. 36 is about 2.25 units per count, about one full 0–254 sweep per turn. |
| `lvl_accel_max_x10` | uint8 | 10 | 10–60 | 10–60 | Maximum speed multiplier for brightness, ×10. 10 turns acceleration off. |
| `ct_gain_x16` | uint16 | 64 | 0–1024 | 8–1024 | Mireds per encoder count, ×16. 64 is 4 mireds per count. |
| `ct_accel_max_x10` | uint8 | 20 | 10–60 | 10–60 | Maximum speed multiplier for colour temperature, ×10. |
| `accel_c_slow` | uint8 | 2 | 0–10 | 1–10 | Counts per window at which acceleration starts (1×). |
| `accel_c_fast` | uint8 | 6 | 0–20, above `accel_c_slow` | 2–20 | Counts per window at which acceleration reaches its maximum. |
| `emit_window_ms` | uint8 | 100 | 30–250 | 30–250 | Window in ms over which counts are collected before one frame is sent. |
| `set_mode` | uint8 | — | 0–1 | via `/set` only | Write-only. 0 = emulate, 1 = custom. The dial confirms on the LED and reboots. |
| `inject_rotation` | uint32 | — | — | via `/set` only | Write-only test input: `((counts & 0xFFFF) << 16) \| duration_ms`. Feeds synthetic encoder counts. |

Between `accel_c_slow` and `accel_c_fast`, the multiplier rises linearly from 1×
to the maximum. The defaults come from `DIAL_CONFIG_DEFAULTS` in
[`firmware/dial/dial_config.c`](firmware/dial/dial_config.c).

The dial is a sleepy device. z2m queues a write and delivers it when the dial
next polls; turn the dial to deliver it at once. Reads of these attributes get no
reply in custom mode (a known open issue), so z2m shows the value you last wrote.

## Hardware

Full details, with sources for each fact: [hardware reference](docs/reference/hardware.md).

- **Module:** IKEA ICC-A-1 ("Draco_1.0" on the silk), FCC ID
  [FHO-ICC-A-1](https://fccid.io/FHO-ICC-A-1). SoC: Silicon Labs
  EFR32MG1P132F256GM32 (256 KiB flash, 32 KiB RAM).
- **Look-alikes:** the earlier ICC-1 uses the same SoC, but on the ICC-A-1 pin
  PF3 powers the external flash, so ICC-1 pinouts are wrong on that net. The
  MGM210L is a different, Series 2 module. The E2123 (SYMFONISK sound remote gen 2) is a
  different product. Confirm the module by the FCC ID on its silk.
- **SWD pads:** 6 SWCLK, 7 SWDIO, 10 RESETn, 11 VDD, 1 and 12 GND.
- **Inputs:** encoder on PA0/PA1, about 111 counts per turn on a healthy encoder.
  Dial button PB13, back button PB12, both active low. LED on PB15.
- **External flash:** ISSI IS25LQ020B (2 Mbit) on USART1, used only as the OTA
  download slot. PF3 is its power switch; the firmware drives PF3 high before the
  bootloader touches the flash.
- **Datasheets:** EFR32MG1
  [datasheet](https://www.silabs.com/documents/public/data-sheets/efr32mg1-datasheet.pdf)
  and [reference manual](https://www.silabs.com/documents/public/reference-manuals/efr32xg1-rm.pdf);
  IS25LQ020B [datasheet](https://www.issi.com/WW/pdf/25LQ025B-512B-010B-020B-040B.pdf).
- **FCC filing:** [user manual](https://fccid.io/FHO-ICC-A-1/User-Manual/User-Manual-3432941),
  [internal photos](https://fccid.io/FHO-ICC-A-1/Internal-Photos/Internal-Photos-3432949),
  [external photos](https://fccid.io/FHO-ICC-A-1/External-Photos/External-Photos-3432948).

### References and prior work

- [basilfx/TRADFRI-Hacking](https://github.com/basilfx/TRADFRI-Hacking): module
  identification, including the [module list](https://github.com/basilfx/TRADFRI-Hacking/blob/master/MODULES.md)
  that documents PF3.
- [MattWestb/IKEA-TRADFRI-ICC-A-1-Module](https://github.com/MattWestb/IKEA-TRADFRI-ICC-A-1-Module):
  alternative firmware work on the same module.
- [zigbee-herdsman-converters #658](https://github.com/Koenkk/zigbee-herdsman-converters/issues/658):
  the stock dial's start/stop-only rotation reporting.
- [deconz-rest-plugin #6187](https://github.com/dresden-elektronik/deconz-rest-plugin/issues/6187)
  and the [IKEA release notes](https://ww8.ikea.com/ikeahomesmart/releasenotes/releasenotes.html):
  the stock rotation problems across integrations, with no fix released.
- [zigbee2mqtt #23563](https://github.com/Koenkk/zigbee2mqtt/issues/23563): the
  `0xFC00` cluster ID collision in zigbee-herdsman.

## Tests

Two test tiers run without hardware, and CI treats them as authoritative:

- Host C tests for the dial logic in [`firmware/dial/test/`](firmware/dial/test/).
- The `t0` tier of the substrate suite, which also builds and runs the host tests:

  ```sh
  uv run --project tools/hil/suite pytest tools/hil/suite -m t0
  ```

Tiers `t1` and `t2` need a bench: a dial on SWD, a radio, an MQTT broker and a
light. The suite is specified in [invariants](docs/reference/invariants.md).

## Documentation

The [documentation index](docs/index.md) lists the how-to guides, reference and
explanation. [Lessons](docs/explanation/lessons.md) records the mistakes this
project already paid for. Read it before changing a timing constant.

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md). Every fix ships with an executable test
in the same commit.

## Security

See [SECURITY.md](SECURITY.md) to report a vulnerability.

## License

MIT, see [LICENSE](LICENSE). Third-party components and what this repository
does not contain (no IKEA firmware) are listed in [THIRD_PARTY.md](THIRD_PARTY.md).

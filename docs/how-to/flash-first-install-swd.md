# How to flash the first install over SWD

This guide replaces the stock IKEA firmware on a SYMFONISK sound controller
(E1744) with this firmware. You do it once per dial, with wires soldered to the
radio module. After that, updates arrive over the air
([enable OTA updates](enable-ota-updates-z2m.md)).

It has to be wired because the stock firmware only installs OTA images signed
with IKEA's private key. The [stock firmware reference](../reference/stock-firmware.md)
has the details.

Plan on about an hour for the first dial. Most of that is opening the dial and
soldering four wires.

## What you need

**Tools**

- A small Phillips screwdriver and a small Torx screwdriver.
- A plastic pry tool or a guitar pick.
- A fine-tip soldering iron, flux, and thin insulated wire (about 30 AWG
  wire-wrap wire works well).
- Optional: a multimeter, to check for shorts before you power anything.

**Debug adapter**

- An FT2232H-based adapter. These steps use an Espressif
  [ESP-Prog](https://docs.espressif.com/projects/esp-iot-solution/en/latest/hw-reference/ESP-Prog_guide.html),
  which is the only adapter this project has tested.
- One resistor, 470 Ω (anything from 330 Ω to 1 kΩ works). The FT2232's JTAG
  pins have separate data-in and data-out lines, but SWD uses a single data line.
  The resistor joins them. This is the common "resistor hack" for using FT2232
  JTAG adapters as SWD adapters.

Other SWD adapters that OpenOCD supports for EFM32/EFR32, such as a J-Link,
CMSIS-DAP or ST-Link, should also work if you replace the adapter lines in
`tools/efr32-swd.cfg`. They are untested here.

**Software**

- [OpenOCD](https://openocd.org/) 0.12 or later: `brew install open-ocd` on
  macOS, `sudo apt install openocd` on Debian or Ubuntu.
- A clone of this repository, for the OpenOCD configuration:

  ```sh
  git clone https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware.git
  cd ikea-tradfri-symfonisk-dial-open-firmware
  ```

- The first-install image, `dial-swd-v<version>.s37`, from the
  [latest release](https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/releases/latest).
  It holds the bootloader (written at address `0x0`) and the application (at
  `0x4000`) in one file. Download it and its `.sha256` file into the repository
  root, then check it:

  ```sh
  shasum -a 256 -c dial-swd-v*.s37.sha256
  ```

  To build it yourself instead, see [build from source](build-from-source.md).
  The build writes it to `build/ota/dial-swd-v<version>.s37`.

## 1. Take the dial off your Zigbee network

In Zigbee2MQTT (or ZHA, or whatever you use), remove the dial. Then press its
pairing button (the small button on the back) 4 times quickly to reset it.

SWD can only stop the processor while the radio is idle. A dial that is still
trying to reach its network keeps the radio busy, and OpenOCD then times out
when it tries to halt the chip. Step 5 has a fallback if that happens anyway.

## 2. Open the dial

This follows the
[Westside Electronics teardown](https://westsideelectronics.com/ikea-symfonisk-sound-remote-teardown/)
of the same dial, which has photos of each step.

1. Remove the Phillips screw on the back, then the bottom plate with the magnet.
2. Remove the Torx screws underneath. They hold the whole assembly together.
3. Prise off the battery cover. Tape around its rim holds it in place. Remove
   the CR2032 coin cell. **Leave the battery out until you have finished.** The
   adapter powers the dial while you flash it, and the two supplies must never be
   connected at the same time.
4. Lift out the circuit board. It is a press fit in the top cover, and a notch in
   the board keeps it aligned. The encoder is on one side and the radio module on
   the other.

## 3. Find the module's pads

The radio module is an IKEA **ICC-A-1**. Check that its silkscreen says
`FCC ID:FHO-ICC-A-1`. If it says anything else, stop. The pin map below is for
the ICC-A-1 only (see
[telling the ICC-A-1 from similar modules](../reference/hardware.md#telling-the-icc-a-1-from-similar-modules)).

The pads are half-holes along two edges of the module. Turn the module as in
Figure 2 of the
[ICC-A-1 manual](https://fccid.io/FHO-ICC-A-1/User-Manual/User-Manual-3432941)
(page 6): the right-hand end of the module is narrower and sticks up past the
top edge. The long row of ten pads then runs along the bottom and the short row
of six along the top-left. Number each row from left to right:

```text
                                    ┌───────┐
        11  12  13  14  15  16      │       │
    ┌───┴───┴───┴───┴───┴───┴───────┘       │
    │                                       │
    │            ICC-A-1 module             │
    │                                ┌──────┘
    └─┬───┬───┬───┬───┬───┬───┬───┬───┬───┬─┘
      1   2   3   4   5   6   7   8   9   10
```

You need five of these pads:

| Pad | Signal | Connect to |
|---|---|---|
| 6 | SWCLK (PF0) | adapter TCK |
| 7 | SWDIO (PF1) | adapter TDO, and adapter TDI through the 470 Ω resistor |
| 11 | VDD | adapter VJTAG (3.3 V) |
| 12 | GND | adapter GND |
| 10 | RESETn | not needed for these steps |

Pads 1 and 9 are also ground, so you can use either if pad 12 is hard to reach.
Do not connect pad 8 (SWO); this firmware doesn't use it.

## 4. Wire it up

1. Solder a short wire to each of pads 6, 7, 11 and 12. Use flux and very little
   solder: the pads are close together. Check with a multimeter that no two
   neighbouring pads are shorted.
2. On the ESP-Prog, set the **JTAG power** jumper to **3.3 V**. At 5 V you will
   damage the module, which is rated to 3.35 V at most.
3. Connect the wires to the ESP-Prog's JTAG header. Its silkscreen labels the
   pins:

   | Dial pad | ESP-Prog JTAG pin |
   |---|---|
   | 6 (SWCLK) | TCK |
   | 7 (SWDIO) | TDO |
   | 7 (SWDIO), through 470 Ω | TDI |
   | 11 (VDD) | VJTAG |
   | 12 (GND) | GND |

   The simplest way to wire the resistor is to run one wire from pad 7 to a
   small piece of perfboard, then from there to TDO directly and to TDI through
   the resistor.
4. Plug the ESP-Prog into USB. The dial is now powered from the adapter.

## 5. Connect and back up the stock firmware

From the repository root, run:

```sh
openocd -f tools/efr32-swd.cfg \
  -c "dump_image stock-backup.bin 0x0 0x40000" -c "shutdown"
```

On success, OpenOCD prints the flash size (`flash size = 256 KiB`) and writes
`stock-backup.bin`, which should be exactly 262144 bytes. Check:

```sh
ls -l stock-backup.bin
```

Keep this file safe and private. It is the only way back to the stock firmware,
and it holds IKEA's firmware and your dial's network keys.

**If OpenOCD fails:**

- `Error: no device found` or `unable to open ftdi device`: the ESP-Prog isn't
  visible over USB. On Linux, add a udev rule for `0403:6010` or run OpenOCD
  with `sudo`. On macOS, unplug and replug the adapter.
- `Error connecting DP: cannot read IDR`: wiring. Check pads 6 and 7, the
  resistor, the 3.3 V jumper, and that the battery is out.
- `timed out while waiting for target halted`: the radio is busy (see step 1).
  Unplug the USB cable. Hold pad 16 (PA0) to GND with a short wire, plug USB back
  in, wait two seconds, then remove the wire. Holding PA0 low at power-up makes
  the stock bootloader stay in itself instead of starting the application, so
  the radio never starts. Run the command again.
- The ESP-Prog vanishes from USB and won't come back: unplug both the USB
  cable and the wires to the dial. The dial's 3.3 V can back-power the FT2232
  through the SWD lines and lock it up.

## 6. Flash this firmware

Erase the whole flash, then write the first-install image:

```sh
openocd -f tools/efr32-swd.cfg \
  -c "flash erase_sector 0 0 last" \
  -c "program dial-swd-v0.15.0.s37 verify" \
  -c "reset run" -c "shutdown"
```

Replace `0.15.0` with the version you downloaded. OpenOCD must print
`** Verified OK **`. If it doesn't, run the command again before you disconnect
anything. A dial with a half-written flash won't boot, but you can always
reflash it over SWD.

The full erase also clears the stock firmware's stored network settings, so the
dial starts fresh.

## 7. Check it before you close the dial

The dial should be running this firmware now, still powered by the adapter.

1. In Zigbee2MQTT, enable **Permit join**.
2. Press the dial's pairing button 4 or more times quickly (less than 700 ms
   apart). The LED blinks steadily, 0.5 s on and 0.5 s off, while it searches.
3. When it joins, the LED stays on for 2 s. Zigbee2MQTT shows a new
   `SYMFONISK Sound Controller` from `IKEA of Sweden`. It starts in emulate mode,
   so z2m uses its built-in E1744 definition.
4. Turn the dial. Zigbee2MQTT logs `brightness_move_up` or
   `brightness_move_down`, then `brightness_stop`.

If the dial doesn't join, check the [LED patterns](../../README.md#led-patterns).
A short blip every 3 seconds means a pairing attempt failed: try again with
Permit join enabled.

## 8. Reassemble

1. Unplug the ESP-Prog from USB.
2. Unsolder or snip the wires, close to the pads. Make sure no stubs touch each
   other.
3. Put the board back in the top cover, matching the notch. Refit the CR2032,
   then the battery cover, the Torx screws, the bottom plate and the back screw.

The dial keeps its pairing while the battery is out, so it rejoins your network
on its own. To use custom mode, see [switch modes](switch-modes.md). For later
updates, see [enable OTA updates](enable-ota-updates-z2m.md).

## Going back to the stock firmware

Wire the dial up again (steps 2 to 4), then write your backup to the start of
flash:

```sh
openocd -f tools/efr32-swd.cfg \
  -c "flash erase_sector 0 0 last" \
  -c "program stock-backup.bin 0x0 verify" \
  -c "reset run" -c "shutdown"
```

The dial then runs IKEA's firmware again, with the network settings it had when
you made the backup.

## Reflashing later over SWD

With a dial already running this firmware, `tools/flash.sh <image.s37>` saves a
backup of the current flash to `build/` and then writes the image. Use it with
the application image (`build/dial/build/debug/dial.s37`); this leaves the
bootloader and the dial's network settings in place.

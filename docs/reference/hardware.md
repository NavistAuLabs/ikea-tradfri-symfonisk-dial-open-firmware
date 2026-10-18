# Hardware reference

The hardware of the IKEA SYMFONISK sound controller (E1744) as this firmware
uses it: the radio module, its pads and pins, the external flash and the memory
layout. Each fact names its source: a primary document, a read over SWD, or a
measurement on a dial. To flash a dial, see
[flash the first install over SWD](../how-to/flash-first-install-swd.md).

## Identification

| Item | Value | Source |
|---|---|---|
| Product | IKEA SYMFONISK sound controller, Zigbee identity E1744 (`SYMFONISK Sound Controller`, `IKEA of Sweden`) | stock Basic cluster; z2m |
| Radio module | IKEA **ICC-A-1** ("Draco_1.0" on the module silk) | module silk; FCC photos |
| FCC ID / IC | **FHO-ICC-A-1** / 10912A-ICCA1 | [fccid.io/FHO-ICC-A-1](https://fccid.io/FHO-ICC-A-1) |
| Module manual | "ICC-A-1 connectivity module description", SCDOC-129-680 rev 0.1 | [FCC user manual](https://fccid.io/FHO-ICC-A-1/User-Manual/User-Manual-3432941) |
| SoC | Silicon Labs **EFR32MG1P132F256GM32** (Mighty Gecko Series 1, Cortex-M4, 256 KiB flash, 32 KiB RAM, QFN32) | SWD; [basilfx MODULES.md](https://github.com/basilfx/TRADFRI-Hacking/blob/master/MODULES.md) |
| HF crystal | 38.4 MHz | basilfx MODULES.md |
| External flash | ISSI **IS25LQ020B**, 2 Mbit (256 KiB), JEDEC `9D 40 12` | stock bootloader strings; JEDEC read; basilfx |
| Battery | one CR2032 | battery compartment |

### Telling the ICC-A-1 from similar modules

- **ICC-1** (the earlier TRÅDFRI module): same SoC and same part numbers, slightly
  different placement. The one functional difference documented by basilfx:
  **on the ICC-A-1, PF3 is not a GPIO output — it switches the SPI flash's
  power.** A schematic or pinout for the ICC-1 is wrong for this module on that
  net (see [M17](../explanation/lessons.md#m17)).
- **MGM210L**: a later Silicon Labs module (Series 2) used in newer TRÅDFRI
  products. Different SoC; nothing here applies.
- **E2123** (SYMFONISK sound remote gen 2) is a different product: a square
  button remote whose stock firmware uses manufacturer cluster 0xFC7F with
  Matter-style switch events. This firmware does not run on it.
- Confirm a module by the FCC ID on its silk (`FCC ID:FHO-ICC-A-1`) and by PF3
  behaviour: with PF3 low the flash reads JEDEC `00 00 00`; with PF3 high it reads
  `9D 40 12`.

### Datasheets and primary sources

- EFR32MG1 [datasheet](https://www.silabs.com/documents/public/data-sheets/efr32mg1-datasheet.pdf)
  and EFR32xG1 [reference manual](https://www.silabs.com/documents/public/reference-manuals/efr32xg1-rm.pdf)
  (Silicon Labs).
- IS25LQ020B [datasheet](https://www.issi.com/WW/pdf/25LQ025B-512B-010B-020B-040B.pdf) (ISSI).
- ICC-A-1 FCC filing: [external photos](https://fccid.io/FHO-ICC-A-1/External-Photos/External-Photos-3432948),
  [internal photos](https://fccid.io/FHO-ICC-A-1/Internal-Photos/Internal-Photos-3432949),
  [user manual](https://fccid.io/FHO-ICC-A-1/User-Manual/User-Manual-3432941).
- Community: [basilfx/TRADFRI-Hacking](https://github.com/basilfx/TRADFRI-Hacking)
  (module identification, PF3), [MattWestb/IKEA-TRADFRI-ICC-A-1-Module](https://github.com/MattWestb/IKEA-TRADFRI-ICC-A-1-Module)
  (alternative firmware; no schematic).
- Disassembly with photos: [Westside Electronics teardown](https://westsideelectronics.com/ikea-symfonisk-sound-remote-teardown/).
- Renesas application note AN501 (NOR flash power-up and power-down), used in the
  [flash power research](../explanation/research/icc-a-1-flash-power-research.md).

## ICC-A-1 module

### Pads

From the module manual, page 6. Hold the module as in the manual's Figure 2,
with its narrower end on the right sticking up past the top edge. Pads 1 to 10
run left to right along the bottom edge; pads 11 to 16 run left to right along
the top edge. The [first-install guide](../how-to/flash-first-install-swd.md#3-find-the-modules-pads)
has a drawing.

| Pad | Signal | Manual note | Use in the dial |
|---|---|---|---|
| 1 | GND | main ground | GND |
| 2 | PB15 | GPIO (LFXO-rated pin, VDD+0.3 V max) | status LED (push-pull) |
| 3 | PB14 | GPIO (LFXO-rated pin) | not used |
| 4 | PC10 | GPIO | not used |
| 5 | PC11 | GPIO | not used |
| 6 | PF0 | DBG_SWCLKTCK | SWD clock |
| 7 | PF1 | DBG_SWDIOTMS | SWD data |
| 8 | PF2 | DBG_SWO | not used |
| 9 | GND | GND | GND |
| 10 | RESETn | hardware reset | SWD reset (optional) |
| 11 | VDD | power supply | supply in |
| 12 | GND | ground | GND |
| 13 | PB13 | GPIO | dial button (active low) |
| 14 | PB12 | GPIO | back (pairing) button (active low) |
| 15 | PA1 | GPIO | encoder B |
| 16 | PA0 | GPIO | encoder A; held low at power-up, it makes the stock bootloader stay in itself |

The manual's table also lists a pad 17 (PC11 again, "FTM"); its figure shows only
16 pads. The SWD pads (6, 7, 10, 11, and 1/12 for ground) were confirmed on a dial.

Inside the module, not on the pads: the external flash on USART1 (PD13 to PD15,
PB11) and its power switch PF3 — see [external SPI flash](#external-spi-flash).

### Electrical (manual pages 13 to 16)

| Parameter | Value |
|---|---|
| Supply (VREGVDD) | 2.1 V min, 3.3 V typ, 3.35 V max; peak load up to 100 mA in high-power mode |
| Coin cell | single 3.0 V cell; must stay at or above 2.1 V through all peak transients; decoupling 20 to 200 µF |
| Absolute maximum VDD | 3.35 V |
| GPIO | VIL ≤ 0.3·VDD, VIH ≥ 0.7·VDD; pull-up and pull-down 30/40/50 kΩ (min/typ/max); 50 mA sink max per pin |
| ESD | HBM 2 kV, CDM 500 V |
| Radio | TX typ 12.5 dBm conducted; RX sensitivity typ −98 dBm (1% PER); PCB antenna −3.6 dBi |
| EM2 wake | 2.8 µs typ from RAM, 7.8 µs typ from flash |
| Size | about 18.0 × 24.5 mm, 2.1 mm with shield can |

The manual has no schematic, block diagram or application circuit, and never
mentions the external flash or PF3.

<a id="module-schematic-community-teardown"></a>
### Module schematic (community teardown)

A community teardown schematic (not redistributed here) was drawn by visual
mapping, with component values marked "?". It shows flash U19 (IS25LQ020B) with
VCC on the module VDD net through series R14 ("0R?"), C18 as its only local
decoupling, EFR32 DVDD tied to VDD (DCDC unused), R15/R16 pull-ups on PB14/PB15,
and RESETn on pad 10 with C6.

**It does not show PF3 switching the flash supply**, which is what the module
actually does. Treat it as a drawing of a similar board, not of this one
([M17](../explanation/lessons.md#m17)).

## Inputs and LED

| Function | Pin | Notes |
|---|---|---|
| Encoder A | PA0 | quadrature with PA1; external pull-up, rests high |
| Encoder B | PA1 | quadrature with PA0; external pull-up, rests high |
| Dial button | PB13 | active low |
| Back (pairing) button | PB12 | active low |
| LED | PB15 | push-pull |

- Turning clockwise, PA1 leads PA0. Turning counter-clockwise, PA0 leads PA1.
- This firmware decodes the encoder with the PCNT peripheral in `OvsQuad4` mode
  and reads a signed count every tick (`firmware/dial/pcnt_encoder.c`). A healthy
  encoder gives about 111 counts per revolution. The default gains are derived
  from that figure (see [configuration attributes](wire-protocol.md#configuration-attributes-cluster-0xfc00-server)).
- The stock firmware also uses PCNT, but with `TOP = 0`, so every encoder edge
  raises an overflow or underflow interrupt and the handler takes the direction
  from which one fired. At a fast spin the interrupts arrive faster than they
  are serviced, and the reported direction becomes close to random. That is the
  stock dial's fast-spin bug. (Register values read over SWD from a running stock
  dial: `CTRL = 0x0000300b` (EXTCLKQUAD, both edges), `TOP = 0`, `IEN = 0x3`.)

## Clocks and timekeeping

- Timekeeping across sleep (EM2) runs on the LFRCO, an RC oscillator, not a
  crystal. The generated `sl_device_init_clocks.c` selects LFRCO for LFA, LFB and
  LFE, so RTCC and sleeptimer delays drift with it. Whether the ICC-A-1 can take
  a 32 kHz crystal is unknown (pads 2 and 3 are LFXO-rated; the manual says the
  oscillators "can be calibrated in runtime instead of using a dedicated 32 kHz
  clock").
- Measured on one dial: about 1.5% slow. Idle delays of 20, 75 and 150 s arrived
  763, 1640 and 2575 ms late (a fixed ~450 ms plus ~1.5%). Long sleeps drift by
  about a minute per hour. Feel timings such as the 100 ms emit window are off by
  the same ~1.5%, which doesn't matter at that scale.
- `sl_platform_init` calls `bootloader_init` before `sl_sleeptimer_init`. Any
  millisecond-tick call in that window asserts and boot-loops the dial into the
  bootloader. A T0 suite check guards this.

<a id="external-spi-flash"></a>
## External SPI flash

The external flash holds only the OTA download slot. Nothing else uses it.

- **Part:** ISSI IS25LQ020B, 2 Mbit (256 KiB), 2.3 to 3.6 V.
- **Wiring**, decoded from the stock bootloader's initialisation (USART1
  `ROUTELOC0 = 0x13001715`, `ROUTEPEN = RX|TX|CLK`):

  | Signal | Pin | Route |
  |---|---|---|
  | MOSI | PD15 | US1_TX location 23 |
  | MISO | PD14 | US1_RX location 21 |
  | SCLK | PD13 | US1_CLK location 19 |
  | CS | PB11 | plain GPIO, idle high |
  | **Power** | **PF3** | push-pull high = flash powered |

- **PF3 switches the flash's power.** With PF3 low the flash reads JEDEC
  `00 00 00`; with PF3 high it reads `9D 40 12` and erases and programs cleanly.
  Left undriven, the flash runs on leakage through the SPI lines (VCC pin at 0.17
  to 0.5 V): reads mostly work, erases and programs fail. The stock bootloader
  drives PF3 high in its storage init and turns PF3 and PB11 off at shutdown. This
  firmware drives PF3 high, at strong drive, before `bootloader_init`
  (`flash_power_on` in `firmware/dial/dial_custom.c`) and never drives it low.
- **Symptoms of an unpowered flash**, for anyone debugging one: erases return OK
  and clear nothing; heavy programs (all-zero data) fail silently while light ones
  succeed; weakly programmed cells read differently each time; the first read
  after a write often returns nothing; the JEDEC probe sometimes fails; the status
  register reads clean. Old, never-erased data then looks like deterministic
  corruption. See [lessons, M17](../explanation/lessons.md#m17) and the
  [flash power research](../explanation/research/icc-a-1-flash-power-research.md).
- **SPI clock:** the stock bootloader runs USART1 at about 0.95 MHz. This
  project's bootloader uses 1 MHz to match (`firmware/build-bootloader.sh`); the
  SDK default is 6.4 MHz.

## Memory layout

| Region | Stock firmware | This firmware |
|---|---|---|
| `0x0000`–`0x3FFF` | Gecko bootloader (first stage and main stage, 1.4.2) | this project's Gecko bootloader (`firmware/build-bootloader.sh`) |
| `0x4000`–`0x3FFFF` | IKEA application 24.4.5, with its stored network settings at the top | this application, with its stored settings (NVM3) at the top |
| External flash | OTA download slot | OTA download slot |

- The stock application only installs IKEA-signed OTA images, so the first
  install is over SWD ([stock firmware](stock-firmware.md)).
- Writing an application image with `program` only touches the image's own
  sectors, so the stored network settings survive an application reflash. A full
  erase clears them.
- Never erase below `0x4000` when reflashing only the application: that removes
  the bootloader's first stage, and the dial won't boot. Suite check B6 guards
  `tools/flash-reset.sh` against this.

## Debug access

- SWD on pads 6 (SWCLK), 7 (SWDIO) and 10 (RESETn), powered through pad 11. This
  project uses an FT2232H adapter (ESP-Prog) with OpenOCD and `tools/efr32-swd.cfg`.
- SWD can only halt the core while the radio is idle. To flash a dial that is
  joined and active, `tools/flash-reset.sh` holds RESETn low to connect, which
  needs an extra wire from pad 10 (see the comments in
  `tools/efr32-swd-reset.cfg`). On a stock dial, holding pad 16 (PA0) low at
  power-up keeps the stock bootloader in control, so the radio never starts.
- If the ESP-Prog locks up (an MPSSE error, then it disappears from USB), remove
  all power: the USB cable **and** the wires to the dial. The dial's 3.3 V
  back-powers the FT2232 through the SWD lines. Stop OpenOCD cleanly before
  handling the hardware.

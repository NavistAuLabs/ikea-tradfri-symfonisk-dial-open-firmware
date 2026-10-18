# ICC-A-1 flash power research

Question: module flash-power topology + IS25LQ020B brownout behavior, to
discriminate module-side power fault vs dead die for the OTA storage
failure class.

> **Superseded.** The brownout-wedge theory below was wrong: on the
> ICC-A-1, PF3 switches the external flash's supply and our firmware never drove it.
> See [hardware reference](../../reference/hardware.md#external-spi-flash) and
> [lessons, M17](../lessons.md#m17). Kept as a design record.

## Verified findings

1. **Renesas AN501 (NOR power up/down considerations) (high confidence).**
   A VCC brown-out (dip below VCCmin) can HANG the internal state machine
   or corrupt internal registers WITHOUT corrupting the visible status
   register: the device stays command-responsive and "reads clean" while
   internally wedged. Recovery requires VCC to fall below VPWDMAX
   (worked example 0.2V) for at least tPWD (example 300us) — a
   dip-and-recover does NOT reset it, and command responsiveness does
   not prove health. Low battery is an explicitly listed brownout cause.
2. **IS25LQ020B (high confidence).** Single-supply 2.3-3.6V; supports RSTEN/RST
   (66h/99h) software reset and Program/Erase Suspend/Resume (75h/B0h,
   7Ah/30h); Function Register bits PSUS(2)/ESUS(3). [Our FR read of
   0x00 => no suspend latched — consistent.]
3. **EFR32MG1 DCDC** can feed external components up to 200mA — but
   moot: the community teardown schematic ([hardware reference](../../reference/hardware.md#module-schematic-community-teardown)) shows the flash on the RAW VDD net, DCDC unused.
4. **No public ICC-A-1 hardware docs exist** (the MattWestb teardown repo
   has no schematic/pinout; three specific topology hypotheses were refuted). The community teardown schematic is better than
   anything online. No community reports of this failure class survived
   verification.

## Assembled mechanism (all bench evidence + AN501 + schematic)

Series element R14 ("0R?", module VDD-in -> internal VDD) or the flash's
sole local cap C18 degrades -> flash VCC dips below VCCmin under
program/erase load (the module's heaviest current draw) -> per AN501 the
state machine hangs/wedges with a CLEAN status register -> erases
instant-abort (WIP pulse, no execution), heavy programs partially
execute (weak cells -> read flicker, apparent bit decay), light programs
squeak through -> the wedge persists through MCU resets, flash software
reset, and pin reset (the hung machine never processes them) -> ONLY a
full power-off (VCC below VPWDMAX for tPWD) resets it -> first heavy op
after power-on re-brownouts and re-wedges: "one good erase per power
cycle." Onset mid-download-1 = 76 min of sustained max load, thermal
stress on the degrading element. The die is plausibly healthy.

## Discriminator (unchanged, now with precise physics)

Probe during `slothooks.py erase 0x0` (fired on demand): flash pin 8 /
C18 vs module pin 11 vs supply. Droop at pin 8 only -> R14/joints
(bridge/reflow, no chip swap). Droop everywhere -> upstream. Solid pin 8
with aborting erase -> die.

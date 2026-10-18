> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# Symfonisk Dial Firmware — Recon Session Design

Status: RECON COMPLETE — findings in [hardware reference](../../reference/hardware.md). Key finding: stock already uses PCNT
hardware quadrature decode; the handover premise (rewrite to add PCNT) is void. No
firmware rewrite recommended.

## Problem

IKEA SYMFONISK E1744 dials (EFR32MG1P132F256, Zigbee) mis-report rotary
direction: slow turns are directional, **fast spins degrade to ~50/50
alternating up/down**. Root cause is the stock firmware's **software**
quadrature decode missing edges at speed. A working-enough mitigation exists
via an OTA-side fix; this project is the proper on-device fix.

Two candidate paths to fix it on-device:

- **Path A — Full SDK rebuild.** Build custom Zigbee firmware from the Silabs
  Simplicity SDK, starting from the Z3 "switch" example, prove it joins
  zigbee2mqtt, then implement **hardware PCNT** quadrature decode (flawless at
  any speed). Clean, full ownership; multi-GB toolchain, weeks of EmberZNet
  work, re-pair every dial.
- **Path B — Binary-patch the stock image.** Disassemble a stock-firmware dump,
  locate the encoder decode routine, replace it with a correct decoder (better
  software state-machine, or repoint to PCNT). Tiny scope, keeps the working
  Zigbee stack + existing pairings; fragile reverse-engineering of stripped
  Thumb with no symbols.

**This session does not implement either.** It performs reconnaissance
sufficient to **decide A vs B with evidence**, then ends. That decision feeds
the real implementation plan.

## Goal of this session

Produce `recon/RECON.md` containing:
1. **Encoder pin map** — `{port,pin}` for encoder A, encoder B, and the push
   button, plus the A/B phase relationship.
2. **Decode-bug summary** — what the stock decode algorithm is and why it loses
   direction at speed.
3. **Patch-feasibility verdict** — is there a clean patch site (space + call
   site) to swap the decoder in place (Path B viability)?
4. **PCNT routability** — are the encoder pins reachable by the EFR32 PCNT
   peripheral (direct `PCNTn_S0IN/S1IN` or via PRS)? Affects Path A.
5. **Recommendation: A or B**, with rationale.

Success = a defensible A-vs-B recommendation backed by the four findings above.

## Hardware & access (given)

- SWD via ESP-Prog (FT2232) resistor-hack. **SWCLK + SWDIO wired; SWO NOT
  wired.** SWO is trace/ITM only — not needed for SWD memory access, so live
  GPIO register reads work without it. (Path-A printf later would use Segger RTT
  over SWD, not SWO.)
- Powered from VJTAG @ 3.3 V, battery removed. Chip not debug-locked
  (`DPIDR 0x2ba01477`, Cortex-M4).
- The dial is hand-rotated on request during capture.
- **Recon is 100% read-only on the device** — no flash writes — so brick risk is
  negligible. Restore-from-backup path is documented but not exercised.

## Method — two independent prongs, cross-checked

### Prong 1: Live GPIO probe (empirical pin map)

OpenOCD attached to the running stock firmware (`tools/efr32-swd.cfg`).

1. Halt. Snapshot every GPIO port's `MODEL`/`MODEH` (which pins are configured
   as inputs) and `DIN` (live pad state). `DIN` reflects the physical pad even
   while the core is halted, so no trace/SWO is required.
2. Identify candidate input pins (exclude PF0/PF1/PF2 = SWD).
3. Poll `DIN` in a loop. User rotates the dial slowly CW: the two bits that
   toggle in quadrature = encoder **A/B**; their lead/lag order = direction
   sense. User presses the button: the bit that toggles = **button**.
4. Record `{port,pin}` for A, B, button and the A-vs-B phase.

Exact GPIO base and `DIN`/`MODEx` register offsets are taken from the **EFR32MG1
reference manual / CMSIS device header** (`efr32mg1p_gpio.h`) — not hardcoded
from memory. The GM32 (32-pin) package only exposes a known pin subset
(PA0-1, PB11-15, PC6-11, PD9-15, PF0-7); the encoder pins are within it.

### Prong 2: Static disassembly (bug + patch feasibility)

`capstone` (installed) over the stock flash dump (not published) loaded at `0x0`,
Thumb mode. `arm-none-eabi-binutils` (small, brew) installed for `objdump`
cross-check. **Simplicity SDK deferred** until A/B is chosen.

1. Parse the Cortex-M vector table (start of flash): initial SP, reset, and the
   external IRQ vectors. Locate the `GPIO_EVEN`/`GPIO_ODD` IRQ handlers (vector
   index = 16 + IRQn, IRQn from the EFR32MG1 RM).
2. Disassemble those handlers; find the reads of `GPIO->P[x].DIN` and the
   quadrature state logic. Confirm the decode algorithm and the bug mechanism.
3. Assess patch feasibility for Path B: is the decoder a self-contained routine
   with a clean call site and enough room to replace, or is it inlined/spread?
4. Determine whether stock uses PCNT at all, and whether the encoder pins (from
   prong 1) are PCNT-routable.

### Cross-check

The pin map from prong 1 (live) and prong 2 (disasm) must agree. Agreement is
the verification that the pin identification is correct; disagreement triggers
re-examination before any recommendation.

## Repo layout

```
ikea-tradfri-symfonisk-dial-open-firmware/
  tools/efr32-swd.cfg OpenOCD config (reconstructed; was previously unsaved)
  recon/              probe scripts, findings (the deliverable)
  docs/explanation/design/  this spec
  .gitignore          ignores out-of-tree SDK + build output
```

Stock flash images are kept locally (with SHA256SUMS) and are not part of the
published repo.

## Out of scope this session

- Installing the Simplicity SDK / `slc-cli` (Path A only; multi-GB; deferred).
- Writing any firmware (A or B).
- Writing to device flash.
- Re-pairing / zigbee2mqtt changes.

## Risks

- **Stripped binary, no symbols** — disassembly may not yield a clean patch
  verdict in one session. Mitigation: prong 1 (live pins) is independent and
  near-certain to succeed, so the session still delivers the pin map and PCNT
  routability even if disasm is inconclusive; the A/B verdict then leans on
  patch-site clarity found so far.
- **Halted-core DIN caveat** — if a pin's input buffer is disabled when halted,
  it won't read. Mitigation: check `MODEx` shows the pin as an input first;
  if needed, briefly `resume` and poll while running.

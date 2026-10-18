# Invariants — substrate test suite specification

**Purpose.** The hard-won substrate properties this project keeps buying and then
silently losing ([lessons](../explanation/lessons.md) M1–M8: wake latency fixed then regressed twice, binding
dedup, poll interval, FaF mode, converter registration…). Each entry is a
machine-checkable invariant with its budget, the measurement that justifies the
budget, its regression history, and the check procedure. This file is the specification
for the suite; the runner (`tools/hil/suite/`) implements it. Authority:
[architecture](../explanation/architecture.md) > [hardware reference](hardware.md) > this file.

## Suite rules (binding)

1. **Assert wire/photon observables, never implementation internals.** Internals die
   in resets (that is how every fix was lost — [M3](../explanation/lessons.md#m3)); "first frame after idle delivered
   ≤250ms" outlives any architecture.
2. **Every budget cites a capture or source.** Changing a budget requires a new
   measurement ([M7](../explanation/lessons.md#m7) folklore guard). No "should be" numbers.
3. **Red suite = no hand session.** Extends the prove-before-hand rule
   ([architecture §5.0](../explanation/architecture.md#5-discipline-binding)) from
   renderer changes to substrate health. A feel verdict on a red substrate is void —
   that is how the early verdicts got confounded.
4. **Tier 1 runs after EVERY flash and EVERY deploy, before ANY hand session.**
   Tier 0 runs at build. Tier 2 runs scheduled/overnight.
5. **Results are logged** as dated JSON files so drift is visible run-to-run.

## Tier 0 — build-time (no bench needed)

- **B1. Host logic tests green.** EXISTS: firmware/dial/test/test_dial_logic.c.
- **B2. Sim gates green** incl. failed-session replays and the hard landing-TIME
  gate (every scenario ≤0.40s — the assertion whose absence let a value-correct/
  6x-slow policy ship, `3d84883`). EXISTS: tools/sim/glide_sim.py.
- **B3. Built image contains the intended end-device config.** Long-poll 5s
  (`1f65f1c`) actually present in the generated header of the image being flashed.
  Regression: the slc preserve-trap shipped a 300s build while the repo said 5s
  (`bf38f95`). Check: grep the generated config in build output; assert value;
  fail the build otherwise. NOT AUTOMATED.
- **B4. ZCL extensions injected match source.** Regression class: skip-if-present
  shipped stale ZCL silently (now replace-on-change). Check: marker/
  hash comparison between tools/zcl source and generated artifact. NOT AUTOMATED.
- **B5. Dead external flash cannot boot-loop the app.** Regression: storage init
  failed -> partSize 0 -> ota-storage-eeprom.c:179 assert on every boot
  (new flash unpowered). Check: in the built ELF every call to the OTA storage
  driver Init/InvalidateImage callbacks goes through the dial_custom.c `__wrap_`
  gates (a dropped `--wrap` flag would silently restore the loop). EXISTS:
  test_t0_build.py::test_b5_dead_flash_gates.
- **B6. flash-reset.sh spares the bootloader.** Regression: its sector-0 lockup
  recipe predates the bootloader and erased its first stage. Check:
  every `erase_sector` in the script starts at >= 0x4000. EXISTS:
  test_t0_build.py::test_b6_flash_reset_spares_bootloader.

## Tier 1 — bench signal-check (machine-only, minutes, injector-driven)

Stimulus: the synthetic-spin injector (0xFC00 attr 0x0007, tools/hil/swd-inject.sh,
delayed-start variant for cold cases, `48b5c77`/`09b657f`). Observation: MQTT/HA
capture (feelscore/trajcap class tools). Preconditions checked first (S0).

- **S0. Preconditions.** Dial powered + joined (netstate 2 — a whole diagnostic
  once ran against a dead dial); no live OpenOCD session (SWD collides and halts
  the dial); trackers/counters reset after any prior synthetic run (synthetic
  frames poison live gates). Currently prose;
  make each a scripted precheck.
- **S1. No duplicate binding-table entries.** Budget: zero duplicates. Origin:
  repeated z2m Configures created genLevelCtrl/genOnOff/genPowerCfg ×2, doubling
  TX and strangling the sleepy radio (`6cd5f19`). Check: ZDO binding-table read while the injector holds the poll
  window open; assert unique (cluster, dst) set. NOT AUTOMATED (was done once,
  manually).
- **S2. Live knob manifest.** On-device 0xFC00 attrs == a committed manifest.
  Origin: knobs live in dial NVM3, "not a repo artifact" (`2987ca7`) — config drift
  is invisible to the repo and changes feel silently (the accel-asymmetry
  conviction: same 20-count arc +70 slow vs +180 flicked). Check: z2m attr reads
  vs manifest file. BLOCKED on the read path: 0xFC00 readResponse does not land
  in custom mode (writes land and are verified behaviorally). Lead status
  (both checked without bench): the converter read path passes
  manufacturerCode explicitly (convertGet — EXONERATED) and the bench herdsman
  is 10.6.1 ≥ 10.0.6 (readRsp routing bug — EXONERATED). Remaining suspects:
  firmware manuf-specific read handling (ZAP attr flags / read callback in
  custom identity) or a response parse drop; discriminate by issuing a `/get`
  while watching z2m debug logs, then a sniffer if logs are clean.
- **S3. Sustained delivery under metronome.** Injector at 200ms metronome:
  N injected → N delivered, median inter-arrival ≤~100ms, zero silences >500ms.
  Healthy measured: 17/17 and 34/34, median gap 84ms (`6cd5f19`).
  Catches: APS-retry-on regressions (`a89613a` class), duplicate bindings,
  TX-queue head-of-line poison (`bb6b0f8` class). NOT AUTOMATED as an assertion.
- **S4. Cold-start delivery latency.** First frame after ≥60s axis idle delivered
  ≤250ms (architecture P1 start budget; OEM fires at first detent 15–45ms). Origin
  `47e5d46`; regressed twice post-reset (caught by hand at 1.5s — `09b657f`).
  Automated as delivery-only: the suite proves post-idle frames arrive, not
  true-cold latency, because the budget is currently exceeded and a hard gate
  would red the suite on a known-open frontier (rule 3 would then block all hand
  sessions). The app path is ~100ms (deadband and start-confirm gates); the rest
  is fixed radio/z2m/forwarder transport, so first-frame delivery is borderline
  over budget and dominated by transport, not firmware. Measurement caveat: the
  millis-deadline injector rig burns in LFRCO time (~1.5% slow —
  [hardware](hardware.md#clocks-and-timekeeping)), so any true-cold assertion must
  anchor both ends in the same clock (the wake-trace ring) or budget the skew.
  The check stays delivery-only until the transport latency is reduced or the
  budget is re-measured and revised.
- **S5. Converter 1:1, no dups.** Every wire frame → exactly one decoded MQTT
  message; ctr/TSN unique. Catches both the silent-drop class (an unregistered
  handler ate all 157 frames of the thing being feel-tested) and the duplicate
  class (every reliable frame 2–4×, killed mode:restart atomicity). NOT
  AUTOMATED as an assertion.
- **S6. Loss renders as latency, never error.** sum(forwarded deltas) == wire
  position diff EXACTLY over the run, including through holes (proven once under a
  live 2.3s hole, `db31f95` — currently a one-off, not a repeatable check).
- **S7. Stop semantics.** (a) Injected 1.5s turn → move→stop cycle = 1500 + the emulate stop
  debounce + delivery (healthy measured 1514–1560ms with the then-150ms debounce,
  `a0cb5bd`; the debounce is 105ms since `61b947a`); (b) ZERO stop
  events mid-turn during continuous injection (debounce reset on emits
  not detents → stop-spam → 7s radio death, `f0bf371`). NOT AUTOMATED.
- **S8. End-to-end photon.** Injection produces the expected lamp brightness delta;
  lamp landing completes ≤0.40s after last frame (the sim gate, asserted LIVE —
  values AND times; `3d84883` is the proof that value-only assertions hide 6×
  latency). Catches HA wiring defects too (an event-entity id miss at `149a68f` was
  exactly this class). PARTIALLY EXISTS (a bench replay asserted landing
  value; time assertion and wiring smoke not routine).

## Tier 2 — long-run / scheduled

- **L1. Parent staleness.** Injections spaced >5 min apart arrive without the
  rejoin-flush signature (~1–1.5s clump). Origin `1f65f1c` — invisible to back-to-
  back tests by construction ("a warm bias in the rig"); ONLY a spaced test can see
  it. NOT AUTOMATED.
- **L2. Overwhelm survival.** 60s max-rate wiggle-torture: zero firmware reboots
  (boot/uptime counter stable across the run), no radio dead windows >2s. Origin: an early
  buffer-exhaustion; recurred under wiggle-storm load ([M2](../explanation/lessons.md#m2)). Architecture P3 gate,
  currently manual. NOT AUTOMATED.
- **L3. Radio weather trend (report, not gate).** Hole frequency/duration
  distribution per overnight capture (measured spread: 15ms median gaps one run,
  2.3s holes the next). Drift here reframes any Tier-1 failure.

## Implementation shape (for the runner; no code here)

One orchestrator (tools/hil/, alongside the capture tools it drives) with
subcommands per tier; each invariant = one named check emitting PASS/FAIL + the
measured numbers; a run = one dated JSON file; exit nonzero on
any FAIL. Tier 1 wall-clock target: under ~5 minutes, so it is actually run after
every flash/deploy (a suite that takes an evening becomes ritual, then optional,
then forgotten — the fate of the bench rows specced for the v3 design and
never run).

## Status

The runner exists (`tools/hil/suite/`, pytest under uv; see its
[README](../../tools/hil/suite/README.md)) and Tier 0, Tier 1 and Tier 2 have all
run green on the live bench (Tier 1 wall-clock ~25s). Known gaps are carried as
in-suite skips with reasons: S1 (no ZDO binding read surface), S2 under emulate
identity, S3 (custom mode only), B4 content check, and L3 (report-only, capture
tooling not implemented). The suite auto-detects the wire vocabulary (S7) and
selects checks; run it in both modes when custom re-enters the path.

# About the architecture: standard ZCL, fixture-side interpolation

This is the authoritative description of how the dial firmware, the Zigbee2MQTT
converter and the receiving light fit together, and why. It was revised to match the as-built system (the
healed-delta render path, parked Steps, and the fixture CT slew); each change
cites its measurement.

It replaces an earlier velocity-event architecture ("dial control model" v3 plus
addenda A–F: steppers, landing chains, reliable ramp events). That design is
retired and lives only in git history; [lessons](lessons.md) explains why it failed.
On any conflict: this document > the [hardware reference](../reference/hardware.md)
> [research notes](research/) > code comments.

## 1. Goal

A rotary dial that **feels hardwired** ("call my shot", "stops on a dime", "same
move = same change" — the hand is the release gate), is **generic** — works with
any light, including direct-paired Zigbee bulbs, with no specialized receiver —
and carries the capabilities the OEM cannot: rotation-proportional response with
speed sensitivity, a colour-temperature axis, and a gesture vocabulary.

The reference to beat is the stock dial plus the community blueprint,
characterized from source in
[OEM characterization](research/oem-characterization.md). Its one
user-perceived defect is steppiness; its virtues (statelessness, two frames per
gesture, stop-by-cancellation, instant start) must be preserved.

## 2. Doctrine (industry learnings — see [research](research/))

1. **Fixture-side interpolation.** Every mature lighting protocol converged on the
   same division of labour: the wire carries sparse setpoints/targets; the
   FIXTURE's fade engine renders motion (ZCL transition times executed on-device;
   Hue's 400 ms local fades with a ~10 cmd/s API ceiling; DALI ballast-local fade
   tables; DMX fixtures integrating 44 Hz frames). Controllers that synthesize
   motion by streaming discrete writes (the blueprint, the retired stepper) fight
   the pattern and produce steps.
2. **Perceptual budgets.** Adjacent-step quantum ≤2.8% light-output ratio (DALI),
   ideally ≤1–2% (Weber); fade engines update at ~60–200 Hz (ESPHome loop floor,
   Lutron patent internals); first visible response ≤~150 ms feels direct, settle
   tails ≤~300 ms read as "stops with the hand".
3. **Standard vocabulary.** The dial speaks plain ZCL. Any Zigbee light can consume
   it by direct binding with zero coordinator involvement; z2m/HA decode it
   natively; a deficient fixture (our ESP8266 lamp) is fixed IN THE FIXTURE, not by
   specializing the dial.

## 3. Architecture

The exact frames are in the [wire protocol reference](../reference/wire-protocol.md).

### 3.1 Dial firmware (this repo)

- **Rotation (level, not held):** the coalescer + curve (rotation-proportional;
  live 0xFC00 config knobs) produces a signed curved delta per emit window
  (100 ms default, wall-clock — [M15](lessons.md#m15)). Input passes the direction
  filter first (deadband 2 + flip-traversal 6, from measured hand corpora —
  [M16](lessons.md#m16); these were 3 and 14 on the degraded encoder, lowered on
  the refurbished one), and the coalescer emits a start on its first
  filtered count (the 30 ms start gate is redundant downstream of the filter on a
  healthy encoder — host-pinned). As built: each emit updates a per-axis **curved
  cumulative position** sent as a manufacturer-0xFC00 `rotation` frame (FaF unicast
  to the coordinator, TSN on the wire); the converter seq-gates it (mod 128 — see
  [wire protocol reference](../reference/wire-protocol.md#zigbee-stack)) and diffs it into a
  **healed delta** — any arriving frame heals all prior loss (adopted in
  `db31f95`: FaF loss measured 0–45% run-to-run, which relative Steps convert into
  missing travel; [M6](lessons.md#m6)). Standard **genLevelCtrl Step** emission to
  bindings exists in code but is PARKED (`level_step_sized`, unused): bound-Step
  sends head-of-line-block the sleepy TX queue (`bb6b0f8`); re-enabling it is the
  P2 work item (needs a measured binding-walker cycle).
- **Rotation (CT, held):** same coalescer on the CT curve → same 0xFC00 cumulative
  position, CT axis → converter `rotation_ct` healed delta in mireds. Standard
  stepColorTemperature is parked with level Steps (same P2 item).
- **Gestures:** click = Toggle, double/triple = scene recall (custom mode) or Step
  (emulate mode), hold vocabulary via the 0xFC00 gesture command. Button gestures
  have never been machine-verified (the injector is rotation-only); the first
  consumer wired to them must verify emission by hand with a standing capture.
- **0xFC00 manufacturer cluster:** config attributes (gain/accel/window knobs),
  gesture events, and — since the healed-delta adoption — the RENDER-CRITICAL
  rotation position stream (a revision of the original "never render-critical"
  stance; the wire is still stateless FaF, one frame class, no new radio budget).
  Absent by design: reliable ramp events, settle machinery, twins, event counters,
  landing/segment payloads.
- **No stop detection in the render path.** Rotation stops → deltas stop → the
  last delta's fixture-side fade completes. Nothing to detect, lose, or correct.
  (The OEM's lost-Stop runaway class is structurally absent: every frame is a
  bounded delta.)
- **Radio budget:** ~10–12 FaF frames/s while turning, zero at rest. No APS-retry
  storms, no reliable-path saturation, no reboot pressure (see the
  [radio measurements](../reference/wire-protocol.md#radio)).

### 3.2 Receivers

- **Direct-bound Zigbee bulb:** the design's generic path — ZCL requires the device
  to ramp Step deltas over the carried transition time. NOT CURRENTLY SERVED in
  custom mode: Step emission is parked (§3.1); P2 re-enables it. Emulate mode's
  Move/Stop does direct-bind.
- **HA path (z2m), as built:** the converter publishes `rotation_level`/`rotation_ct`
  + `action_position`/`action_seq`/healed `action_delta`; a thin, stateless HA
  automation renders them (the published form is the blueprint
  `deploy/ha/blueprints/symfonisk_custom_glide.yaml`) — level: `glide_step(delta)`
  with a rotate-while-off wake write; CT: `glide_ct_step(delta_mireds)`; click:
  `light.toggle`. No steppers, no chains, no anchors, no landing math, no state
  beyond the converter's one wrap-diff register.
- **Our ESP8266 lamp (the deficient fixture):** has the real fade engine in ITS
  firmware (`deploy/esphome/common-light-glide.yaml`): a 16 ms zero-transition
  LightCall slew — brightness law v7.3.1 (log-space latched-tau, dark-band linear
  split) with v8 perceptual delta accumulation; CT law linear-mireds latched-tau;
  one merged render call per tick (a LightCall inherits unset fields from
  remote_values, so two intervals would stomp each other's axis). Reference
  arithmetic and gates: `tools/sim/glide_sim.py`. ESPHome's own transitions pulse
  structurally (zero-slope-restart smootherstep —
  [ESPHome light internals](research/esphome-light-internals.md)). The
  PWM low-end floor (~3 levels in the bottom decade at 1 kHz) is documented there
  too — a hardware bound on ANY design; a frequency trade or a board swap are the
  only fixes (the bench lamp runs 500 Hz for 2× low-end resolution).

### 3.3 What "better than OEM" means, measurably

| Axis | OEM (measured/source) | This design |
|---|---|---|
| Smoothness | 4% × 10 Hz receiver chunks | fixture fade engine; steps ≤ perceptual quantum |
| Model | time × fixed 195 u/s; angle/speed discarded | rotation-proportional + accel, curve at source, knobs live |
| Same move → same Δ | ±10–15 (tick + stop-timing jitter) | Δ = sum of curved deltas; healed position bounds loss to latency, no timing coupling |
| Stop | detection (~100 ms) + cancellation; lost Stop = 12 s runaway | nothing to stop; last delta's fade completes; runaway impossible |
| Start | Move at first detent | first frame on the first filtered count + fade begins on arrival |
| Capabilities | none | CT axis + gestures |
| State | zero | zero on the wire (dial-side curve remainder, converter wrap-diff register) |

Trade history: the first design accepted relative deltas ("a lost frame is
lost travel, eye-corrected"). Measurement falsified that within hours
([M6](lessons.md#m6)); the cumulative-position stream, first specified as optional
telemetry, became the render signal.

## 4. Plan

- **P0 — fixture fade engine — DONE**: validated by eye as smoother
  than chained transitions with dead-still stops. The engine has since evolved
  v4→v7.3.1/v8 under hand sessions.
- **P1 — dial rotation emission — LIVE, not accepted.** Custom mode went live;
  the emission became the healed-delta wire of §3.1, not Steps. Best
  hand verdict so far (healthy encoder): works fairly well, the first
  action from wake is a little long. Scoped positive, not acceptance. Named
  residue: wake/start latency (invariant S4).
- **P2 — direct-bind proof — OPEN:** re-enable parked Step emission (measure the
  binding-walker cycle first — the `bb6b0f8` head-of-line lesson), bind the dial to
  a stock Zigbee bulb with no HA in the loop. GATE: works with zero custom receiver
  config.
- **P3 — CT + knob tuning + 60 s wiggle-torture (no reboots) + blind A/B vs the
  stock dial — IN PROGRESS:** CT slew built; wiggle-torture is suite check L2 (first
  green); blind A/B outstanding. GATE: the hand.

## 5. Discipline (binding)

0. **Prove before the hand.** No renderer/motion-policy change reaches a hand test
   until (a) `tools/sim/glide_sim.py` — the reference implementation whose
   arithmetic the lamp lambda mirrors exactly — passes ALL gates against the signal
   corpus (synthetic scenarios from the measured radio model + replays of real
   captured sessions), and (b) a bench replay closes sim-to-reality by
   replaying a captured session through the real forwarder → HA → lamp chain and
   matching the simulator's predicted landing. The hand tests FEEL only; it never
   discovers defects the corpus could have caught.
1. One change per test cycle; every deploy gets a trace/scorecard before the next.
2. No folklore constants: every timing/size constant cites a measurement or source
   (the 350 ms "OEM parity" debounce survived four iterations and was false —
   [M7](lessons.md#m7)).
3. Claims are labelled: source-verified / measured / conjecture. Conjecture ships
   only inside a gated experiment.
4. Environment facts live in the [hardware reference](../reference/hardware.md) —
   read it before debugging; each failure mode there was paid for in bench-days.
5. The hand is the release gate. Scorecards qualify builds; they never overrule the
   hand.

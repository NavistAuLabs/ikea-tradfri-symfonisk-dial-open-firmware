> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# Rotation Dimming v2 — Coalesced-Delta Steps, Firmware-Owned Feel Curve

**Status:** approved design. Supersedes the level-axis Step model of `8705a7a` (STEP_COUNTS quantizer + HA
dt-acceleration) and the CT-axis time-based Move/Stop bracket ramp.

**v2.1 addendum (bench-driven):** delta-Step transport proved loss-sensitive on the
sleepy radio (fire-and-forget MAC loss ⇒ missing travel felt as jumps/dead zones; APS-ACK
retry ⇒ in-flight saturation at rotation rates — both measured). TRANSPORT CHANGE: rotation
emits a manufacturer 0xFC00 `rotation` command carrying the per-axis CURVED CUMULATIVE
position (int16, wrap-safe diffs) instead of genLevelCtrl/ColorControl Step deltas. Any lost
frame self-heals at the next arrival — loss becomes latency, never missing travel — at full
fire-and-forget rate. The commit-on-success/uncommit/reliable-first-emit machinery
(bf27c0b/47e5d46) is retired as redundant. Coalescer, curve, runtime config, converter
passthrough pattern and HA Path A all carry over. Native Step emission (the direct-bind
path) is retired for CUSTOM rotation; revisit behind a config attribute when direct binding
becomes a live goal (§9 risk note stands).

**Guiding principle:** the point of the custom firmware mode is end-to-end control —
leverage it. Do each computation at the tier that has the right clock/knowledge for it, rather
than reconstructing signals downstream.

---

## 1. Problem statement (why v1 falls short)

The rotation-proportional *model* is settled and correct (change tracks how far you turn).
The v1 *implementation* has four structural faults, all confirmed at the bench (an earlier bench session):

1. **Speed measured at the wrong end.** HA derives the accel multiplier from dt between
   event-entity state timestamps — after 4 async hops (APS → z2m → MQTT → HA). Hop jitter is
   the same order as the signal (fast_dt = 30 ms). Erratic step size is baked in regardless of
   encoder quality. The firmware knows rotation speed exactly (15 ms tick, raw deltas).
2. **Jitter filter coupled to granularity.** `STEP_COUNTS=2` is both the dither filter and the
   step quantum → forced 18-steps/rev floor ("steppy"). These are separable concerns.
3. **Unbounded, speed-proportional frame rate.** Hard spin ≈ 30 Steps/s × dual-send ≈ 60 APS/s
   — same order as the earlier EmberZNet buffer-exhaustion reboot. Downstream, HA `mode: queued`
   does one service call per step; at 30 ev/s it lags (light runs on after you stop) and
   `max: 50` + `max_exceeded: silent` silently drops steps = silently lost rotation.
4. **Dead end for direct binding.** Step size is a constant 1; all magnitude lives in HA. A
   group-bound zigbee light (the P-BIND latency goal) can do nothing useful with it.

## 2. Goals & success criteria

- Brightness change ∝ rotation amount, with a speed multiplier (fast turn of the same arc →
  bigger change). Both computed in firmware.
- Full encoder resolution (36 counts/rev) at slow speed; no STEP_COUNTS floor.
- Bounded frame rate independent of spin speed (≤ ~12.5 frames/s at the default window).
- No perceived start lag: first emit on the tick |net| reaches 2, or ≤ 30 ms after a lone
  first count (start-confirm, §3).
- One feel curve, one place: the HA-mediated bench lamp and a future direct-bound zigbee
  light see the same magnitudes from the same curve (endpoints differ only in clamps/scale —
  HA `brightness_step` is 0–255 vs ZCL level 0–254; the bench lamp clamps CT at 3000–5700 K vs
  the firmware's permissive 153–500-mired command clamp). All feel knobs live-tunable without
  reflash.
- CT (hold+turn) axis moves to the same model (mireds ∝ rotation).
- Curve correctness verifiable **numerically** on the bare bench (no feel judgement needed);
  feel tuning itself remains a cased-dial activity (earlier bench meta-lesson).

Success = host tests green; bench: Σ(±step_size) over a turn matches raw-count instrumentation
through the curve, light tracks with no queue lag, no reboot under sustained hard spin.

## 3. Firmware — per-axis coalescer (the core)

One state machine instantiated per axis (level, CT), replacing `s_lvl_step_accum` on the level
axis and the entire Move/Stop bracket path on the CT axis. Runs in the existing
`custom_rotation_lvl()` tick (15 ms while active); §4.2 hold/turn precedence latches unchanged.

**Emit policy per tick** (net = signed counts accumulated since last emit; remainder always
carries):
- *Fast first emit with start-confirm:* from idle (no emit within the last window), emit
  immediately when |net| ≥ 2 on a tick (any deliberate turn reaches 2 counts fast). A lone
  |net| = 1 after idle is held for `START_CONFIRM_TICKS` = 2 ticks (30 ms) and emits only if
  net is still non-zero — an idle ±1 jitter pair cancels during the hold and emits nothing.
  (A bare "emit on first count" would fire the curve on a single jitter count — ~gain level
  units up, then a visible reversal when the opposite count arrives. 30 ms once at the start
  of a genuinely slow turn is imperceptible; the 90 ms `DECISION_TICKS` lag that WAS
  perceptible applied to every turn's whole opening window.)
- *Coalesce while rotating:* after an emit, emit again when `emit_window_ms` has elapsed since
  the last emit AND net ≠ 0. A final sub-window remainder flushes at the next window boundary
  after rotation stops.
- *Dither:* ±1 sign flips net out inside the window (and at start via the confirm hold).
  `STEP_COUNTS` is deleted; resolution is 1 count. `rot_dir()` direction hysteresis is no
  longer needed on these axes (sign of net decides); it remains for the EMULATE path untouched.
- *Tick keep-alive:* `dial_action_busy()` currently returns "Move in flight" state that this
  design deletes — and `button.c:306` gates the 15 ms fast tick on it (else the 500 ms idle
  backstop, which would stall the coalescer and delay the final flush). Redefine it: busy =
  any axis has pending un-emitted counts/remainder OR is within `emit_window_ms` of its last
  emit. Busy clears after the final flush.

**Commands emitted:**
- Level: genLevelCtrl `StepWithOnOff` for up (dial-up turns an off light on), plain `Step` for
  down (don't wake an off light to dim it) — mirrors the existing `level_move()` split.
  `step_size` = curved output (§4), `transition_time` = 1 (100 ms ≈ window; bound lights track
  smoothly). Existing `send_to_bindings()` dual-send unchanged.
- CT: ColorControl `StepColorTemperature` (`emberAfFillCommandColorControlClusterStepColorTemperature`),
  mode 1 = warmer (mireds up) / 3 = cooler, size in mireds, clamped by the existing
  `CT_MIN_MIREDS`/`CT_MAX_MIREDS`.
- **No Stop frames on either axis.** Delete: `s_ct_moving`/`ct_stop()` ramp state, CT bracket +
  `MOVE_RESEND_MIN_TICKS` rate limit, and the `s_spd_win`/`s_spd_sum` speed window. This change
  orphans `dial_rate_bracket`/`dial_bracket_rate` (their last call site is the CT ramp) —
  delete them plus their host tests. `dial_speed_tier`/`dial_tier_rate` were already unused by
  firmware before this change (an earlier bench session) and stay as they are.

**Frame budget:** ≤ 1000/`emit_window_ms` frames/s (12.5/s @ 80 ms) × dual-send = 25 APS/s
sustained worst case, bounded by construction. Escape valve if buffer pressure appears: raise
`emit_window_ms` live (§5).

**Pure logic in `dial_logic.c`** (host-tested, existing pattern): coalescer decision
(tick/counts/elapsed → emit?/size/dir + carried remainder) and the curve (§4) as pure
functions; `dial_action.c` keeps only the ZCL fill/send glue.

**Instrumentation (SWD halt-read):** per axis: raw counts total, emit count, last emitted size,
last direction. Keep `g_lvl_steps`/`g_lvl_step_dir` names where they fit; add
`g_lvl_counts_total`, `g_lvl_size_total` (signed Σ of emitted ±size, for §8.2 transport
checks), `g_lvl_last_size`, and CT equivalents.

## 4. Feel curve — firmware-owned, per axis

`counts` = |net| in the emitting window. Because windows have fixed duration, counts/window IS
the velocity — no timestamps anywhere in the chain.

```
size = counts × gain × accel(counts)
accel(c) = 1 + (accel_max − 1) × clamp((c − c_slow) / (c_fast − c_slow), 0, 1)
```

- Integer fixed-point (gain ×16, accel_max ×10); per-axis sub-unit remainder carries between
  emits so slow rotation never truncates to zero. Clamp size to 1..254 (level) / 1..1000
  mireds (CT).
- The immediate-first-emit typically carries counts=1 → always 1× accel: turns start gentle,
  by construction.
- Defaults (starting points, live-tunable): level gain 3.5 units/count (one slow rev ≈ 50% of
  range: 36 × 3.5 ≈ 126/254), accel_max 3.0; CT gain 10 mireds/count (one rev = 360 mireds ≈
  the full 347-mired 153–500 span), accel_max 2.0; c_slow 2, c_fast 6 (counts per 80 ms; scale
  mentally if the window changes); emit_window_ms 80.

## 5. Runtime config — 0xFC00 manuf cluster attributes

The gesture cluster (0xFC00, mfg 0x1037 — since changed to 0x1002, see [wire protocol](../../reference/wire-protocol.md)) is today **client-only with zero attributes**
(`tools/zcl/symfonisk-gesture-cluster.xml`: `server=false`) — attribute writes land on a
*server* cluster, so config requires adding a server side, not just attribute declarations:

- XML fragment: enable `<server>true</server>` and declare the attributes below as
  manufacturer-specific, `writable="true"`, `side="server"`. ZAP: ep1 additionally surfaces
  0xFC00 **server** (the client/command side stays for gesture events).
- Write handling: framework attribute storage + `emberAfPostAttributeChangeCallback` filtered
  to cluster 0xFC00/mfg 0x1037 → clamp, persist to NVM3 (own keys alongside `0x4D02`),
  refresh the RAM cache the coalescer reads (same pattern as `g_dial_mode`). Values load from
  NVM3 into both the attribute store and the cache at init; compile-time defaults apply on
  first boot.
- z2m: toZigbee write/read with `manufacturerCode: 0x1037`, and the converter's
  `deviceAddCustomCluster` `attributes: {}` block gains the definitions.

| id | attr | type | meaning | default |
|---|---|---|---|---|
| 0x0000 | `lvl_gain_x16` | u16 | level units/count ×16 | 56 (=3.5) |
| 0x0001 | `lvl_accel_max_x10` | u8 | level accel ceiling ×10 | 30 (=3.0) |
| 0x0002 | `ct_gain_x16` | u16 | mireds/count ×16 | 160 (=10.0) |
| 0x0003 | `ct_accel_max_x10` | u8 | CT accel ceiling ×10 | 20 (=2.0) |
| 0x0004 | `accel_c_slow` | u8 | counts/window at 1× | 2 |
| 0x0005 | `accel_c_fast` | u8 | counts/window at max accel | 6 |
| 0x0006 | `emit_window_ms` | u8 | coalescing window, clamp 30–250 | 80 |

The z2m converter exposes each as `exposes.numeric` with toZigbee/fromZigbee → tunable in the
z2m UI **and** auto-discovered as HA `number` entities. All feel tuning becomes live, no
reflash, and tunes the actual end-state path (including direct-bind).

**Sleepy caveat (operational, not a defect):** attribute writes to a sleepy end device queue
until it polls (300 s long-poll) or wakes — wiggle the dial after changing a knob to apply it
promptly.

## 6. z2m converter (`tools/z2m/symfonisk-dial.mjs`)

- `commandStep`/`commandStepWithOnOff` → `action: brightness_step_up/down` **plus
  `action_step_size` and `action_transition_time`** in the device-topic JSON. (Arbitrary fields
  are fine on the topic; it is only the HA *event entity* that drops them — an earlier bench session
  gotcha 3.)
- `commandStepColorTemp` → `action: color_temp_step_up/down` + `action_step_size` (mireds).
- 0xFC00 config attrs: toZigbee/fromZigbee + numeric exposes (§5).
- Existing mappings (dial_rotate/Move for emulate-era back-compat, toggle, double/triple,
  holds) untouched. Converter changes require a z2m restart to refresh discovery.

## 7. Home Assistant — gated on the MQTT-trigger retest

**Gate (first implementation step, ~30 min):** retest a raw MQTT trigger subscribed to the
**friendly-name** topic `zigbee2mqtt/<dial friendly name>`. The recorded finding "raw-topic
MQTT triggers do not fire in this HA (2026.6.3)" plausibly predates/collided with the
ieee→friendly-name rename (an earlier bench session) — the trigger may have been on the ieee topic.

- **Path A — trigger fires (expected):** one automation, MQTT trigger on the friendly-name
  topic, reads `trigger.payload_json.action` / `.action_step_size`.
  - brightness branch: `light.turn_on` with `brightness_step: ±action_step_size` — raw
    passthrough; the bench lamp sees the same curved magnitudes a bound zigbee light would
    (modulo HA's 0–255 vs ZCL's 0–254 scale). `transition:` ≈ `emit_window_ms`.
  - CT branch: current mireds ± size → kelvin (mireds = 10⁶/K), one `light.turn_on` with
    `color_temp_kelvin`, clamped 3000–5700 K.
  - `mode: queued` retained; comfortable at ≤ 12.5 ev/s.
- **Path B — fallback (trigger genuinely dead):** converter additionally quantizes size into
  bucketed action names riding the event entity (`step_up_1/2/3/5/8/13/21` + `step_down_*`,
  ~14 event types — same mechanism as `dial_rotate_<dir>_<speed>`); HA maps name → magnitude.
  Native step_size stays exact for bound lights. Only Path B cares whether z2m's event entity
  recognises `color_temp_step_*` (unverified) — bucket CT names the same way if not.
- **Removed from HA:** the dt/`mult` dimming-acceleration template and the knobs it read —
  superseded by the dial's own number entities; the dormant rotate branch and the CT
  time-ramp branch + its knobs once the CT axis ships. Toggle/double/triple branches remain.

## 8. Verification

1. **Host unit tests** (`dial_logic` pattern): dither netting (±1 flips → no emit), remainder
   carry across emits, immediate-first-emit after idle, window cadence, accel boundary values
   (c ≤ c_slow → 1×, c ≥ c_fast → max), fixed-point rounding, clamps, direction from net sign
   including mid-window reversal.
2. **Bench functional (numeric, bare encoder OK):** exact Σsize is NOT derivable from total
   counts alone (the curve is windowed and speed-dependent), so the bench checks two things
   the host tests can't:
   - *Transport exactness:* firmware `g_lvl_size_total` (signed Σ of emitted ±size) ==
     Σ(±`action_step_size`) seen by a bench verifier == applied brightness delta
     (modulo clamping at the 0/254 rails — start mid-range).
   - *Curve bounds sanity:* gain × counts ≤ |Σsize| ≤ gain × accel_max × counts against
     `g_lvl_counts_total`. Exact curve math is proven by the host tests (§8.1).
   Both are decoupled from feel and from sloppy input.
3. **Flood test:** sustained hard spin ≥ 10 s; no reboot, no queue lag (light stops when the
   dial stops). Regression of the earlier buffer-exhaustion class.
4. **Config attrs:** write each via z2m, confirm NVM3 persistence across reboot and immediate
   effect on emitted sizes.
5. **Feel tuning:** cased dial only (earlier bench meta-lesson). The bench validates function
   and curve math, not feel.

## 9. Scope, risks, sequencing

**In scope:** level + CT axes, firmware curve + 0xFC00 runtime config, converter passthrough +
exposes, HA automation swap, verification above. **Out of scope:** emulate-mode behaviour
(unchanged), scenes/holds/toggle, `scene_group` setter, battery/sleep work.

**Risks:**
- 25 APS/s sustained (dual-send @ 80 ms) is below the earlier flood but same order — `emit_window_ms`
  is the live mitigation lever; verify in the flood test.
- The MQTT-trigger retest may confirm the original finding → Path B costs magnitude resolution
  (log-spaced buckets) on the HA path only.
- Sleepy attribute-write latency is a tuning-UX annoyance, documented, not a correctness issue.

**Sequencing:**
1. Firmware: level-axis coalescer + curve with compile-time defaults + instrumentation
   (host tests first).
2. Firmware + converter: 0xFC00 config attrs, NVM3, z2m exposes.
3. MQTT-trigger gate; converter step passthrough; HA automation swap (Path A or B).
4. CT axis mirror (firmware + converter + HA CT branch).
5. Bench verification suite (§8.2–8.4); feel tuning deferred to a cased dial.

## Sources

- Bench session measurements (empirical findings cited by number above).
- `firmware/dial/dial_action.c` @ `8705a7a` (v1 level axis, CT ramp, dual-send).
- `tools/z2m/symfonisk-dial.mjs` and the HA package of the time @ `dcd3870`
  (v1 HA dt-acceleration).

> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# P4 Design — Custom behaviour profile (expanded gesture vocabulary)

**Status:** ◐ SPECCED. Closes the **behaviour** of P4 before P5 (OTA), per a
re-prioritisation. Implementation plan + HIL to follow.
**Scope:** define and implement what **CUSTOM** mode does differently from **EMULATE**, branch the
behaviour layer on `dial_mode_get()`, and finalise the matching z2m converter. EMULATE is corrected
to strict E1744 parity. The expanded vocabulary is tuned for a high-fidelity, smooth dial experience
that pairs cleanly with Home Assistant automations.

---

## 1. Goals & success criteria

1. **Two genuinely distinct profiles.** EMULATE = strict factory E1744 parity (no fabricated
   gestures). CUSTOM = an expanded, smooth, expressive vocabulary. `dial_action.c` branches on
   `dial_mode_get()`.
2. **High-fidelity smooth rotation.** Rotation drives brightness with a *speed-adaptive* response
   (slow turn = fine ramp, fast flick = rapid ramp) while keeping the network frame count low.
3. **Generic, HA-mappable event surface.** Discrete gestures are emitted as **neutral events** whose
   meaning HA chooses per-dial. The firmware bakes in *defaults* (documented, remappable), not global
   semantics.
4. **Zigbee-native where it makes sense.** Use standard clusters (`genLevelCtrl`, `genOnOff`,
   `lightingColorCtrl`, `genScenes`) so each axis can *direct-bind* to real zigbee lights (coordinator
   out of the data path) AND surface as an HA `action`. Only the genuinely-custom holds use a
   manufacturer-specific cluster.
5. **Forward-correct for the current ESPHome reality.** Today the lights are **ESPHome WiFi** lights
   reached via z2m→MQTT→HA (no zigbee direct-bind possible). The firmware output is designed so the
   *same* commands drive (a) today's HA-mediated path and (b) a future direct-bound zigbee path.

**Done when:** on hardware, in CUSTOM mode, each gesture in §4 produces the specified z2m `action`
(verified in the z2m log / MQTT), with rotation feeling smooth and speed-responsive on the real
lights via the HA ramp automation (§7); and in EMULATE mode the behaviour is exactly the strict
table in §3 with **no** colour-temp/hold output. Per-gesture instrumentation counters confirm the
right path fired for the active mode.

---

## 2. Architecture: tiered dual-path, mode-branched

All output flows through the existing **dual-send** (`send_to_bindings()` in `dial_action.c`):
`emberAfSendCommandMulticastToBindings()` (group bindings → direct APS multicast, low latency) +
`emberAfSendCommandUnicastToBindings()` (coordinator → z2m/HA visibility). That self-adapts to
whatever bindings z2m has configured (group, coordinator, both, neither) and is unchanged here.

`dial_action_update()` gains a **mode branch** on `dial_mode_get()`. Gestures fall in three tiers by
how "real" their wire command is:

- **Analog axes** (rotate, hold+turn) → real ZCL cluster commands. Direct-bind a zigbee light
  smoothly *and* z2m auto-publishes a velocity-bearing `action`. This is where "high fidelity" lives.
- **Click + scenes** → real standard cluster commands (`OnOff Toggle`, `genScenes RecallScene`) —
  bindable, with a generic `action` surfaced by our converter.
- **Holds** (hold, click-hold) → a **manufacturer-specific** gesture event (no standard equivalent;
  carries a duration field). Coordinator/HA path only — these have no direct-bind light effect.

**Static descriptor, dynamic behaviour.** The ep1 **output**-cluster list (Simple Descriptor) is a
static **superset**: `genOnOff`, `genLevelCtrl`, `lightingColorCtrl`, `genScenes`, manuf `0xFC00`.
It is identical in both modes; *behaviour* is gated in firmware, not by the descriptor. EMULATE
simply does not use the extra clusters. This is safe for emulate parity: z2m recognises E1744 by
**modelID** (`SYMFONISK Sound Controller`) + manufacturerName, not by the output-cluster set (P3
confirmed functional parity is modelID-driven; remaining fingerprint deltas are cosmetic). A
superset on one endpoint avoids a second-endpoint split.

---

## 3. EMULATE profile (strict E1744 parity)

EMULATE's job is drop-in factory emulation against z2m's **built-in** E1744 converter. It must emit
**exactly** what the stock dial emits — nothing more. The currently-shipped
colour-temp-on-turn-while-held is **not factory behaviour** (factory firmware has no
turn-while-held and no hold action) and is **removed** from this path.

| Gesture | Wire command |
|---|---|
| Rotate CW / CCW | `LevelControl MoveWithOnOff(up)` / `Move(down)`, rate **195** |
| Rotation idle (~`ROTATE_IDLE`) | `LevelControl Stop` |
| Click | `OnOff Toggle` |
| Double | `LevelControl Step up` (step_size 1, transition 0) → E1744 `brightness_step_up` |
| Triple (3+) | `LevelControl Step down` (step_size 1, transition 0) → E1744 `brightness_step_down` |
| Hold / hold+turn | **nothing** (factory has neither) |

This is the existing rotation/click/step logic (already HIL-parity-verified in P3), with hold and
turn-while-held output **suppressed** in this branch.

---

## 4. CUSTOM profile (expanded vocabulary)

| Gesture | Wire frame | Cluster | Converter `action` (+ fields) | Direct-bind effect |
|---|---|---|---|---|
| Rotate CW (up) | `MoveWithOnOff(up, rate=speed)` / `Stop` | genLevelCtrl | `brightness_move_up` + `action_rate`; `brightness_stop` | dims bound light up (on-from-off), speed-scaled |
| Rotate CCW (down) | `Move(down, rate=speed)` / `Stop` | genLevelCtrl | `brightness_move_down` + `action_rate`; `brightness_stop` | dims bound light down, speed-scaled |
| Click | `Toggle` | genOnOff | `toggle` | toggles bound light |
| Hold + turn CW / CCW | `MoveColorTemp(up\|down, rate=speed)` / `StopMoveStep` | lightingColorCtrl | `color_temp_move_up` / `color_temp_move_down` + `action_rate`; `color_temp_stop` | CCT warmer/cooler on bound light |
| Double | `RecallScene(scene_group, 1, transition=0)` | genScenes | `double` + `action_scene: 1` | recalls scene 1 |
| Triple (3+) | `RecallScene(scene_group, idx++ wrap N, transition=0)` | genScenes | `triple` + `action_scene: N` | cycles scenes 1..N |
| Hold start | manuf `gesture(id=HOLD)` | manuf 0xFC00 | `hold` | — |
| Hold release | manuf `gesture(id=HOLD_REL, dur_ms)` | manuf 0xFC00 | `hold_release` + `action_duration` | — |
| Click-hold start | manuf `gesture(id=CLICK_HOLD)` | manuf 0xFC00 | `click_hold` | — |
| Click-hold release | manuf `gesture(id=CLICK_HOLD_REL, dur_ms)` | manuf 0xFC00 | `click_hold_release` + `action_duration` | — |

Up-rotation uses `MoveWithOnOff` (turning up from an off light switches it on — matches EMULATE
`dial_action.c:102-108`); down uses plain `Move` (don't switch an off light on just to dim it).
ColorControl `moveMode` carries warmer(1)/cooler(3); the converter splits it to
`color_temp_move_up`/`color_temp_move_down` so HA keeps direction (it isn't lost as a bare
`color_temp_move`).

### 4.1 Design notes per tier

- **Rotation = brightness** is the primary interaction; see §5 for the speed-adaptive algorithm.
- **Hold+turn = colour temp** is the second analog axis (CCT — most of the house is tunable-white;
  RGB hue/sat is *not* a dial gesture — "no one turns R, G, B at the dial"). The generic `action`
  means HA can remap `color_temp_move` to anything; a direct-bound CCT light gets real colour temp.
  There is **no modal mode-switch** — hold+turn is cleaner than a "shift into CT mode" toggle, and
  there is no second modal needed for CCW.
- **Scenes are zigbee-native + generic.** Both double and triple send `genScenes RecallScene` on the
  wire — direct-bound scene-capable zigbee lights recall/cycle scenes with no HA, and z2m overhears.
  Our converter surfaces a **generic gesture name** (`double`/`triple`) **plus** `action_scene: N` in
  the payload, so HA can trigger on the gesture name or read the index.
  - **`RecallScene` payload = `{groupId, sceneId, transitionTime}`** (per `zap-command.h`). The dial
    must therefore know a **scene group id**. Use a configured `scene_group` (NVM3 key, default
    `0x0000`); it **must equal** the light group the scenes are stored under (the same group used for
    the P-BIND multicast binding). `transitionTime = 0`. If `scene_group` is unset/`0x0000`, the
    direct-bind recall is still emitted (z2m overhears → HA path works), but no zigbee light will
    recall until the group is configured — i.e. **the HA path is independent of `scene_group`; only
    the direct-bind path needs it.**
  - **Triple cycles:** the firmware holds a **volatile** (RAM) scene index, initial `1`, advancing
    `idx = idx % N + 1` per triple with compile-time **N (default 4)**. **Reset rules:** index resets
    to `1` on reboot, on mode switch, and on a **double** (double = "go to favourite/scene 1", which
    also re-bases the cycle). Changing N at build time just changes the wrap.
- **Holds are HA-mapped neutral events.** Their meaning is per-dial user preference (room-off,
  momentary while-held, power-user toggle, "replicate this light's setting to other devices", …).
  The firmware emits distinct, reliable events; **HA chooses the action and target**. "Replicate
  setting" is therefore an HA automation on a chosen event, **not** a firmware gesture — the dial is
  a controller and cannot read a light's state.
- **`hold_release` reports a measured duration**, not pre-bucketed strings. The firmware knows the
  held time precisely (`now − s_t_down_ms`); the converter surfaces it as `action_duration` (ms) and
  HA thresholds it. This mirrors rotation reporting `action_rate` as a value — analog data as
  numbers, not firmware-baked thresholds.

### 4.2 Suppression / disambiguation — precise precedence

`hold` fires at the `T_HOLD_MS` (500 ms) threshold *mid-press*, so it **cannot** be retroactively
suppressed once sent. The press is therefore committed to one of two mutually-exclusive modes by a
**deterministic race on the hold threshold**:

1. **Sustained turn (past `DIR_DEADBAND`) begins BEFORE `T_HOLD_MS`** → the press is a **colour-temp**
   gesture (hold+turn). A per-press latch (`s_ct_latched`) is set; `hold`/`click_hold` **never fire**
   for this press. Colour-temp `Move`/`Stop` runs for the rest of the press; `StopMoveStep` on
   release. No `hold_release`.
2. **`T_HOLD_MS` elapses with no sustained turn** → `hold` (or `click_hold`, §6) fires; the press is
   committed to **HOLD**. Any turning *after* this point is **inert** (no colour-temp, no brightness)
   — the colour-temp axis is only enterable before the hold threshold. `hold_release` (+ duration)
   on release.

Consequence: to get colour-temp you press **and start turning promptly** (within 500 ms); to get a
hold you press **and hold still**. The press→wait→turn edge case yields an inert turn (acceptable,
and learnable). This removes the impossible "suppress an already-sent hold" requirement.

- **Click-hold** (a click immediately followed by a hold) is distinct from a plain hold; it follows
  the **same** precedence (turn-before-threshold → colour-temp; else `click_hold`). See §6.
- Press-jiggle protection: `DIR_DEADBAND` (existing) ensures the mechanical encoder jiggle from
  pressing the knob doesn't count as the "sustained turn" that would route to colour-temp.

---

## 5. Rotation fidelity — speed-adaptive Move/Stop

The model chosen (over fixed-rate Move/Stop, per-detent Step, and HA-computed): **speed-adaptive
Move/Stop**. Rationale — the light (or ESPHome via HA, §7) does the interpolation, so the path stays
smooth and cheap on frames, while the **rate** carries the expressiveness.

Algorithm shape (constants tunable; the model is intentionally swappable for later experimentation):

1. Measure spin speed from encoder counts per tick / short window.
2. Quantise speed into a small set of **rate brackets** (e.g. 3–4 levels) with **hysteresis** so a
   wavering speed doesn't thrash between brackets.
3. On sustained movement past `DIR_DEADBAND`, send `Move(rate = bracket)`. Re-send `Move` **only**
   when the bracket changes or the direction reverses (a new Move supersedes the in-flight Move per
   ZCL). Same-direction same-bracket motion sends **no** new frame.
4. `Stop` after a real idle gap (`ROTATE_IDLE`).

This yields ~1 Move per speed-change + 1 Stop per gesture — a handful of frames even for a long,
speed-varying turn. The identical structure drives `MoveColorTemp` for the hold+turn axis. Existing
tuning constants (`LVL_RATE` becomes the bracket table, `ROTATE_IDLE_MS`, `DIR_DEADBAND`,
`TICK_MS`, `CT_RATE`, CT mired bounds) carry over / extend.

---

## 6. Firmware changes

- **`button.c` / `button.h` — add `CLICK_HOLD` + duration handoff.** Today a click-then-hold resolves
  as a plain `HOLD` (the leading click in the burst is discarded). Add: when the hold threshold trips
  in `BG_PRESSED` with `s_click_burst > 0`, emit `BUTTON_GESTURE_CLICK_HOLD` (+ release) instead of
  `HOLD`. New enum values + counters in `button.h`.
  - **Interface change (required):** the current handoff `dial_action_update(int16_t d, bool held,
    button_gesture_t gesture)` is enum-only and **cannot carry duration** (`s_t_down_ms` is private to
    `button.c`). Replace the enum arg with a small struct, e.g.
    `typedef struct { button_gesture_t type; uint16_t duration_ms; } button_event_t;`
    populated at release (`duration_ms = now − s_t_down_ms`, saturated to `uint16`). `dial_action.c`
    reads `duration_ms` only for the `*_RELEASE` events.
- **`dial_action.c` — mode branch + custom mapping.** Branch on the cached mode (below). EMULATE = §3.
  CUSTOM = §4: speed-adaptive Move/Stop (§5), `genScenes RecallScene` with the wrapping scene-index
  (§4.1) for double/triple, manuf-`0xFC00` `gesture` fills for the holds (id + duration), colour-temp
  on hold+turn with the §4.2 precedence latch. Keep the dual-send. Extend `dial_action_busy()` so the
  scene/CT paths hold the fast tick until settled.
- **Mode cache (required ordering).** `dial_action_update()` runs every active tick; `dial_mode_get()`
  does an NVM3 read — too costly per tick, and reading it lazily risks a stale/late value. Add
  `dial_mode_init_cache()` called **before `button_init()`** in `emberAfMainInitCallback` (so the
  first tick already has the right mode), have `dial_mode_set()` update the cache, and have
  `dial_action.c` read the cached value. Identity application (`dial_mode_apply_identity()`, the
  deferred 250 ms event) stays separate and unchanged.
- **ZAP / `.slcp` — surface clusters on ep1-out (verify the GENERATED descriptor).** Adding
  `lightingColorCtrl` + `genScenes` client entries to the source `.zap` is **not sufficient**: the
  current generated ep1 Simple Descriptor exposes only Basic/Power/Identify/OnOff/Level/OTA even
  though the `.zap` already lists Scenes/ColorControl client entries (`config/zcl/zcl_config.zap`
  vs `build/dial/autogen/zap-config.h`) — command-only client clusters with no attributes get
  dropped from the descriptor by codegen. **Acceptance is the generated `zap-config.h` /
  `endpointZclSimpleDescriptor` actually listing the output clusters**, not the `.zap` having them.
  Document the codegen workaround used (e.g. add a placeholder attribute / force-include) once found.
- **Manufacturer-specific gesture cluster (concrete spec).** Define a client/output manuf cluster
  **`0xFC00`** on ep1 with one command **`gesture` (cmd id `0x00`)**, payload
  **`{ uint8 gesture_id, uint16 duration_ms }`** (`duration_ms = 0` for the start events). Allocate a
  fixed private **manufacturer code `DIAL_MANUF_CODE` (default `0x1037`; since changed to `0x1002` — see [wire protocol](../../reference/wire-protocol.md))** — originally distinct from the
  sample-default `0x1002` baked in `zap-config.h`, which is now the chosen code; the value is arbitrary but **must match** the
  converter's `manufacturerCode`. `gesture_id` enum: `HOLD=1, HOLD_REL=2, CLICK_HOLD=3,
  CLICK_HOLD_REL=4`. Because there is no generated client-side fill for a custom command, the firmware
  builds the frame via `emberAfFillExternalManufacturerSpecificBuffer`. **Argument order matters** —
  per the generated samples (`zap-command.h:1566`, `:12424`) the signature is
  `(frameControl, clusterId, manufacturerCode, commandId, format, …args)`, and `frameControl` must
  include `ZCL_MANUFACTURER_SPECIFIC_MASK`:
  `emberAfFillExternalManufacturerSpecificBuffer(ZCL_CLUSTER_SPECIFIC_COMMAND |
  ZCL_MANUFACTURER_SPECIFIC_MASK | ZCL_FRAME_CONTROL_CLIENT_TO_SERVER, 0xFC00, DIAL_MANUF_CODE, 0x00,
  "uv", gesture_id, duration_ms)`.
  - **Delivery: direct coordinator unicast, NOT the binding walker.** Bindings are per-cluster, so
    `send_to_bindings()` (which filters to the filled command's cluster) would no-op a `0xFC00`
    command unless a `0xFC00`→coordinator binding exists — and §7 only binds the standard clusters.
    These hold events are HA-only (no light side-effect), so after the fill the firmware sends them
    with a **direct unicast to the coordinator** (node `0x0000` — the ZC), bypassing
    `send_to_bindings()`. **Set the APS endpoints explicitly first:** unlike `EMBER_OUTGOING_VIA_BINDING`
    (which populates endpoints from the binding entry, `af-common.c:506`), `EMBER_OUTGOING_DIRECT`
    does **not** infer them, and the fill sets cluster/options only (`client-api.c:193`) — a send with
    an unset `sourceEndpoint` is rejected (`af-common.c:1058`). So:
    `emberAfSetCommandEndpoints(DIAL_ENDPOINT /*1*/, COORDINATOR_ENDPOINT /*1*/);
    emberAfSendCommandUnicast(EMBER_OUTGOING_DIRECT, 0x0000);`
    No `0xFC00` binding is required and the converter still receives them. (The standard-cluster
    gestures continue to use the dual-send binding walker as before.)

---

## 7. z2m converter + Home Assistant

The z2m converter follows the §4 mapping:

- `genLevelCtrl` `commandMove`/`commandMoveWithOnOff`/`commandStop` → `brightness_move_*` /
  `brightness_stop` + `action_rate`.
- `genOnOff` `commandToggle` → `toggle`.
- `lightingColorCtrl` `commandMoveColorTemp` → `color_temp_move_up`/`color_temp_move_down` (split on
  `movemode`: warmer=1→up, cooler=3→down) + `action_rate`; `commandStopMoveStep` → `color_temp_stop`.
- `genScenes` `commandRecall` → generic gesture name (`double` for sceneId 1, `triple` otherwise) +
  `action_scene: <id>`.
- manuf `0xFC00` `gesture` (matched by `manufacturerCode === DIAL_MANUF_CODE` `0x1037` + cmd `0x00`,
  read `gesture_id` + `duration_ms`) → `hold` / `hold_release` / `click_hold` / `click_hold_release`
  (+ `action_duration` from `duration_ms` for the `*_release` ids). A z2m `fromZigbee` handler for a
  manuf command keys on the manufacturer-specific cluster + manufacturerCode.
- `zigbeeModel: ['SYMFONISK Dial Custom']` (must equal the firmware Basic ModelIdentifier set by
  `dial_mode_apply_identity()`); `configure` binds `genOnOff`, `genLevelCtrl`, `genScenes`,
  `lightingColorCtrl` to the coordinator (and the user separately binds the light group). The manuf
  `0xFC00` gestures need **no** binding — the firmware unicasts them straight to the coordinator
  (§6), so they reach z2m's `fromZigbee` regardless of the bind table.

**Default HA meanings** (documented, freely remappable): double = recall favourite scene; triple =
cycle scenes; hold = room-off *or* momentary-while-held; click_hold = power-user toggle (e.g.
bench-lamp power); hold+turn = colour temp; "replicate setting" = an HA automation on a chosen event.

**ESPHome smoothness via HA (today's path):** an HA automation maps `brightness_move_up/down` →
`light.turn_on(transition = <long>)` toward the max/min rail, scaled by `action_rate`, and
`brightness_stop` → halt at current. ESPHome's transition engine interpolates → smooth ramp without
zigbee direct-bind. The same firmware commands direct-bind smoothly once lights are zigbee.

---

## 8. Scope & deferred

**In scope:** the mode branch, the full custom vocabulary, the speed-adaptive rotation, the
`CLICK_HOLD` gesture, the ZAP cluster surfacing (`lightingColorCtrl`, `genScenes`, manuf `0xFC00`),
and the converter rewrite. This **closes P4 behaviour**.

**Deferred / out of scope:** OTA (P5); full low-power re-characterisation under the new gestures
(P-LP — the tick/wake machinery is unchanged); real-light tuning of CCT rate and rotation bracket
constants (a bench task on real lights); RGB hue/sat control (explicitly not a dial gesture).

**Acceptance checks (must pass in P4, even though P-LP is a separate phase):**
1. **Sleepy bind/reinterview window.** Surfacing new ep1-out clusters + binding `genScenes`/
   `lightingColorCtrl` + the CUSTOM re-interview all happen over the air. On a `SLEEPY_END_DEVICE`
   that requires the device to be polling/awake while z2m configures. Verify the CUSTOM
   re-interview **and** the genScenes/colourCtrl group+coordinator binds complete on the (possibly
   sleepy) device — relying on the existing post-mode-switch forced-short-poll window (P-LP). If they
   don't, specify a keep-awake window covering the bind/interview.
2. **EMULATE parity not disturbed by the superset descriptor.** After adding the ColorControl/Scenes/
   manuf output clusters to ep1, **re-interview in EMULATE** and confirm z2m still matches the native
   E1744 converter and rotate/click/step actions still bind/fire. (P3 proved parity with the *smaller*
   descriptor; this re-checks it with the superset.)

**Open for later experimentation (flagged for later):** the rotation control model itself — the
constants and the bracket structure are isolated so an alternative model can be swapped in cheaply.

---

## 9. Dependencies

- P1/P2 (mode flag + identity switch) — done.
- P-BIND (dual-send + group binding) — done; reused unchanged.
- Independent of P5 (OTA) and P-LP (sleepy), which follow.

## Sources

`firmware/dial/dial_action.c`, `button.c`, `dial_mode.c` (current implementation); P3/P-BIND specs +
bench notes (E1744 parity facts, descriptor/binding findings); a converter draft (since
replaced by `deploy/z2m/external_converters/symfonisk-dial.mjs`); ZCL Rev 7.1 (LevelControl Move/Step, ColorControl
MoveColorTemperature, Scenes RecallScene, manufacturer-specific clusters).

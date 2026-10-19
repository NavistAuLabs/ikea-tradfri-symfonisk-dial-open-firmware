# Wire protocol reference

What the dial puts on the Zigbee wire in each mode, and what the Zigbee2MQTT
converter (`deploy/z2m/external_converters/symfonisk-dial.mjs`) publishes from it.
Ground truth is the firmware (`firmware/dial/dial_custom.c`, `dial_emulate.c`,
`dial_action.c`, `dial_config.c`) and the cluster definition
(`tools/zcl/symfonisk-gesture-cluster.xml`). For why the wire looks like this, see
[architecture](../explanation/architecture.md).

## Common

| Item | Value |
|---|---|
| Endpoint | 1 |
| Manufacturer code | `0x1002` (4098) |
| Manufacturer cluster | `0xFC00` (64512), "Symfonisk Gesture" |
| ZCL TSN | wraps at 128, not 256 ([below](#zigbee-stack-behaviour-emberznet)) |
| Mode storage | NVM3; corrupt or missing value → emulate |

The dial runs one of two modes. Each mode presents a different Basic-cluster
identity, so z2m picks a different device definition.

| Mode | Manufacturer name | Model identifier | z2m definition |
|---|---|---|---|
| Emulate (0, default) | `IKEA of Sweden` | `SYMFONISK Sound Controller` | z2m's built-in E1744 |
| Custom (1) | `NavistAuLabs` | `SYMFONISK Dial Custom` | this repo's external converter |

### Switching modes

- **On the device:** hold the back (pair) button and the dial button together for
  4 s. The LED builds up from slow to fast flashing, goes solid at commit, then
  the dial reboots and rejoins.
- **Over the air:** write attribute `0x0008` (`set_mode`, uint8, 0 = emulate,
  1 = custom) on cluster 0xFC00 with manufacturer code 0x1002. The dial
  confirms on the LED and reboots.
  - In custom mode the converter exposes it: `{"set_mode": 0}` on the device's
    `/set` topic.
  - In emulate mode z2m uses the built-in E1744 definition, which has no
    `set_mode` converter, so `{"set_mode":1}` is silently dropped. Use a raw write
    on `<dial>/1/set`:
    `{"write":{"cluster":64512,"payload":{"8":{"value":1,"type":32}},"options":{"manufacturerCode":4098}}}`.
- **After any mode switch, re-interview the device in z2m.** The device record
  keeps the old `model_id` until it is re-interviewed. On a device that moved from
  emulate to custom, also run z2m *Configure* once so genScenes and
  lightingColorCtrl get bound to the coordinator; a re-interview alone does not
  re-bind a known device, and double/triple/hold+turn stay silent until it runs.

## Custom mode

### Frames

| Input | Frame | Destination | Delivery |
|---|---|---|---|
| Rotate | 0xFC00 cmd `0x01` `rotation` {axis = 0 (level), pos} | coordinator (0x0000, ep 1), direct unicast | fire-and-forget (APS retry cleared) |
| Hold + rotate | 0xFC00 cmd `0x01` `rotation` {axis = 1 (CT), pos} | coordinator, direct unicast | fire-and-forget |
| Click | genOnOff `Toggle` | bindings | — |
| Double click | genScenes `RecallScene` {group, scene 1} | bindings | — |
| Triple+ click | genScenes `RecallScene` {group, next scene} | bindings | — |
| Hold (500 ms) | 0xFC00 cmd `0x00` `gesture` {1, 0} | coordinator, direct unicast | APS retry kept |
| Hold release | 0xFC00 cmd `0x00` `gesture` {2, duration_ms} | coordinator, direct unicast | APS retry kept |
| Click then hold | 0xFC00 cmd `0x00` `gesture` {3, 0} | coordinator, direct unicast | APS retry kept |
| Click-hold release | 0xFC00 cmd `0x00` `gesture` {4, duration_ms} | coordinator, direct unicast | APS retry kept |

"Bindings" means the dial offers the frame to both binding walkers: multicast to
group bindings, then unicast to unicast bindings.

Not emitted: genLevelCtrl Step and lightingColorCtrl StepColorTemperature. The
code exists (`level_step_sized`, `ct_step_sized`) but is parked; see
[architecture §3.1](../explanation/architecture.md#31-dial-firmware-this-repo).

### `rotation` (0xFC00 cmd 0x01)

| Field | Type | Meaning |
|---|---|---|
| `axis` | uint8 | 0 = level, 1 = colour temperature |
| `pos` | int16 | running **curved cumulative position** of that axis; wraps |

- One frame per emit window (`emit_window_ms`, wall-clock, default 100 ms) while
  the axis is moving; nothing at rest. Budget ~10–12 frames/s while turning.
- Sign: positive = clockwise = brighter (level) / warmer (CT). (Raw encoder counts
  are negative for clockwise; the firmware flips the sign for the wire.)
- Units: level axis in ZCL level units (0–254 scale); CT axis in mireds. Each
  window's delta is `counts × gain_x16 / 16 × accel`, with the remainder carried.
- `pos` is never reset after boot (not on mode change, not on idle). The receiver
  diffs consecutive positions, so any arriving frame heals all earlier loss.
- Input is direction-filtered before the coalescer (deadband 2, flip traversal 6).
- **Hold + rotate precedence:** if the dial emits on the CT axis before the hold
  timer fires, the press latches to CT and no hold/hold-release gesture is sent.
  If the hold fires first, later turns during that press are inert.

### `gesture` (0xFC00 cmd 0x00)

| Field | Type | Meaning |
|---|---|---|
| `gesture_id` | uint8 | 1 = hold, 2 = hold release, 3 = click-hold, 4 = click-hold release |
| `duration_ms` | uint16 | hold duration; 0 on the start events |

Raw ZCL frame: `05 02 10 <tsn> 00 <gesture_id> <duration lo> <duration hi>`
(frame control 0x05 = cluster-specific, manufacturer-specific, client → server).

Button timing: hold threshold 500 ms; clicks in a burst within 300 ms of each
other.

### Scenes

The scene group is a per-device NVM3 value (default `0x0000`). Double click resets
the cycle and recalls scene 1. Each triple+ click advances the cycle 2 → 3 → 4 →
1 → 2 … (4 scenes) and recalls that scene. The cycle index is volatile: it resets
to 1 on reboot and mode switch.

### Converter output (MQTT)

Published on the dial's z2m device topic.

| Wire | `action` | Other fields |
|---|---|---|
| `rotation` axis 0 | `rotation_level` | `action_position`, `action_seq`, `action_delta` |
| `rotation` axis 1 | `rotation_ct` | `action_position`, `action_seq`, `action_delta` (mireds) |
| Toggle | `toggle` | — |
| RecallScene scene 1 | `double` | `action_scene` |
| RecallScene other scene | `triple` | `action_scene` |
| gesture 1 / 2 / 3 / 4 | `hold` / `hold_release` / `click_hold` / `click_hold_release` | `action_duration` on 2 and 4 |

The converter also decodes genLevelCtrl Step/Move/Stop and lightingColorCtrl
Move/Step/Stop (`brightness_step_up/down`, `brightness_move_up/down`,
`brightness_stop`, `color_temp_*`) for other senders; custom-mode firmware does
not currently send them.

Because the converter maps any scene other than 1 to `triple`, the triple cycle's
wrap back to scene 1 publishes as `double`.

#### Healed delta and the sequence gate

`action_position` is the raw `pos`; `action_seq` is the frame's ZCL TSN.
`action_delta` is the wrap-safe int16 difference from the previous position on
that axis, after a sequence gate (all arithmetic mod 128):

| `(seq − last_seq) mod 128` | Treatment |
|---|---|
| 1 … 32 (forward) | accept: emit the delta, advance state |
| 0, or 97 … 127 (duplicate or stale) | publish without `action_delta`; state untouched |
| 33 … 96 (discontinuity: real gap or reboot) | reseed silently: publish without `action_delta` |

- State is in memory per device. The first frame after a z2m restart seeds and
  carries no delta.
- `action_delta` is omitted when the difference is 0.
- Over a run, the sum of forwarded deltas equals the position difference exactly,
  through any loss: loss shows up as latency, never as error (invariant S6).

### Configuration attributes (cluster 0xFC00, server)

All are manufacturer-specific (code 0x1002). Values persist in NVM3. The firmware
clamps out-of-range writes; a write that would break `accel_c_fast >
accel_c_slow` is rejected and the previous valid value is kept.

| ID | Name | Type | Default | Range | Meaning |
|---|---|---|---|---|---|
| `0x0000` | `lvl_gain_x16` | uint16 | 36 | ≤512 | level units per encoder count, ×16 |
| `0x0001` | `lvl_accel_max_x10` | uint8 | 10 | 10–60 | level speed-accel ceiling, ×10 (10 = flat gain) |
| `0x0002` | `ct_gain_x16` | uint16 | 64 | ≤1024 | mireds per encoder count, ×16 |
| `0x0003` | `ct_accel_max_x10` | uint8 | 20 | 10–60 | CT speed-accel ceiling, ×10 |
| `0x0004` | `accel_c_slow` | uint8 | 2 | ≤10 | counts per window at 1× accel |
| `0x0005` | `accel_c_fast` | uint8 | 6 | ≤20, > `accel_c_slow` | counts per window at max accel |
| `0x0006` | `emit_window_ms` | uint8 | 100 | 30–250 | coalescing window, wall-clock ms |
| `0x0007` | `inject_rotation` | uint32 | — | — | test stimulus, write-only: `(counts & 0xFFFF) << 16 \| duration_ms`; feeds synthetic counts into the input tick |
| `0x0008` | `set_mode` | uint8 | — | 0–1 | mode switch, write-only; reboots |

The defaults are the firmware's (`DIAL_CONFIG_DEFAULTS` in `dial_config.c`). The
cluster XML carries older defaults (56/30/160/20/2/6/80); the firmware overwrites
the attribute store with the persisted values ~250 ms after boot.

The acceleration curve: `accel_x10(c) = 10 + (accel_max_x10 − 10) × clamp(c −
c_slow, 0, c_fast − c_slow) / (c_fast − c_slow)`, where `c` is the window's counts
normalized to one nominal window.

Known limitation: attribute **reads** of 0xFC00 do not get a response in custom
mode (open item, invariant S2). Writes land and are verified behaviourally.

In custom mode the Zigbee2MQTT converter exposes these as numbers on the dial's
page and on `zigbee2mqtt/<dial>/set`, with tighter limits than the firmware:
gains 8 and up, `accel_c_slow` 1–10, `accel_c_fast` 2–20. `set_mode` and
`inject_rotation` are available through `/set` only. The dial is a sleepy
device, so z2m queues a write until the dial next polls; turn the dial to
deliver it at once. Because reads get no reply, z2m shows the value you last
wrote.

## Emulate mode (E1744 wire contract)

Emulate mode's job is the wire: the same external API and events as the stock
E1744, so stock z2m definitions and blueprints work unmodified. Internals
(direction machine, decay, confirm gates) are this project's own.

| Input | Frame | z2m E1744 action |
|---|---|---|
| Rotate clockwise (start or reverse) | genLevelCtrl `MoveWithOnOff` {mode 0 (up), rate 195} | `brightness_move_up` |
| Rotate counter-clockwise (start or reverse) | genLevelCtrl `Move` {mode 1 (down), rate 195, options 0/0} | `brightness_move_down` |
| Rotation stops (105 ms without counts) | genLevelCtrl `Stop` | `brightness_stop` |
| Click | genOnOff `Toggle` | `toggle` |
| Double click | genLevelCtrl `Step` {up, size 1, transition 0} | `brightness_step_up` |
| Triple+ click | genLevelCtrl `Step` {down, size 1, transition 0} | `brightness_step_down` |
| Hold, hold + rotate | nothing (the stock E1744 has neither) | — |

- All frames go to bindings (group multicast, then unicast). Bound directly to a
  group of Zigbee lights, the dial drives them with no coordinator in the data
  path.
- Rate 195 level units/s is constant, like the stock dial: the dial does not
  report hand speed.
- Down uses plain `Move` so an off light is not switched on just to be dimmed.
- Two frames per gesture regardless of spin speed. A new Move supersedes an
  in-flight one, so a reversal is just a new Move.
- Direction: a start or reversal needs sustained counts past a deadband of 3;
  direction memory persists across stops and decays to neutral after ~1.5 s idle.
- The stop debounce is 105 ms, matching the stock dial's measured
  ≤~103 ms Move→Stop cycle
  ([OEM characterization](../explanation/research/oem-characterization.md)).

## OTA identity

| Field | Value |
|---|---|
| Manufacturer code | `0x1002` (4098) — the same code the 0xFC00 cluster uses |
| Image type | `0xD1A1` (53665; private, so no public index can match an IKEA image to the dial) |
| File version | `major<<24 \| minor<<16 \| patch<<8` of `VERSION` |

The converter sets `ota: true`; images are served from a z2m override index
(each GitHub release publishes one). Our bootloader does not enforce signatures, so offering it a stock IKEA
image would flash it and revert the dial. The stock IKEA firmware will not install
our images at all ([stock firmware](stock-firmware.md)).

## Consumer notes

### Zigbee2MQTT

- The dial is a sleepy end device. herdsman only queues requests for it when
  `checkinInterval` is known; the converter sets it with
  `quirkCheckinInterval(300)`. Without it, attribute writes time out after one
  ~10 s attempt. With it they queue and deliver on the next poll or dial activity.
- Custom-cluster attributes must be declared `write: true`, or herdsman rejects
  the write client-side and no frame reaches the dial.
- Converter changes need a z2m restart (`zigbee2mqtt/bridge/request/restart`).
- The converter's `configure` binds genOnOff, genLevelCtrl, genScenes and
  lightingColorCtrl to the coordinator. 0xFC00 is not bound; the dial unicasts it
  to the coordinator directly.
- z2m's HA *event* entity only surfaces recognized action patterns and drops
  custom fields. Raw device-topic MQTT triggers see everything.

### Home Assistant

- A `mode: restart` automation is cancelled by any new trigger **before**
  conditions evaluate, so multi-action sequences are non-atomic under bursty event
  streams. Make event handlers single-write and idempotent.
- `this.context.id` inside a script does not match the context its own
  service-call echoes carry. Attribute self-caused changes with time-based
  blackouts ([M5](../explanation/lessons.md#m5)).
- Service calls cost ~20–30 ms each; HA sustains ~13+ light writes/s.
- An ESPHome light's reported brightness is optimistic (it reports the target at
  command receipt and lags reality by ~100–300 ms). Do not read entity state
  mid-motion and treat it as truth.

<a id="zigbee-stack"></a>
## Zigbee stack behaviour (EmberZNet)

- **EmberZNet wraps the ZCL TSN at 128** (top bit reserved), not 256. Measured
  wraps 126→0 and 127→0. Any TSN arithmetic (dedup, reorder gates) must be mod
  128; a mod-256 gate reads every wrap as a +129/+130 jump and silently drops one
  delta per 128 frames.
- Sustained reliable plus fire-and-forget overload exhausts EmberZNet message
  buffers, which reboots the firmware: 5–12 s with no radio.
- The first transmission after waking from EM2 is often lost at the MAC. APS
  retries of the same frame are deduplicated by the coordinator.

<a id="radio"></a>
## Radio measurements (bench)

- Fire-and-forget: ~30% bursty MAC loss during motion; dead holes of 0.5–1.5 s
  every ~3 s under load; ~7% of frames reordered on the wire. Loss varies 0–45%
  from run to run.
- APS-ACK (reliable) at sustained rotation rates saturates (~42% of submissions
  accepted). Reliable frames were seen delivered 2–4 times (late APS retries at
  +2.5 and +4.5 s slip past coordinator dedup).
- Radio traffic is a budget: state the worst-case frame rate before adding any
  frame class. Custom mode's budget is ~10–12 fire-and-forget frames/s while
  turning, zero at rest.

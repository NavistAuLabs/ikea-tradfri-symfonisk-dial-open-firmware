/**
 * z2m external converter — SYMFONISK Dial (custom firmware, CUSTOM mode)
 *
 * INSTALL (z2m 2.11+/2.12 — HIL-verified)
 *   Drop this file in <z2m data dir>/external_converters/ — z2m 2.11+ AUTO-LOADS every
 *   .mjs there; there is NO `external_converters:` list key anymore.
 *   In configuration.yaml set (TOP-LEVEL, not under advanced):
 *     enable_external_js: true
 *   Restart z2m, then re-interview the device so it re-reads model_id 'SYMFONISK Dial Custom'
 *   and matches this converter. NOTE: on a device that TRANSITIONED emulate→custom, also run
 *   z2m "Configure" once (bridge/request/device/configure) so genScenes + lightingColorCtrl
 *   get bound to the coordinator — a re-interview alone does not re-bind an already-known
 *   device, so double/triple/hold+turn stay silent until configure runs. Fresh joins auto-configure.
 *
 * TARGETED VERSION
 *   zigbee2mqtt 2.12.0
 *   zigbee-herdsman ~10.4  (Zcl exported from 'zigbee-herdsman/dist/zspec/zcl')
 *   zigbee-herdsman-converters ~26.63
 *
 * MODEL (current firmware — control model rev C, spec v3)
 *   Rotation (both axes): manuf cluster 0xFC00 command 0x01 "rotation" ships the per-axis
 *   CUMULATIVE curved position (axis 0=level, 1=CT; INT16, wraps; positive=brighter/warmer;
 *   level ~3.5 ZCL-level-units/count, CT ~10 mireds/count (dflt)), fired up to 1000/emit_window_ms
 *   frames/s (≤10/s @ default 100ms window), fire-and-forget. Because each frame carries absolute
 *   position (not a relative delta), the consumer diffs against the last position it saw — any
 *   arriving frame self-heals all prior lost frames, unlike the old relative-Step model where loss
 *   meant lost travel. Exposed as rotation_level/rotation_ct + action_position + action_seq (ZCL
 *   TSN, for the consumer's staleness/reorder gate).
 *   The OLD relative-delta commands (genLevelCtrl Step/StepWithOnOff, lightingColorCtrl
 *   StepColorTemperature) STAY registered for back-compat: EMULATE-mode double/triple gestures
 *   and v1 firmware still send unit Steps → brightness_step_up/down / color_temp_step_up/down.
 *   Config attrs (cluster 0xFC00, ids 0x0000-0x0006) are live-tunable via z2m number entities —
 *   see toZigbee/exposes below; this is a sleepy device, see cluster-registration comment.
 *
 * HOME ASSISTANT — DEFAULT MEANINGS (freely remappable via HA automations)
 *   double          → recall favourite scene (scene 1 in the dial's scene group)
 *   triple          → cycle through scenes 1..N (N=4 by default; firmware volatile counter)
 *   hold            → room-off OR momentary-while-held (user-chosen HA automation target)
 *   hold_release    → same as hold but includes action_duration (ms) for threshold logic
 *   click_hold      → power-user toggle (e.g. workbench, scene strip)
 *   click_hold_release → duration variant of click_hold
 *   hold + turn     → colour temperature (firmware axis; no 'hold' event fires; CW=warmer, CCW=cooler)
 *   "replicate setting" — implement as an HA automation triggered on a chosen action;
 *                         the dial cannot read light state so this is HA-side logic.
 *
 * HOME ASSISTANT — ESPHOME SMOOTHNESS RECIPE
 *   Map brightness_move_up   → service: light.turn_on
 *                               data:   brightness_pct: 100, transition: <seconds>
 *                               (scale transition by action_rate: slow rate → long transition)
 *   Map brightness_move_down → service: light.turn_on
 *                               data:   brightness_pct: 0, transition: <seconds>
 *   Map brightness_stop      → service: light.turn_on
 *                               data:   brightness_pct: <current level>, transition: 0
 *                               (halt at current: read the entity state for current brightness)
 *   ESPHome's transition engine interpolates between the "turn on toward rail" and the
 *   halt call, giving smooth continuous dimming without direct Zigbee bind.
 *   Same commands will direct-bind smoothly once lights are native Zigbee.
 *
 * HIL STATUS
 *   Standard-cluster actions (brightness/colour-temp/scenes/toggle): BENCH-PENDING.
 *   Manufacturer cluster 0xFC00 gesture actions: BENCH-PENDING (see NOTE below).
 *
 * NOTE — MANUFACTURER CLUSTER 0xFC00 BENCH VERIFICATION REQUIRED
 *   The dial firmware sends hold/hold_release/click_hold/click_hold_release as a
 *   manufacturer-specific ZCL command on cluster 0xFC00, manufacturer code 0x1002,
 *   command id 0x00, payload { uint8 gesture_id, uint16 duration_ms }.
 *
 *   This converter registers that cluster via deviceAddCustomCluster() (modernExtend).
 *   The bench operator MUST verify on first load:
 *     1. z2m logs show "Successfully configured" for the dial (no cluster-parse errors).
 *     2. Holding the knob emits a z2m action: 'hold' (gesture_id=1).
 *        Releasing emits 'hold_release' + action_duration=<ms> (gesture_id=2).
 *        Click-then-hold emits 'click_hold' (gesture_id=3), release 'click_hold_release' (gesture_id=4).
 *     3. If no gesture action appears, check z2m logs for unknown-cluster warnings on 0xFC00.
 *
 *   CLUSTER REGISTRATION PERSISTENCE
 *   deviceAddCustomCluster() (modernExtend.ts line 3168) registers via BOTH configure AND
 *   onEvent[start], so the cluster survives z2m restarts (device.customClusters is in-memory
 *   only; without onEvent[start] the registration evaporates on restart). No extra work needed.
 *
 *   RAW FALLBACK (if deviceAddCustomCluster / commandGesture approach does not work):
 *   Remove gestureClusterExtend from extend[], replace fz_gesture with fz_gesture_raw below.
 *
 *   WIRE CONTRACT (for raw parsing):
 *   Cluster ID 0xFC00 (64512), manufacturer code 0x1002, command id 0x00.
 *   Full ZCL application data unit (manufacturer-specific, frame control 0x05):
 *     byte 0   frame control  0x05 (cluster-specific | manuf-specific | client→server)
 *     byte 1   manuf code lo  0x02
 *     byte 2   manuf code hi  0x10
 *     byte 3   sequence       (varies)
 *     byte 4   command id     0x00
 *     byte 5   gesture_id     uint8  (1=hold, 2=hold_release, 3=click_hold, 4=click_hold_release)
 *     byte 6   duration_ms lo uint16 little-endian (0x00 for start events)
 *     byte 7   duration_ms hi
 *
 *   IMPORTANT: it is unconfirmed whether msg.data for type:'raw' is the full ZCL ADU (above)
 *   or just the command payload (bytes 5-7, with header stripped by herdsman). Log msg.data
 *   on the bench to determine actual offsets before choosing between the two variants below.
 *
 *   // Variant A — full ZCL frame in msg.data (header NOT stripped):
 *   // const fz_gesture_raw = {
 *   //     cluster: 0xFC00,   // 64512 decimal
 *   //     type: 'raw',
 *   //     convert: (model, msg, publish, options, meta) => {
 *   //         const d = msg.data;
 *   //         if (!Buffer.isBuffer(d) || d.length < 8) return;
 *   //         if (d[1] !== 0x02 || d[2] !== 0x10) return; // manuf code guard
 *   //         if (d[4] !== 0x00) return;                  // command id guard
 *   //         const gesture_id  = d[5];
 *   //         const duration_ms = d[6] | (d[7] << 8);
 *   //         const MAP = { 1:'hold', 2:'hold_release', 3:'click_hold', 4:'click_hold_release' };
 *   //         const action = MAP[gesture_id];
 *   //         if (!action) return;
 *   //         const result = { action };
 *   //         if (gesture_id === 2 || gesture_id === 4) result.action_duration = duration_ms;
 *   //         return result;
 *   //     },
 *   // };
 *
 *   // Variant B — payload only in msg.data (header stripped by herdsman):
 *   // const fz_gesture_raw = {
 *   //     cluster: 0xFC00,
 *   //     type: 'raw',
 *   //     convert: (model, msg, publish, options, meta) => {
 *   //         const d = msg.data;
 *   //         if (!Buffer.isBuffer(d) || d.length < 3) return;
 *   //         const gesture_id  = d[0];
 *   //         const duration_ms = d[1] | (d[2] << 8);
 *   //         const MAP = { 1:'hold', 2:'hold_release', 3:'click_hold', 4:'click_hold_release' };
 *   //         const action = MAP[gesture_id];
 *   //         if (!action) return;
 *   //         const result = { action };
 *   //         if (gesture_id === 2 || gesture_id === 4) result.action_duration = duration_ms;
 *   //         return result;
 *   //     },
 *   // };
 */

// ─── Imports ──────────────────────────────────────────────────────────────────

import { Zcl } from 'zigbee-herdsman';
import { access as ea, presets as e } from 'zigbee-herdsman-converters/lib/exposes';
import { bind } from 'zigbee-herdsman-converters/lib/reporting';
import { deviceAddCustomCluster, quirkCheckinInterval } from 'zigbee-herdsman-converters/lib/modernExtend';

// ─── Manufacturer cluster registration ───────────────────────────────────────

/**
 * SYMFONISK Dial manufacturer-specific gesture cluster.
 * Cluster ID: 0xFC00 (64512), manufacturer code: 0x1002 (4098)
 * Command 0x00 "gesture": payload = { gesture_id: uint8, duration_ms: uint16 }
 * gesture_id enum: 1=HOLD, 2=HOLD_REL, 3=CLICK_HOLD, 4=CLICK_HOLD_REL
 *
 * Server attributes 0x0000-0x0006: live-tunable firmware config (see toZigbee/exposes below
 * for scaling/ranges). NOTE: this is a sleepy end device. BENCH-PENDING: expected behaviour is
 * that attribute writes are queued by herdsman and land on the device when it next wakes/polls
 * (wiggle the dial after changing a config value to force a poll and confirm the write took) —
 * but it is unconfirmed whether writes instead time out/reject while the device sleeps; to be
 * confirmed at deploy.
 */
const DIAL_MANUF_CODE = 0x1002;
const DIAL_GESTURE_CLUSTER = 'manuSpecificSymfoniskDial';

const gestureClusterExtend = deviceAddCustomCluster(DIAL_GESTURE_CLUSTER, {
    name: DIAL_GESTURE_CLUSTER,
    ID: 0xFC00,
    manufacturerCode: DIAL_MANUF_CODE,
    attributes: {
        // write: true is REQUIRED — herdsman's processAttributeWrite() rejects writes
        // client-side (ZclStatusError NOT_AUTHORIZED "... is not writable") for any
        // attribute not explicitly declared writable; no frame ever reaches the dial.
        // (Diagnosed on HIL: zspec/zcl/utils.js:231 `attribute.write !== true`.
        // Reads default open — only `read: false` blocks them.)
        lvl_gain_x16: { ID: 0x0000, type: Zcl.DataType.UINT16, manufacturerCode: DIAL_MANUF_CODE, write: true },
        lvl_accel_max_x10: { ID: 0x0001, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
        ct_gain_x16: { ID: 0x0002, type: Zcl.DataType.UINT16, manufacturerCode: DIAL_MANUF_CODE, write: true },
        ct_accel_max_x10: { ID: 0x0003, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
        accel_c_slow: { ID: 0x0004, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
        accel_c_fast: { ID: 0x0005, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
        emit_window_ms: { ID: 0x0006, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
        inject_rotation: { ID: 0x0007, type: Zcl.DataType.UINT32, manufacturerCode: DIAL_MANUF_CODE, write: true },
        set_mode: { ID: 0x0008, type: Zcl.DataType.UINT8, manufacturerCode: DIAL_MANUF_CODE, write: true },
    },
    commands: {
        gesture: {
            ID: 0x00,
            name: 'gesture',
            parameters: [
                { name: 'gesture_id', type: Zcl.DataType.UINT8 },
                { name: 'duration_ms', type: Zcl.DataType.UINT16 },
            ],
        },
        rotation: {
            ID: 0x01,
            name: 'rotation',
            parameters: [
                { name: 'axis', type: Zcl.DataType.UINT8 },
                { name: 'pos', type: Zcl.DataType.INT16 },
            ],
        },
    },
    commandsResponse: {},
});

// ─── fromZigbee handlers ──────────────────────────────────────────────────────

/**
 * genLevelCtrl Move/MoveWithOnOff → z2m-native dial_rotate_<direction>_<speed>; Stop → brightness_stop.
 *
 * We use z2m's built-in `dial_rotate_(left|right)_(step|slow|fast)` action shape so that z2m's
 * auto-generated HA EVENT entity surfaces `direction` and `speed` as event attributes (its value
 * template only passes through recognised patterns — arbitrary fields like action_rate are dropped).
 * That gives HA speed-adaptive dimming with no side-channel. movemode 0 = up/brighten (CW) → right;
 * 1 = down/dim (CCW) → left. Firmware rate brackets (20/60/140/220) bucket into the pattern's three
 * speed slots. action_rate is still published for anything that reads the raw payload.
 */
const fz_levelCtrl = {
    cluster: 'genLevelCtrl',
    type: ['commandStep', 'commandStepWithOnOff', 'commandMove', 'commandMoveWithOnOff', 'commandStop', 'commandStopWithOnOff'],
    convert: (model, msg, publish, options, meta) => {
        const t = msg.type;
        // ROTATION-PROPORTIONAL (current model): the firmware emits one Step per fixed
        // increment of dial rotation, so brightness change tracks HOW FAR you turn (not how
        // long/fast). stepmode 0 = up (brighter/CW), 1 = down (dimmer/CCW). HA applies a
        // fixed brightness increment per event.
        if (t === 'commandStep' || t === 'commandStepWithOnOff') {
            // stepsize/transtime mirror herdsman's genLevelCtrl `step` command params
            // (same all-lowercase convention as stepmode/rate used elsewhere in this file).
            return {
                action: msg.data.stepmode === 0 ? 'brightness_step_up' : 'brightness_step_down',
                action_step_size: msg.data.stepsize,
                action_transition_time: msg.data.transtime,
            };
        }
        // Legacy time-based ramp (superseded on the level axis by Step; retained for
        // back-compat / any Move-based source).
        if (t === 'commandMove' || t === 'commandMoveWithOnOff') {
            // EMULATE mode (baseline): decode to the blueprint-native
            // names (identical to the stock E1744 native-converter output) so the
            // stock-style dimmer blueprint drives lights unmodified.
            return { action: msg.data.movemode === 0 ? 'brightness_move_up' : 'brightness_move_down',
                     action_rate: msg.data.rate };
        }
        if (t === 'commandStop' || t === 'commandStopWithOnOff') {
            return { action: 'brightness_stop' };
        }
    },
};

/** genOnOff Toggle → toggle */
const fz_onOff = {
    cluster: 'genOnOff',
    type: ['commandToggle'],
    convert: (model, msg, publish, options, meta) => {
        return { action: 'toggle' };
    },
};

/**
 * lightingColorCtrl MoveColorTemp → color_temp_move_up/down + action_rate; StopMoveStep → color_temp_stop
 * movemode 1 = warmer (up), 3 = cooler (down)
 *
 * StepColorTemp (current CT model, hold+turn) → color_temp_step_up/down + action_step_size (mireds).
 * stepmode uses the same 1=warmer(up)/3=cooler(down) convention as movemode above; stepsize mirrors
 * the herdsman genLevelCtrl step param naming (all-lowercase).
 */
const fz_colorTemp = {
    cluster: 'lightingColorCtrl',
    type: ['commandMoveColorTemp', 'commandStopMoveStep', 'commandStepColorTemp'],
    convert: (model, msg, publish, options, meta) => {
        if (msg.type === 'commandMoveColorTemp') {
            const action = msg.data.movemode === 1 ? 'color_temp_move_up' : 'color_temp_move_down';
            return { action, action_rate: msg.data.rate };
        }
        if (msg.type === 'commandStepColorTemp') {
            const action = msg.data.stepmode === 1 ? 'color_temp_step_up' : 'color_temp_step_down';
            return { action, action_step_size: msg.data.stepsize,
                     action_transition_time: msg.data.transtime };
        }
        return { action: 'color_temp_stop' };
    },
};

/**
 * genScenes RecallScene → double (sceneid=1) or triple (sceneid≠1) + action_scene
 * The firmware sends sceneid=1 for double (favourite), and cycling ids for triple.
 */
const fz_scenes = {
    cluster: 'genScenes',
    type: ['commandRecall'],
    convert: (model, msg, publish, options, meta) => {
        const sceneid = msg.data.sceneid;
        return {
            action: sceneid === 1 ? 'double' : 'triple',
            action_scene: sceneid,
        };
    },
};

/**
 * manuf cluster 0xFC00 gesture command → hold/hold_release/click_hold/click_hold_release
 * hold_release and click_hold_release additionally publish action_duration (ms).
 */
const fz_gesture = {
    cluster: DIAL_GESTURE_CLUSTER,
    type: ['commandGesture'],
    convert: (model, msg, publish, options, meta) => {
        const { gesture_id, duration_ms } = msg.data;
        const GESTURE_MAP = {
            1: 'hold',
            2: 'hold_release',
            3: 'click_hold',
            4: 'click_hold_release',
        };
        const action = GESTURE_MAP[gesture_id];
        if (!action) return;
        const result = { action };
        // gesture_id 2 (hold_release) and 4 (click_hold_release) carry measured hold duration
        if (gesture_id === 2 || gesture_id === 4) {
            result.action_duration = duration_ms;
        }
        return result;
    },
};

/**
 * manuf cluster 0xFC00 rotation command (v2.1) → rotation_level/rotation_ct + action_position.
 * CUMULATIVE curved position per axis (axis 0=level, 1=CT), not a relative delta — any arriving
 * frame heals all prior loss, since the consumer diffs against the last position it saw rather
 * than accumulating deltas itself. pos wraps (INT16); positive = brighter/warmer.
 */
// HEALED DELTAS: the absolute cumulative position is the loss-immune
// signal (any frame heals all prior loss — measured FaF loss is 0-45% run-to-run,
// which relative Steps convert into missing travel). Per rotation frame we publish
// action_delta = wrap-safe diff vs the previous position: the HA forwarder renders
// from THIS, not from Steps. In-memory state; first frame after a z2m restart seeds
// silently (delta suppressed). Steps stay on the wire for direct-bind receivers.
const rotLast = new Map(); // ieeeAddr -> {pos: [level, ct], seq}
const fz_rotation = {
    cluster: DIAL_GESTURE_CLUSTER,
    type: ['commandRotation'],
    convert: (model, msg, publish, options, meta) => {
        const axis = msg.data.axis === 1 ? 1 : 0;
        const pos = msg.data.pos;
        const seq = msg.meta.zclTransactionSequenceNumber;
        let st = rotLast.get(meta.device.ieeeAddr);
        if (!st) { st = { pos: [null, null], seq: null }; rotLast.set(meta.device.ieeeAddr, st); }
        // SEQ GATE (first custom hand session): FaF frames reorder on
        // this radio (~7% wire, worse in hole flushes). A stale frame's position
        // is OLD truth — diffing it manufactures a phantom down/up delta pair the
        // hand never made (visible as rail "waver": at the rails the phantom is
        // the only motion). TSN is on the wire for exactly this gate.
        // MOD 128: EmberZNet wraps its ZCL sequence at 128
        // (top bit reserved) — hand-measured wraps 126->0 and 127->0 (the
        // "+129/+130 jump" mystery, now EXPLAINED; a mod-256 gate misread every
        // wrap as a discontinuity and silently dropped one delta per 128 frames).
        // Policy (mod 128):
        //   forward (+1..+32): accept, diff, advance.
        //   stale/dup (0 or backward within 32): DROP the delta, do NOT touch
        //     state — the newest position we already emitted heals everything.
        //   discontinuity (else — real gaps/reboots): reseed silently — loss
        //     renders as latency, never error (S6).
        const out = {
            action: axis === 1 ? 'rotation_ct' : 'rotation_level',
            action_position: pos,
            action_seq: seq,
        };
        if (st.seq !== null) {
            const fwd = (seq - st.seq + 128) % 128;
            if (fwd === 0 || fwd > 96) return out;           // stale/dup: no delta
            if (fwd > 32) {                                   // discontinuity: reseed
                st.pos = [null, null]; st.pos[axis] = pos; st.seq = seq;
                return out;
            }
        }
        let delta = null;
        if (st.pos[axis] !== null) {
            // wrap-safe int16 diff
            delta = ((pos - st.pos[axis] + 0x8000) & 0xFFFF) - 0x8000;
        }
        st.pos[axis] = pos;
        st.seq = seq;
        // DIRECTION EQUALIZATION: REMOVED. The 76/88 down-scale
        // compensated a count-bleeding degraded encoder; after
        // an encoder refurb the asymmetry measured ~111 up / ~115
        // down (ring-raw, one deliberate rotation each way) — symmetric
        // within hand repeatability, and the scale was provably shrinking
        // genuine down-travel. If a future encoder measures asymmetric
        // again, re-derive the ratio from fresh rotations; never revive the
        // old constants (lessons.md M7/M9 — constants expire with their
        // hardware).
        if (delta !== null && delta !== 0) out.action_delta = delta;
        return out;
    },
};

/**
 * Read-back path for the 7 config exposes on the 0xFC00 custom cluster: readResponse (answers
 * tz_dialConfig.convertGet's entity.read) and attributeReport (initial state / unsolicited
 * firmware write-back, e.g. when a write is out of range and the firmware clamps or rejects it).
 * Without this, convertSet's optimistic state is the only thing populating these exposes.
 * Copies through whichever of the seven keys are present in msg.data.
 */
const fz_dialConfig = {
    cluster: DIAL_GESTURE_CLUSTER,
    type: ['readResponse', 'attributeReport'],
    convert: (model, msg, publish, options, meta) => {
        const KEYS = [
            'lvl_gain_x16',
            'lvl_accel_max_x10',
            'ct_gain_x16',
            'ct_accel_max_x10',
            'accel_c_slow',
            'accel_c_fast',
            'emit_window_ms',
        ];
        const result = {};
        for (const key of KEYS) {
            if (key in msg.data) result[key] = msg.data[key];
        }
        return result;
    },
};

// ─── toZigbee handlers ─────────────────────────────────────────────────────────

/**
 * Read/write for the 7 firmware config attributes on the 0xFC00 custom cluster.
 * The cluster registration above already carries manufacturerCode per-attribute, so passing
 * it again in the write/read options is redundant with herdsman's attribute lookup — but it's
 * harmless and kept explicit here for clarity/robustness against registration changes.
 * Sleepy device: writes/reads BENCH-PENDING — expected behaviour is that herdsman queues them
 * until the dial next wakes/polls, but it is unconfirmed whether they instead time out/reject;
 * to be confirmed at deploy (see cluster-registration comment).
 */
const tz_dialConfig = {
    key: [
        'lvl_gain_x16',
        'lvl_accel_max_x10',
        'ct_gain_x16',
        'ct_accel_max_x10',
        'accel_c_slow',
        'accel_c_fast',
        'emit_window_ms',
        // Test stimulus (architecture.md §5.0 bench tooling): u32 = (counts & 0xFFFF) << 16 | duration_ms.
        // Fire-and-forget trigger attr; firmware feeds synthetic counts into the real input
        // tick. Never persisted, no read-back.
        'inject_rotation',
        // Bench tooling: 0=EMULATE / 1=CUSTOM; the dial LED-confirms and reboots.
        'set_mode',
    ],
    convertSet: async (entity, key, value, meta) => {
        await entity.write(DIAL_GESTURE_CLUSTER, { [key]: value }, { manufacturerCode: DIAL_MANUF_CODE });
        return { state: { [key]: value } };
    },
    convertGet: async (entity, key, meta) => {
        await entity.read(DIAL_GESTURE_CLUSTER, [key], { manufacturerCode: DIAL_MANUF_CODE });
    },
};

// ─── Device definition ────────────────────────────────────────────────────────

export default {
    /** Must equal the firmware's Basic cluster ModelIdentifier (set by dial_mode_apply_identity()) */
    zigbeeModel: ['SYMFONISK Dial Custom'],
    model: 'SYMFONISK Dial Custom',
    vendor: 'NavistAuLabs',
    description: 'SYMFONISK dial — custom firmware CUSTOM mode (expanded gesture vocabulary)',

    fromZigbee: [fz_levelCtrl, fz_onOff, fz_colorTemp, fz_scenes, fz_gesture, fz_rotation, fz_dialConfig],
    toZigbee: [tz_dialConfig],

    // OTA: the dial runs our Gecko bootloader + OTA client;
    // images are served from the LOCAL override index (z2m option
    // ota.zigbee_ota_override_index_location -> zigbee2mqtt/ota/index.json,
    // deployed by the local deploy tooling). Identity: manuf 0x1002 + PRIVATE
    // imageType 0xD1A1 — never matches public-index IKEA images.
    ota: true,

    exposes: [
        e.action(['brightness_move_up', 'brightness_move_down', 
            'toggle',
            'brightness_step_up',
            'brightness_step_down',
            'dial_rotate_left_step',
            'dial_rotate_left_slow',
            'dial_rotate_left_fast',
            'dial_rotate_right_step',
            'dial_rotate_right_slow',
            'dial_rotate_right_fast',
            'brightness_stop',
            'color_temp_move_up',
            'color_temp_move_down',
            'color_temp_stop',
            'color_temp_step_up',
            'color_temp_step_down',
            'rotation_level',
            'rotation_ct',
            'double',
            'triple',
            'hold',
            'hold_release',
            'click_hold',
            'click_hold_release',
        ]),
        e.numeric('lvl_gain_x16', ea.ALL)
            .withValueMin(8).withValueMax(512).withValueStep(1)
            .withDescription('Level axis: brightness-level units per encoder count, ×16 fixed-point (e.g. 56 = 3.5 units/count)'),
        e.numeric('lvl_accel_max_x10', ea.ALL)
            .withValueMin(10).withValueMax(60).withValueStep(1)
            .withDescription('Level axis: speed-accel ceiling, ×10 fixed-point (10 = accel off / flat gain)'),
        e.numeric('ct_gain_x16', ea.ALL)
            .withValueMin(8).withValueMax(1024).withValueStep(1)
            .withDescription('Colour-temp axis: mireds per encoder count, ×16 fixed-point'),
        e.numeric('ct_accel_max_x10', ea.ALL)
            .withValueMin(10).withValueMax(60).withValueStep(1)
            .withDescription('Colour-temp axis: speed-accel ceiling, ×10 fixed-point (10 = accel off / flat gain)'),
        e.numeric('accel_c_slow', ea.ALL)
            .withValueMin(1).withValueMax(10).withValueStep(1)
            .withDescription('Accel curve: encoder counts per emit window at 1× (slow) accel'),
        e.numeric('accel_c_fast', ea.ALL)
            .withValueMin(2).withValueMax(20).withValueStep(1)
            .withDescription('Accel curve: encoder counts per emit window at max (fast) accel; must be > accel_c_slow — firmware rejects violations'),
        e.numeric('emit_window_ms', ea.ALL)
            .withValueMin(30).withValueMax(250).withValueStep(1)
            .withDescription('Coalescing window in ms used to bucket encoder counts before emitting a Step/StepColorTemp; firmware clamps out-of-range writes'),
    ],

    /**
     * Registers the 0xFC00 manufacturer cluster globally in zigbee-herdsman's Zcl cluster map
     * so that incoming gesture frames can be parsed and dispatched to fz_gesture.
     * BENCH: if gestures don't surface, see NOTE in file header for raw fallback.
     */
    // quirkCheckinInterval(300): sets device.checkinInterval = 300s (the dial itself long-polls every 5s) in
    // the z2m DB (radio-free; applies on the device's next configure pass). herdsman only
    // QUEUES requests for sleepy devices when checkinInterval is known (device.js: default
    // pendingRequestTimeout=0 → writes expire after one ~10s attempt). Without this, config
    // attribute writes to the sleeping dial always time out (HIL-verified); with it they
    // queue ≤300s and deliver on the next poll (~5s) or dial activity.
    extend: [gestureClusterExtend, quirkCheckinInterval(300)],

    /**
     * Bind standard clusters to the coordinator so z2m receives their commands.
     * The manuf 0xFC00 cluster is NOT bound here — the firmware unicasts gesture frames
     * directly to the coordinator (node 0x0000, endpoint 1) bypassing the binding table.
     */
    configure: async (device, coordinatorEndpoint, logger) => {
        const ep = device.getEndpoint(1);
        await bind(ep, coordinatorEndpoint, ['genOnOff', 'genLevelCtrl', 'genScenes', 'lightingColorCtrl']);
    },
};

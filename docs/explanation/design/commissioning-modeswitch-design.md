> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# P1+P2 Design — Commissioning + Mode-Switch UX + Modal Infrastructure

**Status:** approved design. Next: implementation plan.
**Scope:** the input/commissioning/LED layer + the dual-profile (emulate/custom) switching
mechanism. The *exact* emulate and custom fingerprints/behaviour are downstream (P3 emulate
parity, P4 custom expansion); this spec delivers the **mechanism**, not the profile content.

---

## 1. Goals & success criteria

1. **Strip the obsolete 2-press flash mode** (superseded by `tools/flash-reset.sh`).
2. **Robust network commissioning** on the back button (PB12) — fix the fragile/overloaded
   4-press: trigger on **≥4 presses**, no 2-press collision, clear state→LED.
3. **Mode toggle** (emulate ↔ custom) via a deliberate two-button combo, persisted in NVM3,
   that **stays joined** (no network re-pair) and only needs a z2m re-interview.
4. **A state→LED language** that fixes the "LED lies" ambiguity (off ≠ both joined and unpaired).
5. **Modal boot**: read the NVM3 mode flag and report the matching identity.

**Done when:** on hardware — 2-press does nothing; a ≥4-press pairs (unjoined) or resets+re-pairs
(joined); the combo flips the NVM3 flag with the specified LED sequence, reboots, auto-rejoins, and
z2m re-interviews to the new identity; every LED state is visually distinct. Verified via halt-read
counters + z2m `bridge/logging`.

---

## 2. Buttons & gesture map

| Button | Role |
|---|---|
| **PB12** (back) | admin: network commission/reset |
| **PB13** (dial press) | normal functions (click/double/multi/hold/hold-release) + combo partner |
| encoder PA0/PA1 | rotation (unchanged) |

- **≥4 rapid presses of PB12 → network commission/reset.**
  - Unjoined → `emberAfPluginNetworkSteeringStart()` (pair).
  - Joined → reset **and** re-pair in one gesture (OEM "4-press reset"): leave, then re-steer from the
    leave-complete path — handled by the §2a state machine (async, status-checked, single-flight).
  - **Detection consumes ISR edge counts, not sampled level.** The 15 ms tick can miss a press/release
    that falls entirely between ticks (this caused the rapid-press misses we saw). So the gesture
    machine reads the **delta of `button_pair_press_count`** (incremented in the pure PB12 ISR on each
    falling edge) in main context, timestamps bursts, and fires when a burst reaches **≥4** within the
    settle window. "≥4" (not exactly 4) removes the 3/5 = nothing fragility. **Debounce:** qualify each
    accepted press in tick context — require a release between presses and a ~30–50 ms minimum
    inter-press interval (the GPIO input filter is not a mechanical debounce) so contact bounce can't
    inflate the count.
- **Hold PB12 + PB13 together for 4 s → toggle mode** (identity, NOT network). See §4.
- **Removed:** the 2-press `flash_mode` path and all of `flash_mode_enter/exit`, the EM1 requirement,
  `emberStackPowerDown()` hold, `FLASH_CLICKS`, and the `s_flash_*` state in `button.c`.

The pure-ISR / periodic-tick architecture is unchanged (raw GPIO ISRs only set state + counters; the
15 ms tick runs the gesture machine and calls the commissioning / mode APIs from non-ISR context —
required, per the documented "no event-framework calls from a raw GPIOINT ISR" fault).

### 2a. Commissioning state machine (handles async + gates mode-switch)

Replace the bare `commissioning` boolean with an explicit state, since the mode-switch gate and the
async leave/steer need more than a 2-state flag:

`COMMISSION_IDLE · COMMISSION_STEERING · COMMISSION_LEAVE_PENDING · COMMISSION_FIND_BIND`
(also treat `emberAfCurrentAppTasks() & EMBER_AF_WAITING_FOR_TC_KEY_UPDATE` — an AF **app-task** mask
bit, NOT a stack-status code — as busy). `busy = state != IDLE || that app-task bit set`.

- **Single-flight:** a new 4-press while busy is ignored (no re-entrant leave/steer).
- **Joined 4-press → reset+re-pair:** set `LEAVE_PENDING`, call `emberLeaveNetwork()` and **check its
  return status** (immediate error → back to `IDLE` + error LED). Start
  `emberAfPluginNetworkSteeringStart()` ONLY from `emberAfStackStatusCallback(EMBER_NETWORK_DOWN)` while
  `LEAVE_PENDING` (→ `STEERING`); **check the steer-start status** — if it fails after the device has
  already left → `IDLE` + error LED + unjoined heartbeat (don't leave the dial stuck off-network with
  no indication). **Bound `LEAVE_PENDING` with a timeout** — if `EMBER_NETWORK_DOWN` doesn't arrive in
  the window, go to `IDLE` + error LED (don't hang).
- **Steering complete:** `emberAfPluginNetworkSteeringCompleteCallback` → success: idle (optionally
  kick off find-and-bind, below); failure: → `IDLE` + steer-failed LED. (`g_steer_*` counters capture this.)
- **Stable-state helper / lost-parent recovery:** treat `EMBER_JOINED_NETWORK_NO_PARENT` and
  attaching/rejoining as **busy for mode-switch**, BUT a dial with persisted creds that has *lost its
  parent* must still be recoverable — so **allow the PB12 4-press reset/re-pair from a persistent
  lost-parent** state (after a bounded reattach window). Net: 4-press network reset works from
  joined / no-parent / NO_NETWORK; mode-switch only from a fully settled state.
- **Find-and-bind is OPTIONAL and NOT the z2m path.** `emberAfPluginFindAndBindInitiatorStart()` does
  device-to-device identify+bind (for direct dial→light-group low-latency control); it does
  **not** drive z2m's interview/configure or bind the coordinator.
  So it is **non-blocking and not a commissioning-success gate** — if used, check its start status +
  bound with a timeout (→ `IDLE`/error on no-callback). The real z2m success signal is
  `Successfully configured` + actions flowing (see §7), not find-and-bind.
- **Mode-switch gate:** the PB12+PB13 combo is accepted ONLY in `COMMISSION_IDLE` and a stable network
  state — never mid-steer / leave / TC-key-update / find-and-bind / attaching.

---

## 3. LED (PB15, active-low) state language — fixes "LED lies"

A single language used in **both** modes (mode is a z2m-identity concern, not a physical-LED one).

| State | Pattern |
|---|---|
| Awake, **not** joined, idle | slow heartbeat — one short blink every ~3 s |
| Pairing / steering active | 500 ms on / 500 ms off blink |
| Just joined (NETWORK_UP) | 2 s solid → then off |
| Joined, idle | off (low power) |
| Leave / factory reset | 3 fast flashes |
| **Mode switch** | (combo reaches 4 s) → **rapid flash for 2 s → solid** (switchover confirmed) → reboot |
| **Error** (e.g. mode-write/readback failed) | 5 very-fast flashes (~0.5 s), then return to the prior steady state |

Heartbeat (unpaired) vs off (joined-idle) is the explicit fix for the old ambiguity. `led.c` gains a
small pattern engine (one-shot N-flashes, heartbeat, rapid-flash-then-solid) driven from the existing
Zigbee-event timer; `led_set()` grows the new modes.

**Single LED owner + priority.** All the inputs (stack status, commissioning entry, leave/reset,
mode-switch) feed ONE owner in `led.c` that resolves by a single authoritative priority — highest
first: `mode-switch > error > leave/reset > just-joined (2 s one-shot) > pairing/steering > unjoined
heartbeat > joined-idle (off)`. On `NETWORK_UP` the owner **clears the pairing/steering state** and
plays the just-joined one-shot, then settles to joined-idle (off).
Callers set a state; the owner picks the winning pattern (a one-shot like Error or Leave/reset plays
then returns to the resolved steady state). Also **remove the dead `app.c` template commissioning path**
— `commissioning_event` / `led_event` / the no-op `COMMISSIONING_STATUS_LED` macros tied to the
stripped `simple_led`, **and** the `sl_button_on_change()` + `EMBER_TEST` `emberAfHalButtonIsrCallback`
paths that could re-activate the old commissioning event if those components/macros ever return — so
there is exactly one LED authority and one commissioning path.

---

## 4. Mode toggle (P2 mechanism)

**Gesture → flow:**
1. **Arm only when idle.** The combo is ignored unless the dial is in a settled state
   (joined-idle or NO_NETWORK-idle) — NOT while network steering, leaving, the TC-link-key update, or
   find-and-bind is in flight (those would be corrupted by a mid-operation reset). Gate on the §2a
   busy state.
   - **Boot inhibit:** require **both buttons observed released at least once after boot** before
     arming mode-switch detection — so holding the combo through the confirm+reset can't immediately
     re-toggle back on the next boot.
2. **Detect, one-shot.** Tick sees PB12 **and** PB13 both held continuously; at **4 s** the toggle
   fires **once** via a latch that will not re-fire until **both** buttons are released (else the 15 ms
   tick would re-trigger every tick).
   - **Gesture de-confliction (either press order):** as soon as both buttons are down (a
     combo-candidate window opens — regardless of which was pressed first), **suppress AND reset BOTH**
     the PB13 gesture machine (clear any in-progress press/hold timer) **and the PB12 rapid-press burst
     counter/state**, and **gate the 4-press commission until both buttons release**. This PB12 reset
     is essential: without it, "3 quick PB12 taps then a PB12+PB13 hold" turns the combo's PB12
     press-edge into the 4th tap and fires leave/steer *before* the 4 s toggle. While both are down,
     **neither** a PB13 gesture **nor** a PB12 commission may fire — the combo wins.
   - **Timing arbitration (resolves the 4-press↔combo and PB13-first races):**
     - The 4-press **resolves on PB12 settle** (PB12 released + no new edge for the settle window),
       NOT on the bare 4th edge. While PB12 is still held after the 4th tap, hold resolution in a short
       grace window: if PB13 goes down during it → combo (cancel the commission); else → commission on
       release.
     - The combo requires PB12 down **before** PB13 crosses its 500 ms hold threshold. If both are down
       within that window → combo (PB13 hold suppressed). If PB13 alone crosses 500 ms first → normal
       hold (no combo from that press), and **once that PB13 hold has fired, PB12 joining does NOT
       cancel it** — the hold stands until both release (resolves the "both-down resets PB13 regardless
       of order" vs "PB13-first is a hold" tension). **Documented user action:** press both buttons
       together to switch mode.
3. **Persist first, then confirm — async, do NOT reset synchronously.** `dial_mode_set(other_mode)`
   writes + reads back the NVM3 flag (§5). On success → start the LED **rapid flash 2 s → solid**
   (≈1 s) pattern AND **schedule `NVIC_SystemReset()` via a timed event that fires AFTER the pattern
   completes (~3 s)** — a synchronous reset right after `led_set()` would skip the confirmation. Enter
   a **`MODE_SWITCH_PENDING_RESET`** state that **locks out all new input AND ZCL output** until the
   reset fires (not just the combo latch): PB12 4-press, PB13 gestures, new combos, **and encoder
   output** — stop any active LevelControl `Move` / ColorControl move first, then suppress further
   action emission during the ~3 s confirm window. On write/readback failure → error
   LED, **abort** (no reset, mode unchanged).
4. The scheduled reset fires → clean identity re-init.
5. On boot the stack **auto-rejoins the same network** using stored NVM3 creds (fast rejoin, no
   permit-join, no 4-press) — now reporting the new identity. **Product target = a `SLEEPY_END_DEVICE`**
   (battery remote). The config is currently `END_DEVICE` (non-sleepy, RxOnWhenIdle) — a **bench-power
   artifact**; the sleepy conversion is the **P-LP (low-power) phase**. When sleepy, z2m's re-interview
   needs a **bounded forced short-poll window** after `NETWORK_UP`
   (`emberAfAddToCurrentAppTasks(EMBER_AF_FORCE_SHORT_POLL)`, cleared by a **bounded timer** — firmware
   has no direct signal that z2m's interview finished — long enough to cover an interview),
   because a long poll interval would otherwise miss the interview traffic. P1+P2 may be developed on
   the current non-sleepy config but **must be sleepy-compatible**; the window itself ships in P-LP.
6. z2m **re-interviews** to pick up the new identity (`bridge/request/device/interview`, automatable
   over MQTT; the device cannot force it). See the §4 caveat on z2m model_id-change handling.

**Key property:** the Zigbee *network membership* is one set, mode-independent — switching never
leaves the network, so there is **no network re-pair** per switch, and switching *back* to a
previously-used mode is identical (stay joined + re-interview). There is no per-mode network state to
save: Zigbee has one membership; z2m simply reflects the current identity.

**Caveat to validate during P2 (explicit test, not an assumption):** does z2m cleanly swap its cached
definition when `model_id` *changes* on the same EUI64? (The project already hit z2m cache staleness.)
Test: switch mode → reboot → confirm rejoin → `bridge/request/device/interview {id}` → observe whether
the definition updates to the new model. If it does NOT, test the fallback:
`bridge/request/device/remove {id, force:true}` then a fresh join — and record whether *that* yields a
clean re-interview for the joined EUI64 (it may need a device-announce / rejoin, NOT just a remove).
**Document the proven path; do not assume remove-alone suffices.**

---

## 5. Modal infrastructure (P2)

- **New module `dial_mode.{c,h}`** owning the mode flag + identity application.
- **Persistence:** store the mode as a 1-byte value via **`nvm3_writeData`/`nvm3_readData`** on the
  default NVM3 instance under a concrete app key — `#define DIAL_MODE_NVM3_KEY (NVM3KEY_DOMAIN_USER |
  0x4D01U)` using the SDK user-domain macro (if absent in this SDK, fall back to a documented raw key +
  range note). The `NVM3KEY_DOMAIN_USER` prefix already keeps it clear of the Zigbee stack/token band,
  so the **real remaining collision risk is other enabled USER-domain app/plugin keys** — inventory the
  enabled USER keys (or reserve a small project app-key sub-range) and **assert `DIAL_MODE_NVM3_KEY` is
  unique within it** (static-assert if possible, else a documented manual check). (Custom tokens are disabled in the current config; direct nvm3 data avoids
  enabling that plumbing.) `0 = emulate` (default on a fresh device AND on any read failure),
  `1 = custom`. **On read, validate via `nvm3_getObjectInfo` (object present, type=data, exact
  length == 1)** before accepting; a missing/wrong-type/wrong-length/out-of-range value = corrupt →
  treat as emulate and rewrite the sanitized default (status-instrumented). `dial_mode_set()`
  **writes then reads back to confirm** the durable value before the caller does anything irreversible
  (LED confirm / reboot). On write-success-but-readback-failure the persisted state is **indeterminate**
  → **mandatory verified rollback** to the prior value; if the rollback itself can't be verified, treat
  as a persistent-indeterminate error (error LED, **no reset**). On outright write failure → error LED,
  abort.
- **Scope note:** P1+P2 success does **not** require z2m's built-in E1744 converter to *adopt* the
  device — it proves the Basic-string switch + behaviour-mode selection + the gesture/LED UX.
  Converter adoption (emulate fingerprint) is P3.
- **Apply at boot** — the override MUST run **after** `emberAfInitializeAttributes()` loads the
  `GENERATED_DEFAULTS` and **before** the device is interviewable. `emberAfMainInitCallback` is
  EmberZNet's post-attribute-init app hook (Silabs examples write Basic attrs there and they stick), so
  it is the intended place — but **verify** at bring-up that no default re-overwrite occurs at
  interview; if it does, move to a later post-attribute-init hook.
  - **Basic `ModelIdentifier` (0x0005) + `ManufacturerName` (0x0004):** the ZAP defaults DO bake into
    generated code — `build/dial/autogen/zap-config.h` `GENERATED_DEFAULTS` holds them as
    length-prefixed byte arrays (`0x15,'S','Y','M'...`), confirmed in the binary and read by z2m at
    interview. (The earlier "don't bake in" note was a grep artifact: ZAP emits a comma-separated char
    array, not the literal string.) These are **singleton** attrs = ONE storage slot, so:
    - Set the **.zap defaults to the EMULATE strings** (`"SYMFONISK Sound Controller"` /
      `"IKEA of Sweden"`) — a fresh device then boots emulate with zero runtime work. (Currently the
      .zap defaults are the custom strings; **change them to emulate** as part of this work.)
    - When `dial_mode == custom`, **overwrite** both at boot via `emberAfWriteAttribute` with
      `"SYMFONISK Dial Custom"` / a project manufacturer name (now `"NavistAuLabs"`). Use a **length-prefixed ZCL char string** (first byte =
      length, ≤32 payload bytes), type `ZCL_CHAR_STRING_ATTRIBUTE_TYPE`, and **check the returned
      status**. Do the overwrite before the device is interviewable (in/around `emberAfMainInitCallback`).
  - Select the behaviour set (rate 195/no-suffix/single-endpoint for emulate; rate 80/ColorControl/
    rich gestures for custom) — wiring point for P3/P4; here just a `dial_mode_get()` the action layer
    reads.
  - **Endpoint/cluster fingerprint per mode:** NOTE `emberAfEndpointEnableDisable()` only shows/hides a
    whole compiled endpoint — it **cannot** change endpoint 1's device-id or cluster list. Presenting
    two different fingerprints therefore needs one of: (a) two separate compiled endpoints (an
    E1744-shaped one + a custom-shaped one) enabled per mode; or (b) runtime cluster enable/disable
    (`EMBER_AF_PLUGIN_ZCL_CLUSTER_ENABLE_DISABLE_RUN_TIME`). The EXACT z2m E1744 match requirement
    (does its built-in converter key on model_id alone, or also endpoints/clusters?) is resolved in
    **P3**. **P1+P2 proves the switch with the identity STRINGS + `dial_mode_get()`**; if z2m's E1744
    definition matches on model_id alone, the string switch may suffice — confirm in P3. The
    fingerprint mechanism is wired here, its content is P3/P4.
- **`dial_mode_toggle()`** — flip + persist the flag, then `NVIC_SystemReset()` (after the LED
  sequence). Called from the combo handler in `button.c`.

> Scope boundary: P1+P2 prove the switch with at least the distinct identity *strings* + a
> `dial_mode_get()` the behaviour layer consults. Full cluster/endpoint fingerprint parity (emulate)
> and the expanded gesture/ZCL set (custom) are P3/P4.

---

## 6. Components touched

| File | Change |
|---|---|
| `button.c` | remove 2-press flash mode; ≥4-press commission; PB12+PB13 4 s combo → `dial_mode_toggle()` |
| `app.c` | `dial_start_commissioning`: unjoined→steer, joined→leave-then-steer; LED state hooks; identity apply on boot |
| `led.c/.h` | pattern engine + new states (heartbeat, N-flash, rapid-then-solid); extend `led_set()` |
| `dial_mode.c/.h` | **new** — NVM3 mode token, `dial_mode_get/toggle`, runtime identity apply |
| `dial_action.c` | read `dial_mode_get()` to gate rate/suffix/gesture behaviour (stub now; filled in P3/P4) |
| `config/zcl/zcl_config.zap` | change Basic `ModelIdentifier`/`ManufacturerName` defaults from the custom strings to the **emulate** strings (default mode); custom is applied by runtime overwrite (§5) |
| `dial.slcp` | **remove `simple_led` + `simple_button`** from the component list (we drive PB15/PB12/PB13 directly; they're already `--without`-stripped at generate, but drop them from the slcp so their generated init/callbacks can never reappear). custom-side ZLL drop optional/later. |

---

## 7. Verification

- **Strip 2-press:** press PB12 twice → no flash mode, no `emberStackPowerDown`, no EM1 hold.
- **Commission (joined END-TO-END, not just "joined"):** unjoined ≥4-press → `g_steer_start_count`++
  and z2m sees a join (coordinator close); joined ≥4-press → `g_leave_count`++ then a fresh steer +
  re-join. **Then confirm actions actually flow** — z2m `Successfully configured` + a rotate/click
  produces an `action` in `bridge/logging` (a fresh join can leave actions silent until
  the z2m interview/configure rebinds genOnOff/genLevelCtrl). Re-interview if needed.
- **Mode toggle:** combo 4 s → LED rapid-flash-2s→solid; dial reboots + auto-rejoins; **z2m re-interview
  shows the new `model_id`** (validate identity from z2m Basic reads / interview logs — the primary
  evidence). Confirm the durable NVM3 flag flipped by a **radio-quiet** halt-read only (e.g. take the
  dial off-network first); avoid halt-reading right after reboot/rejoin (radio-active SWD is unreliable
  on this rig).
- **LED:** each state visually distinct on hardware (heartbeat vs off is the critical check).
- **Default:** factory device boots emulate identity (z2m interviews it as "SYMFONISK Sound Controller").
- All radio-up tests require the bench caps (DVDDBOD brownout otherwise).

**Concrete constants → implementation plan.** This spec states *requirements* ("bounded timeout",
"~3 s confirm"); the exact durations, owning events, and named constants for the bounded timers
(`LEAVE_PENDING`, find-and-bind, lost-parent reattach, forced-short-poll window, mode-switch confirm
`MODE_SWITCH_CONFIRM_MS`, PB12 debounce/min-interval) are fixed in the implementation plan, not here.

---

## 8. Out of scope (later sub-projects)

- P3 emulate parity (exact E1744 fingerprint/clusters/endpoints, capture from the stock dial).
- P4 custom converter + expanded gestures (hold, hold+turn, movement events) + smooth stepping.
- **P-LP low-power / sleepy operation** (battery): device type → `SLEEPY_END_DEVICE`; gate the
  always-on 15 ms button tick to active gestures (wake on the GPIO ISR → an **ISR-safe flag/counter
  polled in a main-context path** restarts gesture processing, since raw ISRs can't call Zigbee event
  APIs; idle = no periodic wakeups); power-manager EM2 sleep; encoder/PCNT in EM2; the re-interview
  forced-short-poll window (§4.5); radio poll-interval tuning. **P1+P2 keep the always-on tick (NOT
  sleepy yet) but must not preclude this** — that's all "sleepy-compatible" claims; the wake handoff
  itself is a P-LP deliverable.
- P5 OTA (external flash) · P6 open-source/distribution.

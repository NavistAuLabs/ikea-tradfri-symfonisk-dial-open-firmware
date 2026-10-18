> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# P-BIND Design — Direct group binding (low-latency dial→lights)

**Status:** ✅ IMPLEMENTED + HIL-VERIFIED. Firmware `e95e250`. See §9 Result.
**Scope:** make the dial drive a **light group directly** (APS multicast, coordinator out of the
data path) for low-latency physical-action→light, while **keeping z2m action visibility**. This is
the first of the baseline trio (P-BIND → P-LP → P5).

---

## 1. Goals & success criteria

1. **Direct group control:** a dial gesture actuates the bound light **group** without a
   coordinator/HA round-trip → removes the delivery lag observed in P3.
2. **Keep z2m visibility:** the coordinator still receives every command so z2m publishes the
   `action:` MQTT events HA automations depend on.
3. **Self-adapting / mode-agnostic:** works in both emulate and custom modes; sends to whatever
   bindings exist (group, coordinator, both, neither) with no per-mode branching and no error when
   a binding type is absent.

**Done when:** on hardware — with a dial→group multicast binding configured in z2m, a rotate/click
moves the group's lights with visibly lower latency than the coordinator-routed path; with the
coordinator unicast binding **also** present, z2m still shows the `action`. Proven by the §6 HIL
sequence (group-only isolation test + dual-bind production test) and by instrumentation
(`g_act_mc_status`/`g_act_uc_status` == SUCCESS).

---

## 2. The core finding (corrects the roadmap)

The roadmap assumed P-BIND was "firmware likely already capable → mostly z2m-side." **It is not.**
Verified against the SDK source:

- `send_to_bindings()` (`dial_action.c:73`) calls only **`emberAfSendCommandUnicastToBindings()`**.
  Its walker (`af-common.c:560`) filters strictly to **`binding.type == EMBER_UNICAST_BINDING`** —
  it **skips group/multicast bindings entirely**.
- A z2m "bind to group" issues a ZDO Bind with a **group** destination, creating an
  **`EMBER_MULTICAST_BINDING`** entry on the dial. The current send path **silently ignores it** →
  group binding produces no light traffic at all today.
- The matching walker **`emberAfSendCommandMulticastToBindings()`** (`af-common.c:429`) handles
  exactly the multicast-binding entries and sends an APS multicast to the bound group.

So the firmware MUST additionally call the multicast variant. This is the "dual-bind": the
earlier binding design only described the **z2m-side** setup and never noticed the firmware
send path was unicast-only.

---

## 3. Firmware design — dual-send

Change the single shared dispatch so every command is offered to **both** binding walkers.

- **One fill, two sends.** Keep the existing per-gesture `emberAfFillCommand*` calls unchanged.
  `send_to_bindings()` becomes: set source endpoint, then call **multicast-to-bindings first**
  (group = latency-critical path), then **unicast-to-bindings** (coordinator = visibility).
- **Safety of reusing one fill across two sends (verified, not assumed):** `send()` mutates only
  idempotent/irrelevant state between sends — `message[0] |= disable-default-response`
  (`af-common.c:1128`), `apsFrame->options |= ENCRYPTION` (1105), and `apsFrame->groupId` /
  `destinationEndpoint` which each walker re-sets per entry. The ZCL sequence number is stamped at
  fill time and is identical on both copies, which is correct — they are two separate APS
  transactions to two different destinations. **No re-fill between sends is required.**
- **Unconditional + self-adapting:** always call both. Each walker returns harmlessly
  (`EMBER_INVALID_BINDING_INDEX` / last-getBinding status, no TX) when no binding of its type
  exists. So: today (coordinator-only) behaves exactly as now; group-only drives lights with no
  coordinator copy; dual-bind does both. No mode branch, no config flag.
- **Ordering rationale:** both sends only enqueue to the stack (async TX), so ordering is not a real
  latency lever, but multicast-first keeps the direct-light path ahead of the visibility copy on
  principle.
- **No change** to gesture logic, rate/deadband tuning, mode gating, or the emulate/custom identity
  machinery — this is purely the transport fan-out inside the one dispatch helper.

### 3a. Instrumentation
Split the existing single `g_act_last_status` into per-path counters so HIL can confirm each path
independently: `g_act_mc_status` (multicast-to-bindings return) and `g_act_uc_status`
(unicast-to-bindings return). Keep `g_act_sends` as the gesture-dispatch count (one per gesture,
not per APS frame). Add `g_act_mc_ok` / `g_act_uc_ok` success counters if useful at the bench.
(`EMBER_INVALID_BINDING_INDEX` is the expected "no binding of that type" value, **not** an error.)

---

## 4. z2m-side configuration

All via z2m MQTT. Concrete request topics for the plan:

1. **Create a light group:** `zigbee2mqtt/bridge/request/group/add` → `{"friendly_name":"dial_lights"}`.
2. **Add lights to the group:** `zigbee2mqtt/bridge/request/group/members/add` →
   `{"group":"dial_lights","device":"<light_friendly_name>/<ep>"}` per light.
3. **Bind dial→group (creates the MULTICAST binding on the dial):**
   `zigbee2mqtt/bridge/request/device/bind` →
   `{"from":"<dial>","from_endpoint":1,"to":"dial_lights","clusters":["genOnOff","genLevelCtrl","lightingColorCtrl"]}`.
4. **Keep / ensure dial→Coordinator binding (UNICAST, z2m visibility):** the coordinator binding is
   already established at interview (native E1744 in emulate; our converter's `configure` in custom).
   Confirm it is present; if not, bind `"to":"Coordinator"` on the same clusters.

**Clusters:** genOnOff + genLevelCtrl cover emulate-mode actuation (the validation target).
lightingColorCtrl is custom-mode only (turn-while-held colour-temp) — bind it too so the path is
ready, but it is not exercised by the emulate-mode HIL. genScenes is not emitted by the firmware →
do not bind.

---

## 5. Mode interaction

Group binding is orthogonal to the emulate/custom identity. The dual-send is unconditional, so:

- **Emulate mode:** lights in the group respond directly to rotate/toggle; z2m's native E1744 still
  publishes actions via the coordinator copy. (Note z2m may re-actuate the same group from the action
  via its own automations — that is user config, out of scope; the direct path does not depend on it.)
- **Custom mode:** same, plus colour-temp once P4 lands.

No re-pair or re-interview is required to add/remove the group binding (a ZDO Bind/Unbind, online).

---

## 6. HIL validation (the proof)

Bench: dial joined, on latest fw, near coordinator; a real light (or two) z2m-controllable.

1. **Baseline lag:** coordinator-only binding (today's state). Rotate/click; note the delivery lag.
2. **Group-only isolation test:** add the dial→group multicast binding, **remove** the dial→
   coordinator binding. Rotate/click → **lights still respond**, and z2m shows **no `action`**
   (coordinator not in path). This proves the multicast TX + group membership + the new firmware
   send path all work, independent of the coordinator. Confirm `g_act_mc_status == SUCCESS`.
3. **Dual-bind production test:** re-add the coordinator unicast binding. Rotate/click → lights
   respond directly **and** z2m publishes the `action`. Confirm both `g_act_mc_status` and
   `g_act_uc_status == SUCCESS`. Latency visibly better than step 1.
4. **Regression:** confirm emulate parity unaffected (one `brightness_move`+`stop` per turn, toggle
   on click) and that removing all bindings leaves the dial harmless (no error, no hang).

Latency is assessed observationally (z2m can only timestamp the coordinator copy, not the direct
multicast). The group-only test is the rigorous proof the coordinator is out of the data path.

---

## 7. Risks & open items

- **APS multicast delivery to sleepy/router lights:** group multicast is a broadcast-class TX; on a
  network with sleepy bulbs it relies on parent buffering. Bench lights are mains routers → fine.
  Re-examine for sleepy targets if it ever matters (not our case).
- **`destinationEndpoint` for group sends:** the multicast walker sets `apsFrame->destinationEndpoint
  = binding.remote` (the bind's remote endpoint). z2m's group bind sets this appropriately; verify
  the lights accept the group frame at that endpoint at the bench.
- **Double-actuation:** a light is reached only by the multicast (it is a group member, not
  individually unicast-bound from the dial), and the coordinator only by the unicast → no duplicate
  frame to any one light. Watch for it anyway at the bench if z2m mirrors actions.
- **Binding persistence across the NVM3 churn** flagged in earlier bench notes: re-check the group
  binding survives a reflash/reboot cycle; document if it needs re-applying.

---

## 8. Out of scope

Sleepy/low-power (P-LP), OTA (P5), the custom converter's rich gestures (P4), HA group-state-sync UI
bug (home-assistant/core #139247 — documented caveat only), per-light direct binding.

---

## 9. Result (HIL)

Verified on a live z2m network against a stock Zigbee bulb via a temp group
`dial_lights` (z2m group id 4), the bench dial in emulate mode.

- **Dual-bind (group + coordinator):** dial click toggled the bulb (group path) **and** z2m logged
  `toggle` (coordinator path). Emulate parity intact (`brightness_move_up/down/stop` + `toggle`).
- **Group-only isolation (coordinator UNBOUND) — the rigorous proof:** dial click **still** toggled
  the bulb OFF→ON → the coordinator is **out of the data path**; the bulb is driven by the dial's
  APS groupcast directly.
- **Unexpected bonus:** z2m STILL published the action in the group-only case, **tagged
  `"action_group":4`** (the coordinator overhears the group broadcast; herdsman emits the groupcast
  frame). The same actions under the coordinator unicast binding were **un-tagged**. So **a single
  group binding delivers BOTH direct control AND z2m visibility** — the dual-send's unicast half is
  redundant-but-harmless for visibility when a group binding exists, not required.
  → Recommendation: group-bind for control+visibility; add the coordinator unicast binding only if
  you want belt-and-braces visibility independent of groupcast propagation.
- **Cluster limit:** only genOnOff + genLevelCtrl are in the emulate ep1-out descriptor, so only those
  bound. lightingColorCtrl (custom-mode turn-while-held) needs ColorControl surfaced in ep1-out —
  a P4 ZAP item. genScenes not emitted → not bound.
- **Bench restored:** group deleted, dial returned to coordinator-only, bulb ON/254.

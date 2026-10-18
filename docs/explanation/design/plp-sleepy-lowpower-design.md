> **HISTORICAL MECHANISM DOC.** Architecture authority is [architecture.md](../architecture.md).
> Anything here about rotation *eventing/rendering* is superseded; infra/mechanism detail remains valid.

# P-LP Design — Sleepy / low-power operation (battery)

**Status:** draft design. Next: implementation plan.
**Scope:** turn the bench-convenience non-sleepy `END_DEVICE` into a real coin-cell `SLEEPY_END_DEVICE`
that sits in EM2 at idle and wakes only on actual input (button edge, dial rotation) or radio poll.
Second of the baseline trio (P-BIND ✅ → **P-LP** → P5). Required before any real battery deployment;
bench-powered dev stays fine until then.

---

## 1. Goals & success criteria

1. **Radio sleeps at idle:** device type → `SLEEPY_END_DEVICE` so the radio is rx-off-when-idle and
   polls its parent, instead of the current always-on RX (the dominant drain).
2. **CPU sleeps at idle (EM2):** eliminate the two idle periodic wakes — the 15 ms button tick and the
   3 s LED heartbeat — so at rest the CPU stays in EM2 until a real event.
3. **Full responsiveness preserved:** every gesture (click/double/multi/hold, rotate free + while-held,
   PB12 ≥4-press commission, PB12+PB13 combo) still works; rotation loses no counts; wake latency is
   imperceptible.
4. **Commissioning + mode-switch + battery reporting still work** as a sleepy device.

**Done when:** on hardware — measured idle current drops from the mA-scale (radio-always-on) to the
tens-of-µA scale (EM2, sleepy); the dial still joins, all gestures actuate lights, mode-switch +
re-interview still work, and z2m still receives battery reports. Idle-current measurement (series
ammeter / power analyser) is the headline proof; functional regression is the gate.

---

## 2. The two changes that matter

### 2a. Device type → SLEEPY_END_DEVICE  *(primary win)*
`dial.slcp` config `SLI_ZIGBEE_PRIMARY_NETWORK_DEVICE_TYPE`:
`SLI_ZIGBEE_NETWORK_DEVICE_TYPE_END_DEVICE` → `..._SLEEPY_END_DEVICE`. This flips the stack to
rx-off-when-idle + parent polling; the radio then sleeps between polls and the power manager can reach
EM2. Power manager + sleeptimer are already in the build (`SL_CATALOG_POWER_MANAGER_PRESENT`), and
`main.c` already calls `sl_power_manager_sleep()` in the super-loop — so the sleep *infrastructure*
exists; today the always-on radio (EM1 floor) just never lets it descend.

`SL_ZIGBEE_APP_FRAMEWORK_STAY_AWAKE_WHEN_NOT_JOINED = 1` (current) stays: the dial boots unjoined and
only sleeps once joined; pairing/steering keeps the radio awake (transient). Keep it.

### 2b. Eliminate idle periodic wakes  *(secondary win — without it the CPU wakes 66×/s + 0.33×/s)*
Even as a sleepy ED, two self-rescheduling `sl_zigbee_event`s would keep waking the CPU:
- **Button 15 ms tick (`button.c`)** — reschedules every `TICK_MS` forever.
- **LED heartbeat (`led.c`)** — at `LED_ST_JOINED_IDLE` it drives the LED off then reschedules every
  `HEARTBEAT_MS` (3 s) doing nothing visible.

**Gate both to active-only:**
- The button tick runs only while *active* (defined §3) and **self-stops** when fully idle.
- At `LED_ST_JOINED_IDLE` the LED event stops (LED off, no reschedule). Pairing/just-joined/leave/
  error/combo states keep their event running (they're transient and already non-idle).

---

## 3. Gated-tick design (the core firmware work)

**"Active" = any of:** button held (PB12 or PB13), a PB13 gesture burst in progress (`s_state != IDLE`
or `s_click_burst != 0` or a pending double/hold-wait window), a level/CT move in progress in the
action layer, rotation happening, a combo active, or commission busy. While active → tick reschedules
at `TICK_MS` exactly as today. When the tick handler finds **none** active → it does **not** reschedule
(tick stops); the device is then free to sleep.

**Wake → re-arm path (respects "no event-framework calls from a raw GPIO ISR"):**
- ISRs stay pure: button (PB12/PB13) and the new rotation-wake ISR only set `volatile` state/counters
  and a `volatile bool s_input_pending` flag — never touch the event framework.
- `app_process_action()` (main.c super-loop, **non-ISR**, runs every loop iteration in this
  bare-metal/no-kernel build) checks `s_input_pending`; if set and the tick is stopped, it clears the
  flag and arms the tick event. A GPIO/PCNT wake brings the CPU out of EM2 to service the IRQ, the
  super-loop then iterates once, `app_process_action()` arms the tick, and the gesture machine resumes.
  (Verify the super-loop genuinely iterates post-wake — it should: ISR → `sl_power_manager_sleep()`
  returns → loop continues.)

**Rotation as a wake source (REQUIRED — without it, turning the idle dial does nothing until the next
button press or poll):** the encoder is OVSQUAD clocked by **LFACLK**, which runs in EM2, so PCNT keeps
counting rotation while asleep — no counts lost. We only need an *interrupt* to wake the CPU so the
tick can read the accumulated delta. **Chosen: GPIO external interrupt on PA0/PA1** as a pure wake
trigger (PCNT still does the decode; the EXTI just wakes + sets `s_input_pending`). EXTI lines 0/1
don't collide with PB12/PB13 (lines 12/13). **Arm the PA0/PA1 EXTI only while the tick is stopped, and
disable it when the tick is running** to avoid an ISR storm at the encoder edge rate during active
spins. (Alternative considered + rejected: a PCNT interrupt — OVSQUAD has no clean per-count IRQ;
DIRCNG only fires on reversal, not on motion from rest.)

---

## 4. Radio poll-interval tuning

A sleepy ED polls its parent at the **long-poll interval** when idle and the **short-poll interval**
when it expects downlink. The dial is almost purely a **transmitter** (gestures → lights/coordinator);
downlink latency barely matters except during commissioning/interview. So:

- **Idle: long long-poll interval** for battery life (seconds-scale). Exact value tuned at the bench
  against battery vs. any downlink need.
- **Short-poll window** (forced fast polling) during: network steering/commissioning, and a bounded
  window after a mode-switch reboot + rejoin so z2m's **re-interview** completes promptly (the roadmap's
  "re-interview forced-short-poll window"). Use the stack's wake/short-poll request API around those
  flows; release back to long-poll on completion.
- **genPollCtrl (Poll Control cluster):** surface it (the deferred P3 fingerprint item) so the
  coordinator can manage check-in intervals; z2m's E1744 may configure it. Confirm it doesn't force a
  short check-in that kills battery.

---

## 5. Battery ADC under sleep

`battery.c` (ADC0 AVDD) must still read correctly across EM2. Re-validate: the periodic battery
measurement wakes, enables ADC0, reads, disables ADC0 (don't leave it powered = drain), sleeps. Ensure
the read is on-demand (not a free-running periodic wake more often than needed — a battery report every
few hours is plenty). Confirm the reported percentage is sane after sleep cycles.

---

## 6. Verification (HIL)

1. **Functional regression (gate):** joins as sleepy ED; click/double/multi/hold, rotate (free +
   while-held), PB12 ≥4-press commission, PB12+PB13 combo mode-switch all still work; rotation feels
   responsive (wake latency imperceptible); lights actuate; z2m still sees actions + battery reports.
2. **Idle-current measurement (headline proof):** series ammeter / power analyser on the dial supply.
   Expect: radio-always-on baseline (mA) → sleepy+gated idle (tens of µA, EM2). Capture both numbers.
3. **Wake-latency sanity:** time from first detent / button edge to the ZCL send; confirm no lost
   counts on a slow quarter-turn from full rest.
4. **Re-interview window:** after a mode-switch reboot, confirm z2m re-interviews promptly (short-poll
   window working), then idle current returns to the sleepy floor.

**Instrumentation note:** as in P-BIND, SWD halt is unreliable with the radio active and the reliable
path resets RAM — so validation is behavioural + a hardware ammeter, not live counter halt-reads.

---

## 7. Risks & open items

- **Wake re-arm correctness:** the ISR-flag → `app_process_action()` → arm-tick path must reliably
  bring the gesture machine back after EM2. If the super-loop doesn't iterate as assumed, fall back to
  a sleeptimer-based wake or the power-manager `sl_power_manager_*` wake hooks. Highest-risk item;
  validate first with a minimal "button wakes + LED toggles" test before wiring the whole gating.
- **PA0/PA1 EXTI vs PCNT routing:** GPIO EXTI taps the same input pins PCNT samples; confirm at the
  bench that adding EXTI doesn't disturb decode and that arm/disarm on tick stop/start is glitch-free.
- **Sleepy commissioning:** steering/interview as a sleepy device — STAY_AWAKE_WHEN_NOT_JOINED covers
  the unjoined phase; confirm find-and-bind + reporting setup still complete post-join before the first
  long-poll sleep.
- **LED feedback latency:** with the LED event stopped at idle, ensure a state change (e.g. pairing
  start) re-activates it immediately (it already calls `sl_zigbee_event_set_active`).
- **First-flash reflash:** SWD flashing a sleeping radio-active device already needs `flash-reset.sh`;
  a deeper-sleeping device may need the reset-assert path more often — document.
- **Mode-switch reset path** (`NVIC_SystemReset` after combo) is unaffected by sleep, but verify the
  confirm-window LED + reset still fire from a gated-LED idle state.

## 8. Out of scope
OTA (P5), custom gestures (P4), EM4 deep-sleep / shipping mode, per-dial HFXO CTUNE, the optional
flash-slimming items.

"""Budgets and expected state for the substrate suite (docs/reference/invariants.md).

RULE (invariants.md suite rule 2 / lessons.md M7): every number here cites the
capture or source that justifies it. A budget without a citation is folklore —
do not add one.
"""

import os

# --- bench identity: read from the environment (tools/hil/bench.env.example) ---
# Resolved on first attribute access, so `-m t0` runs with nothing set and a
# bench test with a missing var fails naming it.
_BENCH_ENV = ("HA_URL", "HA_TOKEN", "MQTT_HOST", "MQTT_USER", "MQTT_PASS",
              "DIAL_TOPIC", "DIAL_IEEE", "BENCH_LIGHT")


def __getattr__(name):
    if name in _BENCH_ENV:
        value = os.environ.get(name)
        if not value:
            raise RuntimeError(
                f"{name} is not set (see tools/hil/bench.env.example)")
        return value
    raise AttributeError(name)


# --- B3: built image poll config ---
# 1f65f1c: long-poll 300s aged the sleepy child out of the parent between hand
# touches -> every short turn flushed late (~1-1.5s rejoin). bf38f95: the slc
# preserve-trap shipped a 300s build while the repo said 5s.
LONG_POLL_HEADER = "build/dial/config/end-device-support-config.h"
LONG_POLL_MACRO = "EMBER_AF_PLUGIN_END_DEVICE_SUPPORT_LONG_POLL_INTERVAL_SECONDS"
LONG_POLL_SECONDS = 5

# --- S2: live knob manifest (dial NVM3, 0xFC00 attrs via z2m converter) ---
# Values are the deliberate bench state recorded 2026-07-09
# ("LIVE KNOB STATE: accel off, emit window 100ms, gain 56/16"). Knobs live on
# the device, not in the repo (2987ca7) — drift here silently changes feel
# (accel-asymmetry conviction: same 20-count arc +70 slow vs +180 flicked).
KNOB_MANIFEST = {
    "lvl_gain_x16": 36,        # 2026-07-13 REFURBED-ENCODER calibration: one
                               # deliberate rotation = ~111 counts up / ~115
                               # down (ring-raw, symmetric) -> 254/112 x16 = 36.
                               # Supersedes 55 (calibrated on the degraded
                               # encoder, which bled ~1/3 of its counts) and
                               # the removed 76/88 converter down-scale.
    "lvl_accel_max_x10": 10,   # 10 == 1.0x == accel OFF (2987ca7; re-verified
                               # 2026-07-11 tempo-symmetry: -141/-141 exact)
    "emit_window_ms": 100,     # 2026-07-09 "emit window 100ms"
    "ct_gain_x16": 64,         # 2026-07-13 hand-tuned (4 mireds/count) from
                               # the 160 default ("a little fast... coarse")
}
KNOB_READ_TIMEOUT_S = 20       # sleepy read lands on next poll; 5s long-poll (B3)
                               # + z2m/broker margin

# --- S4: cold-start delivery ---
COLD_IDLE_S = 10               # cold threshold is >=1s axis idle (09b657f armor);
                               # 10s gives margin over poll/backstop cadence
COLD_DELAY_TICKS_SLOP_S = 8    # injector delay burns at the ~500ms idle backstop,
                               # "approximate by design" (swd-inject.sh) — window
                               # must absorb that slop plus delivery
# Historical failure: 1.5s+ cold response, user-caught (09b657f). A cold frame
# that takes >3s after expected feed start is the regression.

# --- S7: emulate-mode stop semantics ---
# The check PRIMES the accumulator with a same-direction burst first, so the
# measured gesture always runs the warm-resume path (accumulator persists
# across stops since the 2026-07-09 direction-confetti fix): move fires at the
# FIRST detent (~75ms in), stop at feed-end + 150ms debounce + delivery ->
# cycle ~= 1500 - 75 + 150 + delivery. Measured warm: 1604.8ms (2026-07-09
# post-fix). Ceiling 1700: a debounce regression to 350ms reads >= ~1750 and
# FAILS; floor 1500 catches a lost-persistence regression (cold-start cycle
# ~1440-1465, measured pre-fix).
STOP_INJECT_COUNTS = 20
STOP_INJECT_MS = 1500
# 105ms debounce (2026-07-09 hand round): cycle ~= 1500 - 75 + 105 + delivery.
# FRESH-EVIDENCE band (wall-clock decay era, 2026-07-09 eve): neutral
# accumulator after any >1.5s pause -> start = 4 counts (~300ms at
# 20/1500); cycle ~= 1500 - 300 + 105 + delivery. Measured: 1303, 1322ms.
# Ceiling 1450 catches stale-memory warm starts (~1530) AND debounce
# drift; floor 1200 catches early-stop fragmentation.
STOP_CYCLE_MIN_MS = 1200
STOP_CYCLE_MAX_MS = 1450
# s25 class (f0bf371): stop events mid-turn during continuous rotation = FAIL.

# --- S3/S6: custom-mode sustained delivery (skipped in emulate mode) ---
# 6cd5f19 post-bindfix: 17/17 at 200ms metronome; 34/34 continuous, median gap
# 84ms, 1:1 into glide calls.
SUSTAIN_COUNTS = 34
SUSTAIN_MS = 3400
SUSTAIN_MEDIAN_GAP_MAX_MS = 150
SUSTAIN_SILENCE_MAX_MS = 500

# --- S5: duplicate delivery heuristic ---
# s21 (a0c95bf): reliable frames delivered 2-4x, late APS retries at +2.5/+4.5s.
DUP_WINDOW_MS = 200            # byte-identical payload twice inside this = dup

# --- S8: end-to-end photon ---
PHOTON_FIRST_RESPONSE_MAX_S = 1.5   # coarse wiring smoke (REST polling, not a
                                    # latency gate; real budget is the docs/explanation/architecture.md P1
                                    # 250ms start, measured by trajcap.py)

# --- L2: overwhelm survival ---
# #7 (e888318): buffer exhaustion under ~34 APS frames/turn -> reboot;
# s19: "the P4-era failure mode, back under wiggle-storm radio load".
WIGGLE_SECONDS = 60
# Reboot detector: a zigbee2mqtt bridge/event device_announce for DIAL_IEEE
# during/after the wiggle = the dial rejoined = it rebooted.

# --- L1: parent staleness ---
STALE_SPACING_S = 360          # 1f65f1c: >5min gaps triggered the stale-parent
                               # rejoin flush at 300s long-poll; 6min re-tests it

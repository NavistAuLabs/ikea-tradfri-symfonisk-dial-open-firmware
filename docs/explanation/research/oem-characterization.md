# OEM (Stock Dial) System Characterization — Source-Derived

The reference system that performs well in hand testing, characterized from primary sources: the
emulate-mode firmware in this repo (written for E1744 parity, HIL-verified side-by-side
with the real stock dial), the deployed HA blueprint, and the A/B capture.

## Wire protocol (E1744, new firmware)

- Turn start → one LevelControl **Move** {direction, rate=195 units/s}. Rate is a
  CONSTANT — the dial never measures hand speed. (fw parity constant `LVL_RATE 195`,
  dial_action.c.)
- Turn end → one **Stop**. Measured stop-detection latency: **≤~103 ms** (minimum
  observed full Move→Stop cycle 103 ms, n=38 turn cycles, A/B capture of the
  stock dial; median cycle 343 ms).
- Direction flip → new Move. Double/triple click → Step up/down (step_size 1,
  transition 0). Click → Toggle. No hold vocabulary, no CT.
- Radio: two frames per gesture. Nothing reliable, no retries storm, no state.

NOTE: this repo's emulate mode diverges from real OEM on stop detection: it uses
`ROTATE_IDLE_MS 350` on the theory that "the real dial Stops on release" — falsified by
the ≤103 ms measurement above. The 350 ms figure later leaked into the custom firmware
as "OEM parity". It never was.

## Render (the community HA SYMFONISK ESPHome dimmer blueprint)

- On Move: loop of `brightness_step_pct: ±4%` every 100 ms with `transition: 200 ms`
  (overlapping fades). ≈40%/s ≈ 100 units/s. The Move's rate field is IGNORED.
- On Stop: **no action** — `mode: restart` cancels the loop (stop-by-cancellation).
  Light rests where the last nudge's fade ends.
- Watchdog: max ramp 12 s (a lost Stop = runaway until then).
- State: none. Relative steps against live entity state. Knobs live via input_numbers.

## Model and feel decomposition

- Brightness change = f(turning TIME) × receiver rate. Angle and speed are irrelevant.
- Stop feel ≈ 100 ms detection + ~60 ms delivery + final 4% fade-out ≈ 200–250 ms,
  gentle eased finish.
- Endpoint repeatability ≈ ±half a step (±5 units) ± ramp-rate × stop jitter ≈ ±10–15
  units. Never measured with a structured protocol; not perceived as a
  defect in hand testing.

## Measured/perceived limitation ledger

1. **Steppy** (the one defect perceived in hand testing): 4% steps at 10 Hz ≈ 5–10× the DALI
   2.8% imperceptibility quantum; coupled knobs (rate = step% × frequency) mean finer
   steps force slower ramps.
2. Time-based model — rotation-proportionality impossible (information never on wire).
3. No CT axis, no gesture vocabulary beyond toggle/steps.
4. Lost Stop → runaway to the 12 s watchdog (rare in practice; never observed in hand testing).
5. Endpoint = duration × rate → inherits timing jitter (below perception on a healthy
   short pipeline).

## Virtues to preserve in any successor

Zero state; two frames per gesture; stop-by-cancellation (no correction machinery, no
landing writes); all feel knobs live; instant start (Move at first detent).

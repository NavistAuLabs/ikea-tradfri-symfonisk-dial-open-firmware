# B1 — Perceptual Delta Semantics (glide v8 target law)

Status: implemented; v8 is the live law (see `architecture.md`). The staging section below records the original rollout plan.

**Decision: perceptual, implemented lamp-side.** One wire
delta unit = one equal *perceived* increment at any brightness (Weber/DALI
equal-ratio law), instead of one linear brightness unit. The dial and wire stay
unit-agnostic; the mapping lives in the glide engine's TARGET math only.

## What changes and what does not

| Layer | Change |
|---|---|
| Dial firmware / coalescer / knobs | NONE |
| Wire (0xFC00 rotation frames, cadence, frame class) | NONE — radio-neutral by construction |
| z2m converter / healed action_delta | NONE |
| HA forwarder | NONE at stage time (one wake-branch note at deploy, below) |
| Glide TICK law (v7.3.1 rendering: log rate latch, dark band, knee continuity, slam guard) | NONE |
| Glide TARGET law (`step_event`) | `target = base + delta` → `target = P⁻¹(clamp(P(base) + delta))` |

The radio-footprint caution is answered structurally: zero new
frames, zero cadence change, same single service call per delta. Bound stays
1 frame / emit_window (≥30ms ⇒ ≤~33/s hard, ~10/s at the live 100ms window).
Any FUTURE change that adds frames must re-state worst-case rates first (M2).

## The mapping P : brightness → perceptual position (wire units)

Piecewise, mirroring the tick law's regime split (same knee, same rationale —
the measured PWM/gamma floor makes ratio steps invisible below ~bri 40):

- b in [FLOOR, KNEE): **identity** — P(b) = b − FLOOR (wire units ARE
  brightness units in the dark band)
- b in [KNEE, CEIL]: logarithmic — P(b) = (KNEE−FLOOR) + A·ln(b/KNEE)

Slope choice below the knee — identity (s=1), NOT C1 continuity, decided
against after working the numbers: C1 (s = A/KNEE ≈ 2.25) allocates ≈12.4
detents (a third of a rotation) to a band where the PWM/gamma floor leaves
~4 distinguishable states — the exact "dead time from off" hand verdict
that v7.2's tick-law regime split exists to prevent, recreated
in position space. Identity slope is the same doctrine ("perceptual easing
is wasted where the eye sees nothing; traverse linearly"), position edition,
AND makes v8 behave byte-identically to the live linear law below the knee —
so the v7-vs-v8 hand A/B varies exactly one thing (the visible zone).
The cost: per-detent brightness step drops ×2.8 crossing the knee upward
(7.06 → ≈2.5 bri at b=40) — a step-SIZE discontinuity inside/at the edge of
the barely-visible band, judged acceptable on paper; the hand rules.

Normalization: P(CEIL) = FULL = 254 wire units, preserving the live
calibration "gain 113 ⇒ one rotation (36 detents ≈ 254 units) = full range"
from ANY starting level:

    A = (FULL − (KNEE−FLOOR)) / ln(CEIL/KNEE) ≈ 116.31
    (derive in code from FLOOR/CEIL/KNEE/FULL — never bake the rounded value)

P⁻¹: u ≤ KNEE−FLOOR: b = FLOOR + u; else b = KNEE·exp((u − (KNEE−FLOOR))/A).

Consequences (stated, not hidden):
- Above knee: one detent (7.0625u at gain 113) = 7.0625/A ≈ 0.0607 nats ≈
  **6.3% ratio per detent, identical at every level** — the Weber-true dial.
  (≈2× the DALI 2.8% quantum: every detent visibly lands. Finer control is
  B2's gain/accel territory, not B1's.)
- Below knee: unchanged from live linear (7.06 bri/detent, ≈5.5 detents
  across the band).
- Clamping moves to u-space [P(FLOOR), P(CEIL)] — monotone ⇒ identical rail
  behavior. Linear mode is the identity mapping P(b)=b, which reproduces the
  v7 target law bit-for-bit (one code path, two mappings).
- ESP12F cost: +1 logf per glide_step call, +≤1 expf per target computation.
  The 16ms tick already runs logf/expf per tick — no new per-tick cost.
  (An ESP32-C6 swap is a possible future change; nothing here assumes it.)

## Gates (tools/sim/glide_sim.py — the reference the lambda must mirror)

Existing motion gates (G-end/mono/smooth/lag/settle/latency/ratio/darkzone/
continuity/symmetric/gentle) run in BOTH modes; in perceptual mode G-end's
expected endpoint and G-lag's error/allow comparison are computed in u-space
(dimensional consistency — wire-unit input rate vs brightness-unit error is
meaningless once the mapping is non-identity).

New v8 property gates:
- **G-p8-even**: single-detent delta from any level ≥ knee yields the same
  brightness RATIO (exact math, float tolerance).
- **G-p8-traverse**: +254u from FLOOR lands CEIL exactly; 36 equal detents
  likewise (accumulation exactness).
- **G-p8-return**: any +u/−u sequence returns to start (no ratchet in
  u-space accumulation; the knee-wiggle class, position edition).
- **G-p8-live**: one full detent from ANY level moves brightness ≥1.0 unit
  (no dead detents — the PWM-floor visibility bound).

## Staging and deploy (one divergence at a time)

First stage: the sim carries both laws; full corpus green in both; v8 gates
green. The lamp initially stayed v7.3.1-linear, guarded by the suite's
`test_glide_v7_exonerated_is_deployed` pin (now also asserting the v8 law).

Later, gated on the first custom-mode hand session completing on the current
stack, as one commit:
1. glide.yaml `glide_step`/`glide_to` target math → P-mapping (constants
   derived inline, mirrors sim exactly); version marker v8.
2. suite `tools/hil/suite/glide_model.py` port + mutation tests (T0).
3. Update the v7-deployed static pin → v8.
4. Forwarder wake branch: `brightness: max(delta,3)` becomes wake at fixed
   brightness 3 (delta is no longer a brightness value; the crude wake write
   predates B1 and its delta was already dropped from the glide).
5. Deploy the lamp config, re-arm the forwarder, rerun T1 and replay closure,
   then compare v7 vs v8 by hand.

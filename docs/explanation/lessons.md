# About the lessons: design generations and recurring mistakes

This project produced seven dial-behaviour
architectures. Six were retired; none was accepted by the hand test. This document
explains what each generation was, why it died, and the mistake classes that kept
recurring across generations — each with the rule it produced. Commit hashes
identify the evidence; dates identify measurements.

This is explanation, not design guidance. The current design is in
[architecture](architecture.md); measured facts are in the
[hardware reference](../reference/hardware.md). Do not resurrect a retired
mechanism from here: the retired design corpus was deleted (`24b860d`) precisely
because its documentary weight kept pulling work back toward the failed approach.

## Reading success claims

- No build has passed the hand test. The hand is the only release gate
  ([architecture §5](architecture.md#5-discipline-binding)).
- `149a68f` "BASELINE MET" is a machine-verified reproduction of the stock-dial
  pipeline (emulate mode + the community blueprint). It is the floor to beat, and
  that floor has a known defect: it is steppy.
- Contemporaneous success language was falsified at the next iteration three
  times: "real close… knob-scale, not architecture-scale" (then: coasts, rail
  slams, stop-spam); "landings exact" (then: mid-turn stop spam and 7 s radio dead
  windows, `f0bf371`); "proof chain closed, err 0.0 ×2" (`1257e41`; then: the lamp
  was ~6× slow underneath the entire proof chain, `3d84883`).
- Rule: quote a verdict verbatim, with its commit and its scope. Never upgrade a
  scoped, relative or machine claim into acceptance ([M11](#m11--verdict-inflation-when-reading-the-record)).

## The generations

| # | Architecture | Why it died |
|---|---|---|
| E1 | Time-based Move/Stop, speed-classified | Wrong model: change ∝ time, not rotation |
| E2 | Rotation-proportional Steps: HA-side accel, then a firmware coalescer | Feel negative; relative-delta transport loses travel |
| E2.5 | Cumulative-position transport (0xFC00) | Survived — carried into every later design |
| E3 | Velocity-projected render + reliable settle + anchors | Fix-regress whack-a-mole; complexity rejected wholesale |
| E4 | Rail-ramp derived from arrival timing | Never scored; conformance defects found on review |
| E5 | Firmware-stated ramp events + HA stepper | Lost to the OEM on feel; transport-defect grind; corpus retired `24b860d` |
| E6 | Standard-ZCL Steps + fixture glide (current [architecture](architecture.md)) | Live; scoped positive verdict, not accepted |
| E7 | Emulate mode + the stock-dial blueprint (`149a68f`) | The floor; machine-verified only |

**E1 — time-based Move/Stop.** One Move frame starts continuous dimming and the
light interpolates (`ebd26d7`). The speed-adaptive variant "works, but it's
inconsistent: the same physical turn randomly dims at different rates." An
over-dim diagnostic killed it: one 5 s turn dimmed 70% and saturated the rail.
It also produced the first firmware reboot: EmberZNet message-buffer exhaustion
under ~34 rapid APS frames per turn with dual-send (`e888318`). E7's floor is this
model family (the OEM's own), with the stop constant finally measured.

**E2 — rotation-proportional Steps.** First verdict: "very steppy, not very
responsive, spikes of reversals." The v2 spec (`c39b586`) named four faults,
including "speed measured at the wrong end" and "hard spin ≈ 60 APS/s — same order
as the buffer-exhaustion reboot." The Step-delta transport then died on
measurement: ~40% unicast acceptance under spin (`bf27c0b`), APS-ACK "60%
submission failures at normal speed" (`da15e5c`), silent first-frame loss after
EM2 sleep (`47e5d46`).

**E2.5 — cumulative position.** "Delta Steps lose travel on any dropped frame; …
rotation now carries the curved cumulative position — every arriving frame
self-heals all prior loss" (`bbba176`). This is the idea that survived.

**E3 — velocity projection.** Built on measured channel truth (29.1% FaF loss,
6.7% true reorder; `821cfd7`). Settle landed exactly, but projection amplified
arrival jitter, and cutting commands per turn from 300 to 6–28 regressed stalls to
88%.

**E4 — ramp from arrival timing.** "When the dial starts, start the light ramping;
when it stops, stop; when it changes speed, adjust the rate" (`c8d2eec`). Review
found an inert turn-start rate seed and a send-gate comparing frame-to-frame EMA
instead of rate since the last sent command (`f765e7b`). Rejected: a dial must
change the light along a predictable linear relationship to rotation.

**E5 — firmware-stated ramp events.** Founding principle: "nothing about the
rendered curve is derived from arrival timing" (`f765e7b`). A blind A/B against
the stock dial falsified the out-feel-the-OEM thesis: the stock dial was superior
in every way except steppiness. Copying the OEM's two-event shape got close on
paper (`f8b4904`), then failed on 2–4× duplicate deliveries breaking HA
`mode: restart` atomicity, echo misattribution, a never-measured 350 ms debounce,
and a debounce reset on emits instead of detents ("7 s dead windows"). The
architecture's own closing assessment: "parity-by-mitigation, not by simplicity."

**E6 — standard ZCL + fixture glide.** The fade engine passed by eye. Bringing up
the dial side surfaced, in one night: APS-ACK shipped again on the new path
(`a89613a`); duplicate binding-table entries strangling the sleepy radio
(`6cd5f19`); FaF loss 0–45% → the healed-delta render path (`db31f95`); 300 s
long-poll parent staleness (`1f65f1c`); bound-Step head-of-line TX blocking
(`bb6b0f8`); and the lamp's per-tick Weber cap throttling 100 ms glides to
661–913 ms — "the proof chain asserted landing VALUES, never landing TIMES"
(`3d84883`).

## Recurring mistake classes

Check this list before adding a frame class, trusting a constant, building a new
emission path, writing a proof gate, or citing an old note.

<a id="m1"></a>
### M1 — APS-ACK at rotation rates (paid 3×)

Measured as saturating (`da15e5c`), then E5 built on reliable events anyway (choke
retrofitted, `d9adea6`), then the E6 Step path shipped with retries on again
(`a89613a`). **Rule:** no reliable frame class at rotation rates; the
[radio measurements](../reference/wire-protocol.md#radio) govern.

<a id="m2"></a>
### M2 — Buffer-exhaustion reboot (paid 2×)

E1's dual-send reboot (`e888318`) returned under wiggle-storm load in E5. **Rule:**
state worst-case frames/s before adding any frame class. Suite check L2 now pins
it ([invariants](../reference/invariants.md)).

<a id="m3"></a>
### M3 — The first emit after idle dies (solved 4×)

Fixed (`47e5d46`), re-fixed (`0a90cdd`), re-fixed with twin re-fires (`3c22178`),
then re-derived after a reset deleted the fix without porting its lesson
(`09b657f`: a 1.5 s cold response, caught by hand). **Rule:** every new emission
path states its cold-start story at design time.

<a id="m4"></a>
### M4 — Motion derived from arrival timing (3 generations)

"Speed measured at the wrong end" (E2) → projection amplified arrival jitter (E3) →
E4 doubled down → E5 codified the ban. **Rule:** never derive rendered motion from
when frames arrive; the radio reorders and drops.

<a id="m5"></a>
### M5 — Identity-based echo attribution

The v3 spec warned that `this.context.id` in an HA script does not match its own
service-call echoes; an E5 restructure reintroduced it. **Rule:** attribute
self-caused state changes with time-based blackouts, not context identity.

<a id="m6"></a>
### M6 — Relative/delta transports lose travel on this radio

Proven in E2 and cured by cumulative position; the reset re-accepted
relative deltas; re-falsified the same day (`db31f95`, 0–45% loss run-to-run).
**Rule:** render paths consume healed/absolute signals; relative frames are for
direct-bind wire compatibility only.

<a id="m7"></a>
### M7 — Folklore constants

The 350 ms "OEM parity" debounce was never measured (the OEM measures ~103 ms) and
survived several generations. A 200 ms emit window crossed the reset serving a
retired architecture's reliable-storm problem (`a04716d`). **Rule:** every constant
cites a measurement or source ([architecture §5.2](architecture.md#5-discipline-binding)).

<a id="m8"></a>
### M8 — Proof chains verifying the wrong layer (4 instances)

Submission counted as APS delivery (`1b35e45`); a broken lost-frame estimator; a
capture-lag false alarm; landing values asserted but never landing times
(`3d84883`). **Rule:** every gate states which layer it observes; a pass at layer
N proves nothing about N+1.

<a id="m9"></a>
### M9 — Stale learnings outlive their truth

A note that the bench dial was a bare encoder (no face) kept explaining failures
long after the face had been fitted; every bare-shaft explanation built on it was
void. **Rule:** date and scope every environment claim; re-verify a note older
than the current design generation before reasoning from it. This is M7 for prose.

<a id="m10"></a>
### M10 — Reactive patch loops instead of model and proof first (relearned 3×)

Eight deploy-guess-retest cycles produced four new artifact classes; a written
model of the problem came only after a week of reactive patching (`e16bee8`); the
glide engine relearned it at v5 (`fb0d215`). **Rule:** prove before the hand
([architecture §5.0](architecture.md#5-discipline-binding)); the hand tests feel
only.

<a id="m11"></a>
### M11 — Verdict inflation when reading the record

One audit produced three false claims: an "accepted" generation invented from
"BASELINE MET"; a fallback note ("rock-solid + smooth", `e888318`) inflated into a
feel verdict; and the stale M9 note repeated as current. **Rule:** verbatim +
commit + scope, or don't cite.

<a id="m12"></a>
### M12 — A constant change invalidates a distant fix's precondition

The emulate direction hysteresis (`bcb9650`, accumulator zeroed on stop) was sound
under the 350 ms debounce it was built against. Cutting the debounce to 150 ms
(`8eab547`, a different file, days later) made slow hand turns fragment every
~200 ms; every fragment re-decided direction from zero on detent-edge bounce, and
single-direction turns produced up/down Move confetti. No machine test could see
it: injected counts don't bounce. Fix: the accumulator persists across stops, and
the state machine moved to `dial_logic.c`, pinned by host tests whose corpus is
the hand-captured wire pattern (mutation-verified). **Rule:** when changing a
timing constant, grep for logic whose correctness was argued under the old value —
the argument expires, not just the constant.

<a id="m13"></a>
### M13 — Inventing causes under narrative pressure

A lamp firmware OTA completed and the fixture never came back. The firmware was
convicted on timing alone. When the same image later ran correctly on the bare
module in a serial harness, a replacement culprit was invented from an unrelated
detail. The fixture failure stayed unexplained; the discriminating experiment was
reinstallation. Compounding it, the serial "verify" tool was deaf the whole time:
macOS `stty` cannot set 74880 baud and fails silently. **Rules:** a failure
coincident with a deploy earns a hardware differential before a firmware
conviction; never trust a listener that has not demonstrably heard a known-talking
device; an explanation is not evidence — an unexplained failure stays labelled
UNEXPLAINED until an experiment discriminates.

<a id="m14"></a>
### M14 — Following the plan of record starves the product

Effort went into tuning emulate mode (the fallback) while custom mode — the
project's purpose — sat unused. Two mechanisms: the inherited plan ("baseline
first, custom re-earns its way") was executed without surfacing its cumulative
cost; and the phrase "byte-preserved E1744 parity" was repeated as fact long after
`8eab547` falsified it, so emulate work felt like protecting an asset. **Rules:**
emulate mode's only job is the wire contract — feel work goes into custom mode;
doctrine phrases ("untouched", "byte-preserved", "baseline by construction")
expire unless re-verified against the diff, like constants (M7/M9).

<a id="m15"></a>
### M15 — Counting ticks as time (paid 2×)

Emulate's direction decay counted ticks and never ran during sleep (the slow side;
fixed on wall-clock, `19d425c`). Then the custom coalescer counted ticks while
encoder EXTI wakes fired immediate extra ticks (the fast side): the 90 ms window
collapsed ~3×, the wire measured 20–31 frames/s against an ~11/s budget, and the
30 ms start gate shrank to ~6 ms. Only a hand session found it: the injector makes
no EXTI edges, so it measured a perfect 89 ms cadence in the same hour the hand
measured 39 ms. Fix: the coalescer takes caller-supplied wall-clock elapsed ms;
storm tests in `test_dial_logic.c` pin it. **Rule:** a tick is a call, not a clock
— every duration is wall-clock ms, and every time-dependent mechanism states at
design time how it behaves when ticks run fast (EXTI storm) and slow (EM2 sleep).

<a id="m16"></a>
### M16 — A new path ships without the hardening an old path earned (paid 2×)

Emulate earned a direction machine from the M12 bounce failure (`bcb9650`:
accumulator, deadband, never-starts-backwards). Custom mode's input path shipped
with no direction filter and faithfully rendered raw encoder bounce as lamp
backsteps. Same shape as M3 (a cold-start fix deleted with its corpus) and M1's
third payment. **Rule:** a new path through input, emission or render states at
design time which earned hardenings apply — bounce, cold start, radio budget,
wall-clock time. The absence of each is a written decision, not an omission.

<a id="m17"></a>
### M17 — A hardware story built on someone else's board

The external-flash investigation assumed the flash ran from module VDD, per a
community teardown schematic of a similar board — although the layout was known
not to match. Each step built on the last: "dying die" → brownout wedge → degrading
R14/C18 → "open feed" → hotwire → chip swap → "a series part burns open under
write load". All wrong; it cost a chip swap, two VCC hotwires and about three
months with OTA parked. On the ICC-A-1, **PF3 is the flash's supply switch**
(public for years in a community README; the FCC ID was known from the start). Our
firmware never drove it, so the chip ran on SPI-line leakage: reads mostly worked,
erase and program starved. Proof (an original IS25LQ020B): PF3 low →
JEDEC `00 00 00`; PF3 high → `9D 40 12`, clean 4 KB erase, 64-byte all-zero
program, re-erase. Fix: `e568792`.

IKEA's own bootloader had the answer in plain sight: `GPIO_PinModeSet(PF3,
PushPull, 1)` in its storage init hook, beyond the SPI init routine the first
decode stopped at.

The same error then repeated on the OTA takeover: a note that "IKEA OTA images are
signed" was overridden on one fact (the bootloader shows no enforce bits), and four
~95-minute takeover runs followed. A full decompile found the gate one layer up —
the stock app's installer verifies an ECDSA-P256 signature
([stock firmware](../reference/stock-firmware.md)).

**Rules:** (1) a schematic or teardown of a *similar* board is a hypothesis —
confirm the part revision (FCC filing, silk, vendor docs) before reasoning from it;
(2) when OEM firmware works on the same hardware and ours doesn't, disassemble ALL
of the OEM's handling of the peripheral (init, power, shutdown hooks), not the
first routine that answers the question asked; (3) name the load-bearing
assumption ("flash VCC = VDD") and test it directly and cheaply — here a 10-minute
SWD GPIO experiment — before any rework; (4) a story that keeps gaining epicycles
is the signal to re-question its root; (5) a prior claim is evidence — refute it by
decompiling the whole path, not the first layer that looks permissive.

## What transferred, and the blind spots

What survived across generations: the measured radio ledger (quoted verbatim from
E2 into later specs and into the [hardware reference](../reference/hardware.md));
the cumulative, self-healing transport (E2.5 → E3 → healed delta); and the tooling
lineage (capture scorecards → A/B compare → injector, replay, simulator), each of
which outlived the design it was built for.

Two blind spots, both demonstrated. **Lessons encoded only in code die with the
code** (M3: the twin re-fire fix was deleted with the corpus it lived in).
**Lessons encoded in notes outlive their truth** (M9). The cure for the first is
writing measured facts into reference docs and pinning fixes with executable
tests; the cure for the second is dating, scoping and re-verifying.

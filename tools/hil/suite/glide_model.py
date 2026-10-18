"""Faithful port of the ESPHome glide PUBLISH/YIELD STATE MACHINE from
deploy/esphome/common-light-glide.yaml (two api services + the 16ms interval
lambda, yaml:65-186).

tools/sim/glide_sim.py is the reference for the ramp ARITHMETIC (TAU latch,
smooth cap, per-tick step) and stays authoritative for that; this module
borrows that arithmetic verbatim (yaml:73 says the lambda "IS the EXACT
arithmetic of tools/sim/glide_sim.py") but additionally models what
glide_sim.py does NOT: the light on/off gate, the api-service inline yield
check, and the publish-tick snapshot refresh — the state the two hand-costing
bugs (GLIDE-1 / fix 26fc211, GLIDE-4 / fix db18cbd) lived in.

Units: brightness FRACTIONS 0.0-1.0, matching yaml's light_call current_values
scale (lv.get_brightness()), not raw 0-254 counts. Raw-unit call sites
(glide_step delta, glide_to target, external_write brightness) accept raw
0-254 ints/floats and convert internally, mirroring the yaml lambdas'
`/ 255.0f` conversions.

Each public method's docstring cites the yaml line range it mirrors.

Bug-reproduction flags (bug_*, all default False/None = the FIXED, correct
behavior mirroring the current yaml exactly): these let the regression tests
in test_t0_glide_model.py rebuild each historical bug bit-for-bit and prove
the pin actually catches it (mutation testing) without a second copy of the
state machine.
"""

TAU = 0.25                     # s — latched time-to-target (yaml)
# v8 PERCEPTUAL DELTA constants (B1 2026-07-11) — mirror yaml/glide_sim.py.
# Positions/units here are RAW 0-254 (the p mapping is unit-space; callers
# convert fractions at the boundary, same as the yaml lambda's *255.0f).
import math as _math
P_FULL = 254.0
P_KNEE = 40.0
P_FLOOR = 1.0
P_SPAN = P_KNEE - P_FLOOR
P_A = (P_FULL - P_SPAN) / _math.log(254.0 / P_KNEE)


def p_to(b_u):
    """brightness units -> perceptual position (wire units); yaml v8 block."""
    if b_u < P_KNEE:
        return b_u - P_FLOOR
    return P_SPAN + P_A * _math.log(b_u / P_KNEE)


def p_from(u):
    """perceptual position -> brightness units; yaml v8 block."""
    if u < P_SPAN:
        return P_FLOOR + u
    return P_KNEE * _math.exp((u - P_SPAN) / P_A)
# v7 LOG-SPACE (2026-07-09): rate in nats/s; ratios are scale-free so the
# fraction-vs-units representation difference vanishes in log space.
LOG_RATE_FLOOR = 0.30           # nats/s (yaml v7)
LOG_RATE_MAX = 26.0             # nats/s (yaml v7)
DARK_KNEE = 40.0 / 255.0        # fraction — visibility knee (yaml v7.2)
DARK_RATE = 130.0 / 255.0       # fraction/s — brisk linear BOTH ways (v7.3)
RATE_MAX = 1200.0 / 255.0       # fraction/s slam guard (yaml:163: 1200.0f/255.0f)
FLOOR = 1.0 / 255.0             # yaml:96/:127/:169
CEIL = 254.0 / 255.0            # yaml:95/:126
REMOTE_EPS = 0.0001             # yaml:88/:120/:148 fabsf(...) > 0.0001f
PUBLISH_PERIOD_MS = 100         # yaml:181 now - glide_pub_ms >= 100


class GlideModel:
    """Mirrors the globals block (yaml:39-63): glide_target, glide_rate,
    glide_active, glide_last_ms, glide_remote_snap, glide_pub_ms — plus the
    light's current_values (self.cur / self.is_on) and remote_values
    (self.remote_brightness / self.remote_on) that the lambda reads via
    id(${glide_light_id}).current_values / .remote_values.
    """

    def __init__(self, start_brightness_raw, on=True, *,
                 bug_no_publish_snap_refresh=False,
                 bug_skip_step_yield_check=False,
                 bug_step_ignores_off_gate=False,
                 bug_tick_ignores_off_gate=False,
                 bug_coarse_remote_threshold=None,
                 bug_linear_delta=False):
        b = float(start_brightness_raw) / 255.0
        self.cur = b                       # current_values.get_brightness()
        self.is_on = bool(on)              # current_values.is_on()
        self.remote_brightness = b         # remote_values.get_brightness()
        self.remote_on = bool(on)          # remote_values.is_on()

        # globals (yaml:40-63)
        self.target = 0.0
        self.rate = 0.0
        self.active = False
        self.last_ms = 0
        self.remote_snap = -1.0
        self.pub_ms = 0

        # GLIDE-1 (fix 26fc211): skip the yaml:182 snapshot refresh on publish.
        self._bug_no_publish_snap_refresh = bug_no_publish_snap_refresh
        # GLIDE-2: skip the yaml:84-91 / :114-123 inline yield check in the
        # api services, as if only the interval (yaml:146-150) yielded.
        self._bug_skip_step_yield_check = bug_skip_step_yield_check
        # GLIDE-3a: skip the yaml:79/:113 off-inert early return in the services.
        self._bug_step_ignores_off_gate = bug_step_ignores_off_gate
        # GLIDE-3b: skip the yaml:145 off-inert clear in the interval.
        self._bug_tick_ignores_off_gate = bug_tick_ignores_off_gate
        # GLIDE-4 (fix db18cbd): replace the threshold-free yaml:148 compare
        # (REMOTE_EPS, effectively float-equality) with a coarse deadband, as
        # if the yield check required accumulated drift before firing.
        self._bug_coarse_remote_threshold = bug_coarse_remote_threshold
        # GLIDE-8 (B1 v8): apply deltas linearly in brightness (the pre-v8
        # law) instead of in perceptual position space.
        self._bug_linear_delta = bug_linear_delta

    # ---- shared helpers -------------------------------------------------

    def _remote_now(self):
        """yaml:85-86/:117-118/:146-147:
        remote_values.is_on() ? get_brightness() : -2.0f"""
        return self.remote_brightness if self.remote_on else -2.0

    def _service_yield_check(self):
        """The block duplicated verbatim in glide_step (yaml:84-91) and
        glide_to (yaml:114-123): an external write since the last arm wins,
        clearing glide_active so the caller re-bases from current position."""
        if self._bug_skip_step_yield_check:
            return
        remote_now = self._remote_now()
        if self.active and abs(remote_now - self.remote_snap) > REMOTE_EPS:
            self.active = False

    def _arm(self, tgt, now_ms):
        """Shared tail of glide_step (yaml:97-105) and glide_to (yaml:128-135):
        clamp already applied by caller; latch rate, stamp clocks, re-snapshot,
        arm."""
        import math
        cur = self.cur
        r = abs(math.log(tgt) - math.log(cur)) / TAU
        if r < LOG_RATE_FLOOR:
            r = LOG_RATE_FLOOR
        if r > LOG_RATE_MAX:
            r = LOG_RATE_MAX
        self.target = tgt
        self.rate = r
        self.last_ms = now_ms
        self.remote_snap = self._remote_now()
        self.active = True

    # ---- api services -----------------------------------------------------

    def glide_step(self, delta_raw, now_ms):
        """api service glide_step (yaml:67-105). duration_ms is accepted but
        ignored by the real service (yaml:18, :70); this port omits the
        parameter entirely since it has no effect on state."""
        if not self.is_on and not self._bug_step_ignores_off_gate:
            return                                          # yaml:79
        self._service_yield_check()                          # yaml:84-91
        cur = self.cur
        base = self.target if self.active else cur           # yaml:93
        if self._bug_linear_delta:
            tgt = base + (delta_raw / 255.0)                 # pre-v8 law
        else:
            # v8 perceptual accumulation (yaml v8 block): fraction -> units,
            # position space, clamp [0, P_FULL], back to fraction.
            u = p_to(base * 255.0) + delta_raw
            u = min(P_FULL, max(0.0, u))
            tgt = p_from(u) / 255.0
        tgt = min(CEIL, max(FLOOR, tgt))                      # yaml clamps
        self._arm(tgt, now_ms)

    def glide_to(self, target_raw, now_ms):
        """api service glide_to (yaml:106-135)."""
        if not self.is_on and not self._bug_step_ignores_off_gate:
            return                                          # yaml:113
        self._service_yield_check()                          # yaml:114-123
        tgt = target_raw / 255.0
        tgt = min(CEIL, max(FLOOR, tgt))                      # yaml:126-127
        self._arm(tgt, now_ms)

    # ---- test-harness stand-in for an independent light call -------------

    def external_write(self, brightness_raw=None, on=None, publish=True):
        """NOT part of the yaml — a stand-in for some other caller (another
        automation, the HA UI, a wire echo) performing its own light call
        between glide ticks, the way the real engine's yield checks assume.
        A real light call transitions current_values immediately (transition
        length 0, same as glide's own calls); publish=False models a call
        that flips current_values without flushing remote_values yet (the
        scenario yaml:145's explicit off-check exists for, independent of
        the yaml:148-150 remote-snapshot yield check)."""
        if on is not None:
            self.is_on = on
            if publish:
                self.remote_on = on
        if brightness_raw is not None:
            b = brightness_raw / 255.0
            self.cur = b
            if publish:
                self.remote_brightness = b

    # ---- interval: 16ms tick ----------------------------------------------

    def tick(self, now_ms):
        """interval lambda (yaml:137-186). Computes dt from now_ms - last_ms,
        exactly as `millis()` does on-device; caller advances now_ms by the
        real tick period (16 on-device)."""
        if not self.active:
            return None                                       # yaml:141

        if not self.is_on:                                    # yaml:145
            if self._bug_tick_ignores_off_gate:
                pass
            else:
                self.active = False
                return None

        remote_now = self._remote_now()                        # yaml:146-147
        thresh = (REMOTE_EPS if self._bug_coarse_remote_threshold is None
                  else self._bug_coarse_remote_threshold)
        if abs(remote_now - self.remote_snap) > thresh:         # yaml:148-150
            self.active = False
            return None

        cur = self.cur
        dt = (now_ms - self.last_ms) / 1000.0                   # yaml:153
        self.last_ms = now_ms                                    # yaml:154
        if dt <= 0.0 or dt > 0.5:                                # yaml:155
            return None

        import math
        err_log = math.log(self.target) - math.log(cur)          # v7
        done = False
        if cur < DARK_KNEE:                                      # v7.3 dark band
            rate_u = max(DARK_RATE, DARK_KNEE * self.rate)       # v7.3.1 continuity
            step_u = min(rate_u * dt, abs(self.target - cur))
            nxt = cur + (step_u if err_log > 0 else -step_u)
            if abs(self.target - nxt) < 1e-9:
                nxt = self.target
                done = True
        else:
            dstep = self.rate * dt
            if abs(err_log) <= dstep:                            # v7 land
                nxt = self.target
                done = True
            else:
                nxt = cur * math.exp(dstep if err_log > 0 else -dstep)
                ucap = RATE_MAX * dt                             # top-end unit guard
                if abs(nxt - cur) > ucap:
                    nxt = cur + (ucap if err_log > 0 else -ucap)
        if nxt < FLOOR:
            nxt = FLOOR

        # call.perform() with transition_length 0 always updates
        # current_values immediately, regardless of the publish flag
        # (yaml:170-172, :185).
        self.cur = nxt

        pub = done or (now_ms - self.pub_ms >= PUBLISH_PERIOD_MS)  # yaml:181
        if pub:
            self.pub_ms = now_ms
            if not self._bug_no_publish_snap_refresh:
                self.remote_snap = nxt                             # yaml:182 (GLIDE-1 fix)
            # a publishing perform() sets remote_values regardless of the
            # snapshot-refresh fix above (yaml:178-180 comment) — this is
            # what makes the un-refreshed snapshot go stale and self-cancel.
            self.remote_brightness = nxt
            self.remote_on = True

        if done:
            self.active = False                                   # yaml:186
        return nxt

"""Tier 0 — z2m external converter pins (INVENTORY CONV-3,5,6,7,8). No bench needed.

CONV-3 is evaluated for real: the wrap-safe delta expression is extracted verbatim
from fz_rotation.convert via regex and run in node, so a formula regression fails
loudly instead of testing a hand-copied stand-in. CONV-5/6/7/8 are static source
assertions — their pins are literal strings/flags, not runtime behaviour.
"""
import json
import re
import shutil
import subprocess

import pytest

from conftest import REPO

pytestmark = pytest.mark.t0

MJS = REPO / "deploy" / "z2m" / "external_converters" / "symfonisk-dial.mjs"


@pytest.fixture(scope="module")
def src():
    return MJS.read_text()


# ---------- CONV-3: wrap-safe healed delta (node-evaluated) ----------

def _extract_delta_expr(src_text):
    """Pull the RHS of `delta = ((pos - st.pos[axis] ...) ...);` out of
    fz_rotation.convert. Only one assignment in the file matches this shape
    (the other `delta =` is `let delta = null;`)."""
    m = re.search(r"delta = (\(\(pos[^;]*);", src_text)
    assert m, "wrap-safe delta expression not found in fz_rotation.convert — source shape changed"
    return m.group(1)


def _run_delta_cases(expr, cases):
    """Evaluate the extracted expression in node for each {pos, prev} case."""
    node = shutil.which("node")
    if not node:
        pytest.skip("node not on PATH")
    script = f"""
const cases = {json.dumps(cases)};
const axis = 0;
const out = cases.map(({{pos, prev: prevVal}}) => {{
    const st = {{ pos: [prevVal, null] }};
    return {expr};
}});
console.log(JSON.stringify(out));
"""
    r = subprocess.run(
        [node, "--input-type=module", "-e", script],
        capture_output=True, text=True, timeout=15,
    )
    assert r.returncode == 0, r.stdout + r.stderr
    return [int(x) for x in re.findall(r"-?\d+", r.stdout)]


def test_conv3_wrap_safe_delta(src):
    expr = _extract_delta_expr(src)
    # (prev, pos, expected true displacement)
    cases = [
        {"prev": 32760, "pos": -32764},  # forward wrap: raw 32760->32772, displacement +12
        {"prev": -32760, "pos": 32764},  # backward wrap: raw -32760->-32772, displacement -12
        {"prev": 100, "pos": 112},       # no wrap sanity: plain +12
    ]
    expected = [12, -12, 12]
    got = _run_delta_cases(expr, cases)
    assert got == expected, f"expr={expr!r} got={got} expected={expected}"


# ---------- CONV-5: Move/Stop action strings (static) ----------

def test_conv5_move_strings(src):
    m = re.search(
        r"t === 'commandMove' \|\| t === 'commandMoveWithOnOff'\)\s*\{.*?"
        r"action: msg\.data\.movemode === 0 \? 'brightness_move_up' : 'brightness_move_down',",
        src, re.S,
    )
    assert m, "commandMove movemode 0/1 -> brightness_move_up/down mapping not found"


def test_conv5_stop_string(src):
    m = re.search(
        r"t === 'commandStop' \|\| t === 'commandStopWithOnOff'\)\s*\{\s*"
        r"return \{ action: 'brightness_stop' \};\s*\}",
        src,
    )
    assert m, "commandStop -> brightness_stop mapping not found"


# ---------- CONV-6: quirkCheckinInterval(300) present in extend (static) ----------

def test_conv6_quirk_checkin_interval(src):
    m = re.search(r"extend:\s*\[gestureClusterExtend,\s*quirkCheckinInterval\(300\)\]", src)
    assert m, "quirkCheckinInterval(300) not found in extend[]"


# ---------- CONV-7: every 0xFC00 attr carries write: true (static) ----------

def test_conv7_all_attrs_writable(src):
    m = re.search(r"attributes:\s*\{(.*?)\n\s*\},\n\s*commands:", src, re.S)
    assert m, "attributes: {...} block not found in gestureClusterExtend"
    attr_lines = [
        line for line in m.group(1).splitlines()
        if line.strip() and not line.strip().startswith("//")
    ]
    expected_attrs = [
        "lvl_gain_x16", "lvl_accel_max_x10", "ct_gain_x16", "ct_accel_max_x10",
        "accel_c_slow", "accel_c_fast", "emit_window_ms", "inject_rotation", "set_mode",
    ]
    assert len(attr_lines) == len(expected_attrs), attr_lines
    for name, line in zip(expected_attrs, attr_lines):
        assert line.strip().startswith(f"{name}:"), f"expected {name}, got: {line}"
        assert "write: true" in line, f"attr not writable: {line}"


# ---------- CONV-8: action_seq from zclTransactionSequenceNumber (static) ----------

def test_conv8_action_seq_source(src):
    assert "const seq = msg.meta.zclTransactionSequenceNumber" in src
    assert "action_seq: seq" in src


# ---------- CONV-9: TSN seq gate (node-evaluated, whole fz_rotation machine) ----------
#
# Origin 2026-07-11 (first custom hand session): FaF reorder manufactures a
# phantom down/up delta pair from a stale frame — visible as rail "waver".
# The gate: forward TSN (+1..+64) accepts; stale/dup (0/-1..-64) drops the
# delta WITHOUT touching state (newest position still heals); anything else
# (the observed +129 jumps, reboots) reseeds silently. Mutation check: the
# pre-gate converter emits -7 on the stale frame below; this test requires
# its absence AND the healing diff on the next in-order frame.

def _extract_fz_rotation(src_text):
    m = re.search(r"(const rotLast = new Map\(\).*?\n\};)", src_text, re.S)
    assert m, "rotLast..fz_rotation block not found — source shape changed"
    return m.group(1)


def test_conv9_seq_gate(src):
    node = shutil.which("node")
    if not node:
        pytest.skip("node not on PATH")
    block = _extract_fz_rotation(src)
    script = f"""
const DIAL_GESTURE_CLUSTER = 'stub';  // fz block references it in `cluster:`
{block}
const meta = {{ device: {{ ieeeAddr: '0xtest' }} }};
const feed = (seq, pos) => fz_rotation.convert(null,
    {{ data: {{ axis: 0, pos }}, meta: {{ zclTransactionSequenceNumber: seq }} }},
    null, null, meta);
const out = [];
const push = (label, r) => out.push([label, r && ('action_delta' in r) ? r.action_delta : null]);
push('seed',        feed(10, 100));   // first frame: seeds, no delta
push('fwd1',        feed(11, 107));   // +7
push('fwd2',        feed(12, 114));   // +7
push('burst',       feed(14, 128));   // +14 (TSN skip = loss, healed by diff)
push('stale',       feed(13, 121));   // REORDERED stale: must emit NO delta
push('heal',        feed(15, 135));   // +7 from 128 — state untouched by stale
push('dup',         feed(15, 135));   // exact dup: no delta
push('jump60',      feed(75, 300));   // real gap (15->75 = +60 mod128): reseed
push('postjump',    feed(76, 307));   // +7 — normal after reseed
push('toward127',   feed(126, 400));  // discontinuity again (+50): reseed
push('at127',       feed(127, 407));  // +7 — last TSN before the stack wrap
push('wrap128',     feed(0, 414));    // EmberZNet wraps at 128: 127->0 == +1
                                      // FORWARD (the '+129 jump' mystery,
                                      // EXPLAINED 2026-07-11) — must diff, +7
console.log(JSON.stringify(out));
"""
    r = subprocess.run(
        [node, "--input-type=module", "-e", script],
        capture_output=True, text=True, timeout=15,
    )
    assert r.returncode == 0, r.stdout + r.stderr
    got = dict(json.loads(r.stdout.strip()))
    expected = {
        "seed": None, "fwd1": 7, "fwd2": 7, "burst": 14,
        "stale": None, "heal": 7, "dup": None,
        "jump60": None, "postjump": 7, "toward127": None, "at127": 7,
        "wrap128": 7,
    }
    assert got == expected, f"got={got} expected={expected}"


# ---------- CONV-10: down deltas pass UNSCALED (node-evaluated) ----------
#
# 2026-07-13: the 76/88 down-equalization was REMOVED after the encoder
# refurb (asymmetry measured symmetric: ~111 up / ~115 down). This pin
# inverts: down (negative) deltas must now pass through 1:1 — a silent
# revival of the old scale would shrink genuine down-travel by 14%.

def test_conv10_down_passthrough(src):
    node = shutil.which("node")
    if not node:
        pytest.skip("node not on PATH")
    block = _extract_fz_rotation(src)
    script = f"""
const DIAL_GESTURE_CLUSTER = 'stub';
{block}
const meta = {{ device: {{ ieeeAddr: '0xtest' }} }};
const feed = (seq, pos) => fz_rotation.convert(null,
    {{ data: {{ axis: 0, pos }}, meta: {{ zclTransactionSequenceNumber: seq }} }},
    null, null, meta);
feed(1, 1000);
let up = 0, down = 0;
let pos = 1000, seq = 1;
for (let i = 0; i < 20; i++) {{
    pos -= 7; seq = (seq + 1) % 128;
    const r = feed(seq, pos);
    if (r && 'action_delta' in r) down += r.action_delta;
}}
for (let i = 0; i < 10; i++) {{
    pos += 7; seq = (seq + 1) % 128;
    const r = feed(seq, pos);
    if (r && 'action_delta' in r) up += r.action_delta;
}}
console.log(JSON.stringify({{ up, down }}));
"""
    r = subprocess.run(
        [node, "--input-type=module", "-e", script],
        capture_output=True, text=True, timeout=15,
    )
    assert r.returncode == 0, r.stdout + r.stderr
    got = json.loads(r.stdout.strip())
    assert got["down"] == -140, got   # 20 x -7, UNSCALED
    assert got["up"] == 70, got

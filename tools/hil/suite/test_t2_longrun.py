"""Tier 2 — long-run substrate checks (docs/reference/invariants.md L1-L3).

Scheduled/overnight; not part of the per-flash ritual. Run explicitly:
    uv run --project tools/hil/suite pytest tools/hil/suite -m t2
"""
import time

import pytest

import budgets as B
from conftest import Capture, inject

pytestmark = pytest.mark.t2


def test_l1_parent_staleness():
    """Two injections STALE_SPACING_S apart; the second must not show the
    rejoin-flush signature (1f65f1c: whole turn buffered through a ~1-1.5s
    rejoin). Injector runs minutes apart are exactly the blind spot the rig
    had — 'a warm bias in the rig, now understood'."""
    cap = Capture([B.DIAL_TOPIC])
    try:
        inject(20, 600)
        time.sleep(3)
        assert cap.events, "warm-up injection produced nothing"
        time.sleep(B.STALE_SPACING_S)
        mark = time.time() * 1000
        inject(20, 600)
        time.sleep(6)
        evs = cap.since(mark, topic=B.DIAL_TOPIC)
        assert evs, "post-idle injection produced nothing — parent aged us out"
        first_latency = evs[0][0] - mark
        assert first_latency < 4000, (
            f"first frame {first_latency:.0f}ms after arm — stale-parent "
            "rejoin signature (1f65f1c)"
        )
    finally:
        cap.stop()


def test_l2_overwhelm_no_reboot():
    """WIGGLE_SECONDS of back-to-back max-rate injection bursts; a
    device_announce on zigbee2mqtt/bridge/event for the dial IEEE = it
    rebooted = FAIL (#7 buffer exhaustion; s19 'the P4-era failure mode,
    back'). Positive-direction bursts only (injector arm math is unsigned);
    the radio load, not the direction pattern, is the stressor."""
    cap = Capture([B.DIAL_TOPIC, "zigbee2mqtt/bridge/event"])
    try:
        t0 = time.monotonic()
        while time.monotonic() - t0 < B.WIGGLE_SECONDS:
            inject(60, 900)
            time.sleep(1.1)
        time.sleep(8)  # let any death rattle / rejoin surface
        announces = [
            p for _, topic, p in cap.events
            if topic == "zigbee2mqtt/bridge/event"
            and "device_announce" in p and B.DIAL_IEEE.lower() in p.lower()
        ]
        assert not announces, (
            f"dial rejoined during wiggle-torture ({len(announces)} announce(s)) "
            "— reboot under radio load, the #7/s19 class"
        )
        # liveness after the storm
        mark = time.time() * 1000
        inject(10, 400)
        time.sleep(4)
        assert cap.since(mark, topic=B.DIAL_TOPIC), "dial dead after wiggle-torture"
    finally:
        cap.stop()


def test_l3_radio_weather_report():
    pytest.skip("report-only: overnight hole-distribution capture not yet "
                "implemented (invariants.md L3 — trend, not gate)")

"""Tier 0 — conftest.inject() and slothooks.py unit pins (BENCH-9, SRING)."""
import sys
import types

import pytest

from conftest import REPO

pytestmark = pytest.mark.t0

sys.path.insert(0, str(REPO / "tools" / "hil"))
import conftest as suite_conftest  # noqa: E402  (BENCH-9 target module)


# ---------------------------------------------------------------------------
# BENCH-9: conftest.inject() accepts negative counts — the guard is
# `assert counts != 0`, not a sign check. Monkeypatch subprocess.run so no
# real swd-inject.sh invocation happens; only the assertion logic is tested.
# ---------------------------------------------------------------------------

def test_bench9_negative_counts_do_not_raise(monkeypatch):
    seen = {}

    def fake_run(argv, capture_output, text, timeout, cwd):
        seen["argv"] = argv
        return types.SimpleNamespace(stdout="armed: ok\n", stderr="")

    monkeypatch.setattr(suite_conftest.subprocess, "run", fake_run)
    t = suite_conftest.inject(-5, 100)
    assert isinstance(t, float)
    assert "-5" in seen["argv"]


def test_bench9_zero_counts_still_raises(monkeypatch):
    def fake_run(argv, capture_output, text, timeout, cwd):
        return types.SimpleNamespace(stdout="armed: ok\n", stderr="")

    monkeypatch.setattr(suite_conftest.subprocess, "run", fake_run)
    with pytest.raises(AssertionError):
        suite_conftest.inject(0, 100)


# ---------------------------------------------------------------------------
# SRING: slothooks.py storage-forensic-ring decoder pins (OTA campaign 1b).
# The 12-byte little-endian sring_ev_t layout and the flag/status packing
# must match dial_custom.c exactly — a drift here silently misreads forensics.
# ---------------------------------------------------------------------------
import struct  # noqa: E402

import slothooks  # noqa: E402  (tools/hil already on sys.path above)


def test_sring_decode_layout_and_flags():
    # write at 0x1000 len 38, busy-at-entry + readback-diff, status OK
    ev1 = struct.pack("<IIHBB", 1234, 0x1000, 38, 0x31, 0x00)
    # eraseRaw at 0x0 len 4096, status 0x0403 (NEEDS_ERASE packs to 0x43)
    ev2 = struct.pack("<IIHBB", 5678, 0x0, 4096, 0x02, 0x43)
    evs = slothooks.sring_decode(ev1 + ev2, 2)
    assert evs[0]["op"] == "writeRaw"
    assert evs[0]["off"] == 0x1000 and evs[0]["len"] == 38
    assert set(evs[0]["flags"]) == {"busy-at-entry", "READBACK-DIFF"}
    assert evs[0]["st"] == 0
    assert evs[1]["op"] == "eraseRaw"
    assert evs[1]["st"] == 0x0403
    assert evs[1]["flags"] == []


def test_sring_status_pack_unpack_roundtrip():
    # firmware packs: ((st>>8)&0xF)<<4 | (st&0xF); decoder must invert it
    # for the storage error class (0x04xx) and init class (0x01xx)
    for code in (0x0401, 0x0402, 0x0403, 0x0406, 0x0102):
        packed = (((code >> 8) & 0xF) << 4) | (code & 0xF)
        ev = struct.pack("<IIHBB", 0, 0, 0, 0x01, packed)
        assert slothooks.sring_decode(ev, 1)[0]["st"] == code

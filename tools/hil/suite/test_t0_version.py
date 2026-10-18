"""Tier 0: release version single-source + OTA index generation.

VERSION (semver) is the source; dial.slcp's FIRMWARE_VERSION must be its
encoding major<<24|minor<<16|patch<<8 (the OTA fileVersion). The index is built
from the OTA header by tools/make-ota-index.py."""
import hashlib
import json
import re
import struct
import subprocess
import sys

import pytest

from conftest import REPO

pytestmark = pytest.mark.t0

DEPLOYED_LEGACY_VERSION = 14  # bare-integer versions already on dials
SEMVER = re.compile(r"^(0|[1-9]\d*)\.(0|[1-9]\d*)\.(0|[1-9]\d*)$")


def encode(semver):
    major, minor, patch = map(int, SEMVER.match(semver).groups())
    return (major << 24) | (minor << 16) | (patch << 8)


def _version():
    return (REPO / "VERSION").read_text().strip()


def _slcp_version():
    text = (REPO / "firmware/dial/dial.slcp").read_text()
    m = re.search(r"EMBER_AF_PLUGIN_OTA_CLIENT_POLICY_FIRMWARE_VERSION\s*\n\s*value:\s*(\d+)", text)
    return int(m.group(1))


def test_version_is_semver():
    assert SEMVER.match(_version()), f"VERSION {_version()!r} is not MAJOR.MINOR.PATCH"
    assert all(int(p) < 256 for p in _version().split(".")[1:]), "minor/patch must fit the encoding"


def test_slcp_firmware_version_matches_version_file():
    assert _slcp_version() == encode(_version()), (
        f"dial.slcp FIRMWARE_VERSION {_slcp_version()} != encode({_version()}) = {encode(_version())}")


def test_version_above_deployed_integer_versions():
    assert encode(_version()) > DEPLOYED_LEGACY_VERSION


def _fake_ota(path, manuf, itype, fver, payload=b"\xAA" * 100):
    hdr = struct.pack("<IHHHHHIH32sI", 0x0BEEF11E, 0x0100, 56, 0, manuf, itype, fver, 2,
                      b"test", 56 + len(payload))
    path.write_bytes(hdr + payload)


def test_make_ota_index_from_header_not_mode_gated(tmp_path):
    """Our images must reach the dial in EITHER mode. Its Basic modelId follows
    the mode (E1744 in emulate), so a modelId filter made emulate-mode dials
    invisible to OTA (2026-10-13). Match on manufacturerCode + imageType only;
    every field comes from the OTA header."""
    ota = tmp_path / "dial-v9.8.7.ota"
    _fake_ota(ota, manuf=0x1002, itype=0xD1A1, fver=0x00090807)
    out = tmp_path / "index.json"
    tool = [sys.executable, str(REPO / "tools/make-ota-index.py"), str(ota), "-o", str(out)]

    subprocess.run(tool + ["--url-base", "https://example.test/dl/v9.8.7/"], check=True)
    (entry,) = json.loads(out.read_text())
    assert "modelId" not in entry
    assert entry == {
        "url": "https://example.test/dl/v9.8.7/dial-v9.8.7.ota",
        "force": False,
        "fileVersion": 0x00090807,
        "fileSize": ota.stat().st_size,
        "manufacturerCode": 0x1002,
        "imageType": 0xD1A1,
        "sha512": hashlib.sha512(ota.read_bytes()).hexdigest(),
    }

    subprocess.run(tool + ["--local"], check=True)
    assert json.loads(out.read_text())[0]["url"] == "ota/dial-v9.8.7.ota"


def test_make_ota_index_rejects_non_ota(tmp_path):
    bad = tmp_path / "x.ota"
    bad.write_bytes(b"\x00" * 80)
    r = subprocess.run([sys.executable, str(REPO / "tools/make-ota-index.py"), str(bad),
                        "--local", "-o", str(tmp_path / "i.json")], capture_output=True)
    assert r.returncode != 0


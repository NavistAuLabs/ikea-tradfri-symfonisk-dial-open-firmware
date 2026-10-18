"""Tier 0 static pins — source/build-tree assertions for solved problems whose
fix is a literal constant, guard line, or structural property. Each cites its
fix commit. No bench needed. (Mined inventory: FW-2,3,12,19,20,21,22,23,26,34;
GLIDE-7; HA-2,3.)"""
import json
import re
from pathlib import Path

import pytest

import budgets as B
from conftest import REPO

pytestmark = pytest.mark.t0


def _read(rel):
    return (REPO / rel).read_text()


# ---------- build system traps ----------

def test_build_preserve_trap_regens():
    """slc regen preserves stale generated files; build.sh must force-remove
    all three known trap files every build (125e9cc, 00996c8, bf38f95)."""
    src = _read("firmware/build.sh")
    for trap in ("zcl_config.zap", "zigbee_device_config.h",
                 "end-device-support-config.h"):
        assert re.search(rf"rm\s+-f[^\n]*{re.escape(trap)}", src), (
            f"build.sh no longer force-removes {trap} — the preserve-trap "
            "class ships stale config silently"
        )


def test_build_source_overlay_every_build():
    """slc copies authored sources once then preserves stale copies; build.sh
    must overlay firmware/dial/*.c/h into the gen dir EVERY build (125e9cc:
    'edits silently didn't propagate — bit me once')."""
    src = _read("firmware/build.sh")
    assert re.search(r"cp[^\n]*firmware/dial/\*\.c", src) or \
           re.search(r"cp[^\n]*\$\{?SRC\w*\}?/\*\.c", src) or \
           re.search(r"cp[^\n]*dial/\*\.[ch]", src), (
        "build.sh no longer overlays authored sources on regen"
    )


# ---------- firmware constants with capture-cited values ----------

def test_lvl_rate_e1744_parity():
    """LVL_RATE 195 = measured E1744 Move rate (bcb9650, docs/explanation/research/oem-characterization.md)."""
    src = _read("firmware/dial/dial_action.c")
    assert re.search(r"#define\s+LVL_RATE\s+195\b", src), (
        "LVL_RATE != 195 — E1744 rate parity broken (bcb9650)"
    )


def test_rotate_idle_105ms():
    """ROTATE_IDLE_MS 105: black's measured stop law (AB capture ~103ms);
    hand-verdict 2026-07-09: 150 read as insensitive at slow speeds (the
    103-150ms detent band stayed continuous instead of fragmenting per-detent
    like black). M12: changing this expires the S7 band."""
    src = _read("firmware/dial/dial_emulate.c")
    assert re.search(r"#define\s+ROTATE_IDLE_MS\s+105\b", src), (
        "ROTATE_IDLE_MS != 105 — re-derive S7 band (M12) with a capture"
    )


def test_no_zigbee_calls_in_isrs():
    """Activating app-framework events from a GPIO ISR faults the SoC
    (3f58f2b). ISR callbacks in button.c must stay event-flag-only."""
    src = _read("firmware/dial/button.c")
    for m in re.finditer(r"(?:static\s+)?void\s+(\w*irq\w*)\s*\([^)]*\)\s*{"
                         r"((?:[^{}]|{[^{}]*})*)}", src, re.S):
        body = m.group(2)
        assert not re.search(r"sl_zigbee_event_|emberAf", body), (
            f"Zigbee/AF call inside ISR callback {m.group(1)} — SoC fault class"
        )


def test_battery_adc_hygiene():
    """battery.c: ADC_Reset before clock-gate-off (7bd0144), 4h sample cadence
    (0ff5b2b regression), bounded conversion wait (9657423)."""
    src = _read("firmware/dial/battery.c")
    assert "ADC_Reset" in src, "ADC_Reset dropped (7bd0144 regression class)"
    m = re.search(r"#define\s+BATT_SAMPLE_MS\s+\(([0-9u*\s]+)\)", src)
    assert m, "BATT_SAMPLE_MS missing"
    val = eval(m.group(1).replace(" ", "").replace("u", ""))
    assert val == 4 * 60 * 60 * 1000, (
        f"battery cadence {val}ms != 4h — the 0ff5b2b rewrite regression"
    )


# ---------- emulate fingerprint (87c1e3d) ----------

def test_zap_emulate_fingerprint():
    """ep1 must carry powerSource=Battery and NO genOnOffSwitchCfg server —
    the E1744 fingerprint parity fix (87c1e3d). Checks the authored zap."""
    zap_path = REPO / "firmware" / "dial" / "config" / "zcl" / "zcl_config.zap"
    d = json.loads(zap_path.read_text())
    # powerSource default 0x03 (Battery) on the basic cluster
    raw = zap_path.read_text()
    assert re.search(r'"name": "power source".{0,400}?"defaultValue": "0x0?3"',
                     raw, re.S), "powerSource default != 0x03 Battery (87c1e3d)"
    # no ENABLED server-side On/off Switch Configuration cluster on any endpoint
    for ep in d.get("endpointTypes", []):
        for cl in ep.get("clusters", []):
            if cl.get("name") == "On/off Switch Configuration" and \
               cl.get("side") == "server" and cl.get("enabled"):
                raise AssertionError(
                    "genOnOffSwitchCfg server ENABLED — E1744 fingerprint "
                    "parity broken (87c1e3d)")


def test_custom_identity_matches_converter():
    """Custom mode's Basic-cluster identity (dial_mode_apply_identity) must
    equal the converter's zigbeeModel/vendor, and the vendor is the public
    NavistAuLabs brand, not a homelab domain."""
    fw = _read("firmware/dial/dial_mode.c")
    conv = _read("deploy/z2m/external_converters/symfonisk-dial.mjs")
    model = re.search(r'MODEL_IDENTIFIER_ATTRIBUTE_ID,\s*"([^"]+)"', fw).group(1)
    manuf = re.search(r'MANUFACTURER_NAME_ATTRIBUTE_ID,\s*"([^"]+)"', fw).group(1)
    assert f"zigbeeModel: ['{model}']" in conv
    assert f"vendor: '{manuf}'" in conv
    assert manuf == "NavistAuLabs"


# ---------- glide arm guards ----------

BLUEPRINTS = ("deploy/ha/blueprints/symfonisk_glide_dimmer.yaml",
              "deploy/ha/blueprints/symfonisk_custom_glide.yaml")


def _code(rel):
    """File text with YAML comment lines removed (the deliberate-absence
    comments name the forbidden code and must not trip the pins)."""
    return "\n".join(l for l in _read(rel).splitlines()
                     if not l.lstrip().startswith("#"))


@pytest.mark.parametrize("rel", BLUEPRINTS)
def test_no_stop_retarget_in_glide_blueprints(rel):
    """GLIDE-7: a stop branch retargeting to HA's lagging echo annihilated
    whole gestures under batched delivery (flick 13->3). The invariant is the
    ABSENCE of that code in the published blueprints — pin it."""
    src = _code(rel)
    assert "glide_to" not in src, f"{rel}: glide_to action crept in (GLIDE-7)"
    assert "brightness_stop" not in src, (
        f"{rel}: a stop-conditioned branch crept back in (GLIDE-7)")


@pytest.mark.parametrize("rel", BLUEPRINTS)
def test_blueprints_have_no_hardcoded_ieee(rel):
    """HA-3 (149a68f class: a mismatched IEEE-based id = silently dead chain).
    Published blueprints take the dial as an input; a literal event-entity
    IEEE in one is a dead chain for every other user."""
    assert not re.search(r"0x[0-9a-fA-F]{16}", _read(rel)), (
        f"{rel} hardcodes a dial IEEE — must be an input")


def test_glide_v7_exonerated_is_deployed():
    """2026-07-09: v7 boots, joins WiFi, and lands glides exactly on the bare
    module in the serial harness — so it is the deployed engine of record and
    is what the module physically runs. The fixture-context death of 09:28
    remains UNEXPLAINED (docs/explanation/lessons.md M13); reinstallation is the discriminating
    experiment. This pin asserts the deployable engine matches what the module
    runs (v7): silent rollback = red. If reinstall reproduces the fixture
    death, flip this pin back WITH the new evidence, not a story."""
    src = _read("deploy/esphome/common-light-glide.yaml")
    assert "logf" in src and "expf" in src, (
        "deployable glide.yaml is not v7 log-space — silent rollback of the "
        "perceptual dimming fix (5c7ba1a, exonerated 2026-07-09)"
    )
    # v8 (B1 2026-07-11): perceptual delta target law must be present — a
    # silent revert to linear deltas re-creates the '1/5 turn does the whole
    # ramp' hand verdict (gamma bunching). Constants must stay DERIVED.
    assert "v8 PERCEPTUAL DELTA" in src and "P_A = (P_FULL - P_SPAN)" in src, (
        "deployable glide.yaml lost the v8 perceptual delta law (B1)"
    )


def test_sring_no_early_millis():
    """__wrap_bootloader_init runs in sl_platform_init BEFORE the sleeptimer;
    millis there asserts (base-replacement.c:82) and boot-loops the dial into
    the bootloader's reset-counter park — paid for 2026-07-13. The storage
    forensic ring must timestamp through the s_sring_ms_ok-gated sring_ms()."""
    src = _read("firmware/dial/dial_custom.c")
    assert "static uint32_t sring_ms(void)" in src
    assert re.search(r"s_sring_ms_ok\s*\?\s*halCommonGetInt32uMillisecondTick", src), (
        "sring_ms() no longer gates millis on s_sring_ms_ok")
    assert re.search(r"ev\.ms\s*=\s*sring_ms\(\)", src), (
        "sring_log timestamps outside the sring_ms() gate")
    wrap = src.split("int32_t __wrap_bootloader_init", 1)[1].split("}")[0]
    assert "halCommonGetInt32uMillisecondTick" not in wrap, (
        "__wrap_bootloader_init calls millis directly — pre-sleeptimer assert")


def test_sring_write_armor_present():
    """Write armor v2 (OTA campaign 1c): this unit's flash programs
    unreliably under load — large PAGE_PROGs land weak (failed 1-bits) or
    get refused; 1-byte programs measured 8/8 clean (2026-07-13). The wrap
    must write in small chunks, full-verify each, reprogram-accumulate on
    mismatch (NOR: identical rewrite only pulls failed 1s toward 0), and
    fail LOUDLY on non-convergence. A 4-byte probe is pinned insufficient:
    page-split writes lose only their tail chunk."""
    src = _read("firmware/dial/dial_custom.c")
    assert "static bool sring_verify(" in src, "full-length verify gone"
    assert re.search(r"while\s*\(done < length\)", src), (
        "sring_verify no longer walks the full write length")
    assert "SRING_CHUNK" in src and "SRING_CHUNK_RETRIES" in src, (
        "chunked write armor gone")
    # accumulate: the retry must re-issue the SAME chunk
    assert "__real_bootloader_writeRawStorage(address + done," in src
    wrap = src.split("int32_t __wrap_bootloader_writeRawStorage", 1)[1]
    assert "BOOTLOADER_ERROR_STORAGE_GENERIC" in wrap.split("__wrap_", 1)[0], (
        "write armor no longer fails loudly on verify give-up")
    assert "sring_wait_idle" in wrap.split("__wrap_", 1)[0]


def test_bootloader_verify_erased_patch_in_build_script():
    """The armor's reprogram-accumulation requires the bootloader driver's
    verifyErased to be permissive (NEEDS_ERASE over a weak landing bricks
    the retry). The patch lives in build-bootloader.sh (SDK gitignored,
    self-heals on clean clone)."""
    src = _read("firmware/build-bootloader.sh")
    assert "verifyErased" in src and "dial-fw: disabled" in src, (
        "verifyErased permissive-patch missing from build-bootloader.sh")


def test_config_defaults_match_knob_manifest():
    """A dial with no knobs in NVM3 (fresh conversion, NVM reformat) loads
    DIAL_CONFIG_DEFAULTS. These were the untuned 56/30/160/80, so a freshly
    converted dial (2026-10-13) ran 1.6x level gain, 3x accel and 2.5x CT gain vs
    an existing dial — hand-caught 2026-10-15 ("far faster curve"). Defaults = the
    tuned manifest, so every fresh dial matches."""
    src = _read("firmware/dial/dial_config.c")
    block = re.search(r"DIAL_CONFIG_DEFAULTS = \{(.*?)\};", src, re.S).group(1)
    defaults = {k: int(v) for k, v in re.findall(r"\.(\w+)\s*=\s*(\d+)", block)}
    for knob, want in B.KNOB_MANIFEST.items():
        assert defaults[knob] == want, f"{knob}: default {defaults[knob]} != manifest {want}"


# ---------- custom cluster manufacturer code ----------

def test_custom_cluster_mfg_code_is_0x1002():
    """The 0xFC00 custom cluster is namespaced with 0x1002 (Ember default),
    never 0x1037 (NXP's CSA code). Firmware ZCL xml, the C define and the z2m
    converter must agree, and 0x1037 must not appear in firmware/ or deploy/."""
    xml = _read("tools/zcl/symfonisk-gesture-cluster.xml")
    xml_code = int(re.search(r'<cluster manufacturerCode="(0x[0-9A-Fa-f]+)"', xml).group(1), 16)
    c_code = int(re.search(r"#define\s+SYMFONISK_MFG_CODE\s+(0x[0-9A-Fa-f]+)u",
                           _read("firmware/dial/dial_config.c")).group(1), 16)
    js_code = int(re.search(r"const DIAL_MANUF_CODE = (0x[0-9A-Fa-f]+);",
                            _read("deploy/z2m/external_converters/symfonisk-dial.mjs")).group(1), 16)
    assert xml_code == c_code == js_code == 0x1002
    for root in ("firmware", "deploy"):
        for p in (REPO / root).rglob("*"):
            if p.is_file() and "build" not in p.relative_to(REPO).parts[:2]:
                try:
                    txt = p.read_text()
                except (UnicodeDecodeError, OSError):
                    continue
                assert not re.search(r"0x1037", txt, re.I), f"0x1037 in {p}"


def test_zap_custom_cluster_entries_all_mfg_4098():
    """The generated attribute/command/cluster manufacturer tables come from
    the .zap, not the xml: commit 397f651 missed 4151 (0x1037) here. Every
    0xFC00 cluster, attribute and command entry must carry mfgCode 4098, and no
    0x1037 (4151, bytes 37 10) may survive in tracked firmware/deploy/tools."""
    import subprocess
    zap = json.loads(_read("firmware/dial/config/zcl/zcl_config.zap"))
    seen = 0
    for ep_type in zap["endpointTypes"]:
        for cl in ep_type["clusters"]:
            if cl["code"] != 0xFC00:
                continue
            for entry in [cl, *cl.get("attributes", []), *cl.get("commands", [])]:
                if entry is not cl and entry["code"] >= 0xFFF0 and entry["mfgCode"] is None:
                    continue  # global attrs (revision/status): ZAP inherits the cluster's code
                seen += 1
                assert entry["mfgCode"] == 0x1002, (
                    f"0xFC00 {entry['name']}: mfgCode {entry['mfgCode']} != 4098")
    assert seen > 10, "no 0xFC00 entries found — guard is vacuous"
    old = [r"4151", r"0x1037", r"\b37 10\b", r"0x37\b"]
    files = subprocess.run(["git", "ls-files", "firmware", "deploy", "tools"],
                           cwd=REPO, capture_output=True, text=True, check=True).stdout.split()
    for rel in files:
        if rel == "tools/hil/suite/test_t0_static.py" or rel.startswith("tools/slc_cli/"):
            continue
        try:
            txt = _read(rel)
        except (UnicodeDecodeError, OSError):
            continue
        for pat in old:
            assert not re.search(pat, txt, re.I), f"old mfg code {pat!r} in {rel}"


def test_zcl_injector_drops_sdk_sample_cluster_collision(tmp_path):
    """Our 0xFC00 cluster uses mfg 0x1002, the same pair as the SDK's demo
    'Sample Mfg Specific Cluster'; ZAP codegen crashes on the duplicate, so
    apply-zcl-extensions.py must strip the demo (and stay idempotent)."""
    import subprocess
    import sys
    zcl = tmp_path / "sdk/gecko_sdk/app/zcl"
    zcl.mkdir(parents=True)
    (zcl / "sample-extensions.xml").write_text(
        '<configurator>\n  <cluster manufacturerCode="0x1002">\n'
        "    <name>Sample Mfg Specific Cluster</name>\n    <code>0xFC00</code>\n"
        '    <attribute code="0x0000">x</attribute>\n  </cluster>\n'
        '  <cluster manufacturerCode="0x1002">\n    <name>Configuration Cluster</name>\n'
        "    <code>0xFC01</code>\n  </cluster>\n</configurator>\n")
    (tmp_path / "tools/zcl").mkdir(parents=True)
    (tmp_path / "tools/zcl/g.xml").write_text(
        '<cluster manufacturerCode="0x1002"><code>0xFC00</code>'
        "<define>G_CLUSTER</define></cluster>")
    script = str(REPO / "tools/apply-zcl-extensions.py")
    for _ in range(2):
        subprocess.run([sys.executable, script, str(tmp_path)], check=True,
                       capture_output=True)
    out = (zcl / "sample-extensions.xml").read_text()
    assert "Sample Mfg Specific Cluster" not in out
    assert "Configuration Cluster" in out and out.count("<code>0xFC00</code>") == 1


@pytest.mark.parametrize("script,makefile", [
    ("firmware/build.sh", "dial.Makefile"),
    ("firmware/build-bootloader.sh", "dial-bootloader.Makefile"),
])
def test_make_gets_explicit_arm_gcc_dir(script, makefile):
    """slc's stored toolchain left ARM_GCC_DIR_LINUX empty on a CI run
    (/bin/arm-none-eabi-gcc: not found); every make call names the compiler."""
    calls = [l for l in _read(script).splitlines()
             if l.startswith("make ") and makefile in l]
    assert calls and all('ARM_GCC_DIR="$(mise where gcc-arm-none-eabi)"' in l
                         for l in calls)

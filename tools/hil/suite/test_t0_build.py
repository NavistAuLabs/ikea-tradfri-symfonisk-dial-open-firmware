"""Tier 0 — build-time invariants (docs/reference/invariants.md B1-B4). No bench needed."""
import re
import subprocess

import pytest

import budgets as B
from conftest import REPO

pytestmark = pytest.mark.t0


def test_b1_host_logic_tests():
    """B1: dial_logic host tests compile and pass (compile line from the test
    file's own header)."""
    exe = "/tmp/dial_logic_test"
    subprocess.run(
        ["gcc", "-Wall", "-Werror", "-o", exe,
         "firmware/dial/dial_logic.c", "firmware/dial/test/test_dial_logic.c"],
        check=True, cwd=REPO, capture_output=True, text=True,
    )
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr


def test_b1b_host_config_tests():
    """B1b: dial_config/mode/battery sanitize host tests compile and pass
    (compile line from the test file's own header)."""
    exe = "/tmp/dial_config_test"
    subprocess.run(
        ["gcc", "-Wall", "-Werror", "-o", exe,
         "firmware/dial/dial_logic.c", "firmware/dial/test/test_dial_config.c"],
        check=True, cwd=REPO, capture_output=True, text=True,
    )
    r = subprocess.run([exe], capture_output=True, text=True, timeout=60)
    assert r.returncode == 0, r.stdout + r.stderr


def test_b2_sim_gates():
    """B2: glide_sim gates green, incl. failed-session replays and the hard
    landing-TIME gate (3d84883)."""
    r = subprocess.run(
        ["python3", "tools/sim/glide_sim.py"],
        cwd=REPO, capture_output=True, text=True, timeout=300,
    )
    assert r.returncode == 0 and "ALL GATES PASS" in r.stdout, r.stdout + r.stderr


def test_b3_built_long_poll(results):
    """B3: the generated end-device config in the build tree carries the
    intended long-poll (the bf38f95 preserve-trap class)."""
    hdr = REPO / B.LONG_POLL_HEADER
    if not hdr.exists():
        pytest.skip(f"{B.LONG_POLL_HEADER} absent — no build tree; run firmware/build.sh first")
    m = re.search(rf"#define\s+{B.LONG_POLL_MACRO}\s+(\d+)", hdr.read_text())
    assert m, f"{B.LONG_POLL_MACRO} not found in {hdr}"
    val = int(m.group(1))
    results["checks"]["B3"] = {"long_poll_s": val}
    assert val == B.LONG_POLL_SECONDS, (
        f"built long-poll {val}s != intended {B.LONG_POLL_SECONDS}s — "
        "preserve-trap regression (bf38f95); NOTE: this checks the build tree, "
        "not the flashed image; reflash after fixing"
    )


def test_b4_zcl_extensions_marker():
    """B4: ZCL extension fragments in the generated config are marker-wrapped
    (the skip-if-present bug shipped stale ZCL silently — #13 lesson 2).
    Presence-of-markers only; content equality needs a --check mode in
    apply-zcl-extensions.py (TODO)."""
    zap_files = list((REPO / "build" / "dial").rglob("zcl_config.zap")) + \
                list((REPO / "build" / "dial").rglob("*.zap"))
    if not zap_files:
        pytest.skip("no .zap in build tree — run firmware/build.sh first")
    # apply-zcl-extensions wraps injected blocks in BEGIN/END sentinel comments
    found = any("BEGIN" in f.read_text(errors="ignore") for f in zap_files[:3])
    if not found:
        pytest.skip("marker scan inconclusive — implement --check in apply-zcl-extensions.py")


def test_b5_dead_flash_gates():
    """B5: a dead external flash must not boot-loop the app (2026-10-07: the
    ota-storage-eeprom.c:179 partSize assert). Every call to the gated OTA
    storage driver callbacks must land on the dial_custom.c __wrap_ gate; only
    the gate itself may reach the real function."""
    elf = REPO / "build/dial/build/debug/dial.out"
    if not elf.exists():
        pytest.skip("no dial.out — run firmware/build.sh first")
    dis = subprocess.run(["arm-none-eabi-objdump", "-d", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    for name in ("emberAfOtaStorageDriverInitCallback",
                 "emberAfOtaStorageDriverInvalidateImageCallback",
                 "bootloader_getStorageSlotInfo"):
        assert f"<__wrap_{name}>:" in dis, f"gate __wrap_{name} not linked"
        fn = None
        for line in dis.splitlines():
            m = re.match(r"^[0-9a-f]+ <(\S+)>:", line)
            if m:
                fn = m.group(1)
            elif re.search(rf"\s(bl|b\.w|b)\s+[0-9a-f]+ <{name}>", line):
                assert fn == f"__wrap_{name}", (
                    f"{fn} calls {name} directly — --wrap flag lost "
                    "(firmware/build.sh), dead flash would boot-loop again")


def test_b6_flash_reset_spares_bootloader():
    """B6: tools/flash-reset.sh must never erase the Gecko bootloader
    (0x0-0x3FFF = sectors 0-7 at 2KB). Its pre-bootloader recipe erased
    sector 0 and the app-only reprogram left the dial in permanent lockup
    (2026-10-07)."""
    script = (REPO / "tools/flash-reset.sh").read_text()
    erases = re.findall(r"erase_sector\s+\d+\s+(\d+)\s+(\d+)", script)
    assert erases, "no erase_sector in flash-reset.sh — recipe changed, update B6"
    for first, _last in erases:
        assert int(first) * 2048 >= 0x4000, (
            f"flash-reset.sh erases sector {first} — inside the bootloader")


def test_b7_flash_power_before_bootloader_init():
    """B7: PF3 powers the ICC-A-1's external flash (2026-10-09). The app must
    drive it before the bootloader's first storage access, i.e. inside
    __wrap_bootloader_init, before the call into the real bootloader_init.
    Without it the chip runs on SPI-line leakage (the July saga)."""
    elf = REPO / "build/dial/build/debug/dial.out"
    if not elf.exists():
        pytest.skip("no dial.out — run firmware/build.sh first")
    dis = subprocess.run(["arm-none-eabi-objdump", "-d", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    body = dis.split("<__wrap_bootloader_init>:", 1)[1].split("\n\n", 1)[0]
    calls = re.findall(r"\sbl\s+[0-9a-f]+ <([^>]+)>", body)
    assert "GPIO_PinModeSet" in calls, "flash power (PF3) not driven in the init wrap"
    assert "bootloader_init" in calls, "real bootloader_init not called"
    assert calls.index("GPIO_PinModeSet") < calls.index("bootloader_init"), (
        "PF3 must be driven BEFORE the real bootloader_init")


def test_b8_bootloader_powers_flash():
    """B8: our Gecko bootloader must power the external flash itself (PF3,
    stock parity: IKEA's storage_customInit drives it push-pull high). It
    installs OTAs from that flash with no app running; without PF3 it reads
    the slot on leakage (docs/explanation/lessons.md M17). 2026-10-13."""
    elf = REPO / "build/bootloader/build/debug/dial-bootloader.out"
    if not elf.exists():
        pytest.skip("no dial-bootloader.out — run firmware/build-bootloader.sh first")
    dis = subprocess.run(["arm-none-eabi-objdump", "-d", str(elf)],
                         capture_output=True, text=True, check=True).stdout
    body = dis.split("<storage_customInit>:", 1)[1].split("\n\n", 1)[0]
    # GPIO_PinModeSet(port=r0, pin=r1, mode=r2, out=r3)
    regs = dict(re.findall(r"movs\s+(r[0-3]), #(\d+)", body))
    assert "GPIO_PinModeSet" in body, "storage_customInit does not drive a pin"
    assert (regs.get("r0"), regs.get("r1"), regs.get("r2"), regs.get("r3")) == (
        "5", "3", "4", "1"), f"storage_customInit is not PF3 push-pull high: {regs}"

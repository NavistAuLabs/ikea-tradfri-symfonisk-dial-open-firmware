"""Shared fixtures for the substrate suite.

Sequencing discipline: NO parallelism, ever — SWD and the radio are exclusive
resources (docs/reference/hardware.md debug access). Checks run in file order; injector-driven
checks gate on the precondition results via the `state` dict.

Capture transport mirrors feelscore.py's hard-won shape: mosquitto_sub under
stdbuf -oL (libc block-buffers pipes; bursts would sit invisible until exit).
"""
import json
import shutil
import subprocess
import threading
import time
from datetime import datetime
from pathlib import Path

import pytest

import budgets as B

REPO = Path(__file__).resolve().parents[3]
RUNS_DIR = REPO / "build" / "substrate-runs"


# ---------- low-level transport ----------

def _mosq_base(cmd):
    return [cmd, "-h", B.MQTT_HOST, "-u", B.MQTT_USER, "-P", B.MQTT_PASS]


def mqtt_publish(topic, payload):
    subprocess.run(
        _mosq_base("mosquitto_pub") + ["-t", topic, "-m", payload],
        check=True, capture_output=True, timeout=10,
    )


class Capture:
    """Background mosquitto_sub; events = (t_ms local-receipt, topic, payload)."""

    def __init__(self, topics):
        argv = _mosq_base("mosquitto_sub") + ["-F", "%U\t%t\t%p"]
        for t in topics:
            argv += ["-t", t]
        stdbuf = shutil.which("stdbuf") or shutil.which("gstdbuf")
        if stdbuf:
            argv = [stdbuf, "-oL"] + argv
        self.proc = subprocess.Popen(
            argv, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True
        )
        self.events = []
        self._thread = threading.Thread(target=self._pump, daemon=True)
        self._thread.start()
        time.sleep(0.5)  # let the subscription land before the caller acts

    def _pump(self):
        for line in self.proc.stdout:
            parts = line.rstrip("\n").split("\t", 2)
            if len(parts) != 3:
                continue
            try:
                self.events.append((float(parts[0]) * 1000.0, parts[1], parts[2]))
            except ValueError:
                continue

    def since(self, t_ms, topic=None):
        return [e for e in self.events
                if e[0] > t_ms and (topic is None or e[1] == topic)]

    def wait_until(self, pred, timeout_s):
        """pred(events) -> truthy result; polled."""
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            r = pred(self.events)
            if r:
                return r
            time.sleep(0.1)
        return None

    def stop(self):
        self.proc.terminate()
        try:
            self.proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            self.proc.kill()


def inject(counts, duration_ms, delay_s=0):
    """Arm the firmware injector over SWD. Signed counts work end-to-end
    (int16 firmware feeder; bash two's-complement masking in swd-inject.sh —
    verified 2026-07-09). Positive counts DIM on this build.
    Returns arm-completion monotonic time (== feed start for delay_s=0;
    approximate otherwise — swd-inject.sh)."""
    assert counts != 0, "zero-count injection is a no-op"
    r = subprocess.run(
        [str(REPO / "tools" / "hil" / "swd-inject.sh"),
         str(counts), str(duration_ms), str(delay_s)],
        capture_output=True, text=True, timeout=30, cwd=REPO,
    )
    t_armed = time.monotonic()
    if "armed:" not in (r.stdout + r.stderr):
        raise RuntimeError(f"injector arm failed: {r.stdout} {r.stderr}")
    return t_armed


def ha_get_brightness(entity):
    r = subprocess.run(
        [str(REPO / "tools" / "hil" / "ha.sh"), "get", entity],
        capture_output=True, text=True, timeout=15,
    )
    d = json.loads(r.stdout)
    return d.get("state"), (d.get("attributes") or {}).get("brightness")


def is_motion_payload(payload):
    """Dial activity (emulate action frames or custom position/delta frames),
    as opposed to z2m state republish / read-response chatter."""
    try:
        d = json.loads(payload)
    except json.JSONDecodeError:
        return False
    if d.get("action"):
        return True
    return "action_position" in d or "action_delta" in d


# ---------- session fixtures ----------

@pytest.fixture(scope="session")
def state():
    """Cross-check shared state: mode, precondition flags."""
    return {"preconditions_ok": False, "mode": None}


@pytest.fixture(scope="session")
def results(request):
    """Measured numbers per check; written to build/substrate-runs/ at exit."""
    res = {"started": datetime.now().isoformat(timespec="seconds"), "checks": {}}
    yield res
    res["finished"] = datetime.now().isoformat(timespec="seconds")
    RUNS_DIR.mkdir(parents=True, exist_ok=True)
    out = RUNS_DIR / f"{datetime.now().strftime('%Y-%m-%d-%H%M%S')}.json"
    out.write_text(json.dumps(res, indent=1))
    print(f"\nsubstrate run -> {out.relative_to(REPO)}")


@pytest.fixture(scope="session")
def dial_capture(results):
    """One capture of the dial topic + bridge event topic for the whole session
    (S5 dup detection wants the full run's traffic)."""
    cap = Capture([B.DIAL_TOPIC, "zigbee2mqtt/bridge/event"])
    yield cap
    cap.stop()
    results["checks"]["_traffic"] = {"events": len(cap.events)}

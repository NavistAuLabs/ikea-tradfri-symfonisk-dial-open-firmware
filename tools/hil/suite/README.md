# Substrate suite

Implements [docs/reference/invariants.md](../../../docs/reference/invariants.md). Red suite = no hand session.

    uv run --project tools/hil/suite pytest tools/hil/suite -m t0        # build-time
    uv run --project tools/hil/suite pytest tools/hil/suite -m "t0 or t1" # after flash/deploy
    uv run --project tools/hil/suite pytest tools/hil/suite -m t2        # overnight

Tier 1 needs the bench live: dial joined, ESP-Prog attached (injector via SWD),
z2m/MQTT reachable, bench env (HA_URL, HA_TOKEN, ... see tools/hil/bench.env.example). Never run alongside a feel capture or
another OpenOCD session. Each run writes a dated JSON result file.

Budgets live in budgets.py — every number cites its capture (invariants.md suite rule 2).
Known gaps: S1 binding read (no ZDO surface kept — see test skip message),
B4 content check, L3 weather report.

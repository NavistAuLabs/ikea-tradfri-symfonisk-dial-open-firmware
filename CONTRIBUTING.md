# Contributing

Thanks for your interest. Bug reports, documentation fixes, and small focused
changes are all welcome.

Read [`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md) first. To report a
vulnerability, follow [`SECURITY.md`](SECURITY.md) instead of opening an issue.

## Never commit these

- IKEA firmware images, flash dumps, or OTA files taken from IKEA.
- Network keys, install codes, or any other key material.
- Personal Home Assistant or Zigbee2MQTT configuration.

See [`THIRD_PARTY.md`](THIRD_PARTY.md) for what this repository does and does
not contain.

## Set up

```sh
git clone https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware.git
cd ikea-tradfri-symfonisk-dial-open-firmware
mise install                  # tool versions pinned in mise.toml
tools/fetch-toolchain.sh      # fetches the Silicon Labs SDK and tools, and the ARM toolchain
firmware/build.sh             # builds the dial firmware
```

The toolchain is fetched at build time. It is never vendored in this repository.
Flashing needs an ESP-Prog on the SWD pins; see the docs for the hardware.

Read these first: [`docs/explanation/architecture.md`](docs/explanation/architecture.md),
then [`docs/explanation/lessons.md`](docs/explanation/lessons.md). The lessons
list the mistake classes this project has already paid for.

## Tests

```sh
uv run --project tools/hil/suite pytest tools/hil/suite -m t0
```

The `t0` tier needs no bench hardware. It also builds and runs the host C tests.
`test_b1_host_logic_tests` in `tools/hil/suite/test_t0_build.py` compiles and
runs them:

```sh
gcc -Wall -Werror -o /tmp/dial_logic_test \
    firmware/dial/dial_logic.c firmware/dial/test/test_dial_logic.c
/tmp/dial_logic_test
```

Some `t0` checks skip when there is no build tree. Run `firmware/build.sh` first
so they run. Tier `t1` and above need the bench (a dial, a radio, an MQTT broker
and a light) and are not expected from outside contributors.

## The project rule

Every fix ships with an executable test in the same commit as the fix. The test
is a host test in `firmware/dial/test/` or a suite check in `tools/hil/suite/`.
A change without a test will not merge.

## Emulate mode and custom mode

Emulate mode has one job: the wire. It must stay byte-compatible with the events
of the OEM E1744 dial. Suite checks pin this. Do not change emulate-mode
behaviour beyond preserving that contract or repairing the fallback.

All feel, UX, smoothness, and event-design work goes into custom mode. Custom
mode defines its own event structure on purpose.

Any change to emulate-mode wire output needs an explicit CHANGELOG callout,
whatever its size.

## New config knobs

Open an issue first. A new config knob needs two things:

1. A hand capture that justifies it. Hand sessions are the only source of input
   truth, and the injector cannot reproduce detent bounce or hand cadence.
2. A test that pins its behaviour.

The bar is "a measurement shows no fixed value works", not "this would be
convenient".

## Branches and releases

```
feature branch  ->  develop  ->  main
```

- Feature branches start from `develop` and target `develop`.
- `develop` is the integration branch. It is not released.
- `main` advances only through a release PR from `develop`. Every merge to
  `main` makes a release.

Add an entry to `CHANGELOG.md` under `## [Unreleased]` with every change that a
user can see.

## Versioning

The `VERSION` file holds the semantic version.

While 0.x: patch = fixes with no wire or config change; minor = anything else, including breaking changes (CHANGELOG needs a `### Breaking` section). 1.0.0 is a maintainer decision, never automatic, and needs all of: the emulate wire contract pinned by suite checks and unchanged across 3 minors; the custom-mode event schema documented and unchanged across 3 minors; an install path documented end to end. After 1.0, a major bump only for: an emulate wire break, a custom event schema break that strands existing converters/blueprints, a removed config knob, or a bootloader change that needs SWD. The release gate rejects a major bump unless its CHANGELOG section has a `### Breaking` heading. OTA fileVersion = major<<24 | minor<<16 | patch<<8.

## Documentation style

The docs follow the [Diátaxis](https://diataxis.fr/) map. Two registers apply.

**Install, configuration, how-to, and troubleshooting text uses controlled
language.** Write it in simplified technical English:

- One idea per sentence. Use about twenty words for an instruction.
- Use active voice and present tense.
- Use one term for one thing, every time.
- Start a warning with the command, not the explanation.
- Keep noun clusters to three words or fewer.

**Explanation uses ordinary prose.** Architecture and lessons text argues for
a design. It needs real sentences and reasons, so do not flatten it.

Reference pages state facts and cite their measurements.

## Code style

Match the surrounding code. Comment the reason, not the action. Keep functions
short and keep pure logic in `dial_logic.c` so host tests can reach it. Before
you change a timing constant, read the lessons: every argument built on the old
value expires with it, so search for logic that was argued under that value.

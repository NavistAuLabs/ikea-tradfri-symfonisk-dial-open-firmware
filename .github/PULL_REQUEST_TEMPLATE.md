<!--
Feature branches target `develop`. Only the release PR targets `main`.
See CONTRIBUTING.md for the branch model.
-->

## What this changes

<!-- One or two sentences. What behaviour is different after this merge? -->

## Why

<!-- The problem this solves. Link the issue if there is one. -->

Closes #

## Checklist

- [ ] This change adds an executable test (host test or suite check) in the same
      commit as the fix or feature.
- [ ] Emulate-mode wire output is unchanged. If it is not, the change says so
      and the suite checks that pin the wire are updated on purpose.
- [ ] `CHANGELOG.md` has an entry under `## [Unreleased]`. A breaking change
      has a `### Breaking` section.
- [ ] `uv run --project tools/hil/suite pytest tools/hil/suite -m t0` passes.
- [ ] The change adds no IKEA firmware, flash dump, network key, or personal
      Home Assistant configuration.

## Config knobs

<!-- Delete if the change adds no config knob. Link the hand capture that
justifies it and name the test. -->

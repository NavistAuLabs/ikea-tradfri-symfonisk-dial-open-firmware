# Release Checklist

Step-by-step process for cutting a new `ikea-tradfri-symfonisk-dial-open-firmware` release.

## Prerequisites

- All feature work for the release is merged to `develop` and CI + Audit are green.
- Version bump and changelog (steps 1–3) are prepared on a branch off `develop` (e.g. `prep/vX.Y.Z`) and merged via PR into `main` (or `develop` → `main`).

## 1. Version Bump

One command rewrites every version touchpoint (`VERSION` and `firmware/dial/dial.slcp`'s encoded OTA `FIRMWARE_VERSION`):

```sh
./scripts/set-version X.Y.Z --dry-run
./scripts/set-version X.Y.Z
```

Each edit is count-guarded: if any file's match count has drifted, the script aborts before writing anything.

Run the T0 suite to confirm `VERSION` and `dial.slcp` stay in sync:

```sh
uv run --project tools/hil/suite pytest tools/hil/suite -m t0
```

`CHANGELOG.md` is intentionally **not** touched — write release notes by hand (next step).

## 2. Changelog

Add or finalise the `## [X.Y.Z] - YYYY-MM-DD` section at the top of `CHANGELOG.md` following Keep a Changelog format (`Added`, `Changed`, `Fixed`, `Removed`).

- Any change to emulate-mode wire output must be called out regardless of size.
- Major version bumps require a `### Breaking` heading in the release's `CHANGELOG.md` section (enforced by the release gate).

## 3. Documentation

Verify user-facing docs (`README.md`, how-to guides, and `docs/reference/wire-protocol.md`) reflect the release.

## 4. Release Prep PR → `main`

Commit steps 1–3 on `prep/vX.Y.Z`, push, and open a PR into `main`.

**Release PR body rules:**

- **Breaking changes go first.** State clearly what changed and what the user needs to update in their config, flags, or scripts.
- **Write for an end user, not an implementer.** Explain *what* the feature does for someone using the tool and *why* they'd care — avoid internal jargon unless a user directly configures it.
- **Group by user-facing theme with `####` headings**, not a single dense wall of terse bullets.
- **Stay concrete and scannable.** Name the command, flag, or config key the user actually touches, and link to `CHANGELOG.md` for full technical details (never use `--fill` or dump raw changelog paragraphs).

```sh
git push -u origin prep/vX.Y.Z
gh pr create --base main --head prep/vX.Y.Z --title "Release vX.Y.Z" --body-file - <<'EOF'
## Release vX.Y.Z

### Breaking Changes (pre-1.0)
- ...

---

### What's New

#### <User-facing theme>
...

Full technical details in [`CHANGELOG.md`](https://github.com/NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware/blob/main/CHANGELOG.md).
EOF
```

`main` is protected: wait for all CI and Audit jobs to pass before merging.

## 5. Release Pipeline & Verification

Merging the version bump to `main` automatically triggers `.github/workflows/release.yml` when `vX.Y.Z` is not yet tagged (and the repo is public). Verify:

- **GitHub Release:** `gh release view vX.Y.Z --repo NavistAuLabs/ikea-tradfri-symfonisk-dial-open-firmware`
- Confirm assets are present: `dial-vX.Y.Z.ota`, `dial-swd-vX.Y.Z.s37`, `symfonisk-dial.mjs`, `index.json`, per-file `.sha256`, and `SHA256SUMS`.
- Sync `develop` back with `main` if the version bump was merged directly to `main`.

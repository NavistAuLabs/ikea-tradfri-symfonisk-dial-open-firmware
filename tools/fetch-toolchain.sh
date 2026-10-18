#!/usr/bin/env bash
# Reproducible EFR32MG1 (Series 1) firmware toolchain bring-up. Idempotent.
#
#   - gcc-arm-none-eabi 12.2.Rel1 : via MISE (see ../mise.toml) — Silabs-blessed for GSDK 4.4
#   - Gecko SDK v4.4.6            : git shallow clone -> ../sdk/gecko_sdk (last Series-1 line)
#   - slc-cli (Sili Labs Config)  : pinned zip        -> tools/slc_cli
#   - Temurin 21 x64 JDK (mac)    : pinned            -> tools/jdk-x64 (slc needs x86_64 JVM
#                                    via Rosetta; arm64 JVM fails slc's x86_64 native libs).
#                                    Linux uses the system JDK.
#   - ZAP, Simplicity Commander   : pinned zips       -> tools/zap-apack, tools/commander-cli
# Every download is pinned in ../deps.lock (url + sha256, mirrors tried in order);
# a sha256 mismatch is a hard failure. Runs on macOS and Linux.
# then configures slc (sdk + signature trust + gcc-toolchain). Large bits are gitignored.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TOOLS="$ROOT/tools"
SDK="$ROOT/sdk"
mkdir -p "$TOOLS" "$SDK"

OS=$(case "$(uname -s)" in Darwin) echo mac;; Linux) echo linux;; *) echo "unsupported OS" >&2; exit 1;; esac)
ARCH=$(case "$(uname -m)" in arm64|aarch64) echo arm64;; x86_64) echo x64;; *) echo "unsupported arch" >&2; exit 1;; esac)
LOCK="$ROOT/deps.lock"

lock() { # name — "version url sha" lines for this platform, most specific platform first
  local p
  for p in "$OS-$ARCH" "$OS" all; do
    awk -v n="$1" -v p="$p" '$1==n && $2==p {print $3, $4, $5}' "$LOCK"
  done
}

sha256_of() { if command -v sha256sum >/dev/null; then sha256sum "$1"; else shasum -a 256 "$1"; fi | cut -d' ' -f1; }

dl() { # url out  — aria2 if present (multi-conn + retries + resume), else curl
  if command -v aria2c >/dev/null; then
    aria2c -c -x8 -s8 --max-tries=0 --retry-wait=5 --timeout=60 --max-connection-per-server=8 \
           --console-log-level=warn -d "$(dirname "$2")" -o "$(basename "$2").part" "$1"
  else
    curl -fL --retry 5 --retry-delay 5 -C - -o "$2.part" "$1"
  fi
}

fetch() { # name — download the lock entry to tools/<basename of url>, sha256-verified; sets FETCHED
  local name="$1" ver url sha out got ok=
  [ -n "$(lock "$name")" ] || { echo "deps.lock: no $name entry for $OS-$ARCH" >&2; exit 1; }
  while read -r ver url sha; do
    out="$TOOLS/$(basename "$url")"
    if [ -s "$out" ]; then
      got=$(sha256_of "$out")
      if [ "$got" = "$sha" ]; then echo "have $(basename "$out") ($ver, sha256 ok)"; ok=1; break; fi
      echo "ERROR: $out sha256 $got != locked $sha — delete it or fix deps.lock" >&2; exit 1
    fi
    if dl "$url" "$out" && got=$(sha256_of "$out.part") && [ "$got" = "$sha" ]; then
      mv "$out.part" "$out"; echo "fetched $(basename "$out") ($ver, sha256 ok)"; ok=1; break
    fi
    [ -z "${got:-}" ] || echo "sha256 mismatch from $url: got ${got:-?}, locked $sha" >&2
    rm -f "$out.part" "$out.part.aria2"; got=
    echo "  $url failed, trying next source" >&2
  done < <(lock "$name")
  [ -n "$ok" ] || { echo "ERROR: no verified source for $name — see deps.lock for URLs; download manually into $TOOLS" >&2; exit 1; }
  FETCHED="$out"
}

echo "== gcc-arm-none-eabi 12.2.Rel1 (via mise) =="
( cd "$ROOT" && mise install )
mise where gcc-arm-none-eabi

echo "== Gecko SDK (git shallow clone — codeload tarball is throttled) =="
read -r SDK_TAG SDK_URL SDK_SHA < <(lock gecko_sdk)
if [ ! -e "$SDK/gecko_sdk/protocol" ]; then
  rm -rf "$SDK/gecko_sdk"
  git clone --depth 1 --branch "$SDK_TAG" --single-branch "$SDK_URL" "$SDK/gecko_sdk"
fi
[ "$(git -C "$SDK/gecko_sdk" rev-parse HEAD)" = "$SDK_SHA" ] || { echo "ERROR: gecko_sdk HEAD != locked $SDK_SHA" >&2; exit 1; }
# the link-time libs (*.a) are git-LFS pointers until pulled; idempotent
( cd "$SDK/gecko_sdk" && git lfs install --local >/dev/null && git lfs pull --include='*.a' )
echo "SDK: $(ls "$SDK/gecko_sdk" | wc -l | tr -d ' ') top-level entries"

echo "== slc-cli =="
[ -x "$TOOLS/slc_cli/slc" ] || { fetch slc_cli; unzip -q -o "$FETCHED" -d "$TOOLS"; }

if [ "$OS" = mac ]; then
echo "== Temurin 21 x64 JDK (for slc, via Rosetta) =="
if [ ! -x "$TOOLS/jdk-x64/Contents/Home/bin/java" ]; then
  fetch jdk
  rm -rf "$TOOLS/jdk-extract"; mkdir -p "$TOOLS/jdk-extract"
  tar -xf "$FETCHED" -C "$TOOLS/jdk-extract"
  mv "$(find "$TOOLS/jdk-extract" -maxdepth 1 -name 'jdk-21*' -type d | head -1)" "$TOOLS/jdk-x64"
  rmdir "$TOOLS/jdk-extract"
fi
else
  echo "== JDK: linux uses JAVA_HOME / system java (install openjdk-21) =="
  command -v java >/dev/null || [ -x "${JAVA_HOME:-/nonexistent}/bin/java" ] || { echo "ERROR: no java" >&2; exit 1; }
fi

echo "== ZAP adapter pack (ZCL codegen — not bundled in GitHub gecko_sdk) =="
if [ ! -x "$TOOLS/zap-apack/zap-cli" ]; then
  fetch zap
  rm -rf "$TOOLS/zap-apack"; mkdir -p "$TOOLS/zap-apack"
  unzip -q -o "$FETCHED" -d "$TOOLS/zap-apack"
  chmod +x "$TOOLS/zap-apack/zap" "$TOOLS/zap-apack/zap-cli" 2>/dev/null || true
  xattr -dr com.apple.quarantine "$TOOLS/zap-apack" 2>/dev/null || true   # downloaded binary (mac)
fi
echo "zap: $("$TOOLS/zap-apack/zap-cli" --version | head -1)"
# slc generate finds this via STUDIO_ADAPTER_PACK_PATH (set by ../mise.toml [env]).

echo "== Simplicity Commander (gbl/ota packaging; package-ota.sh uses the mac .app path) =="
CMDR="$TOOLS/commander-cli/Commander-cli.app/Contents/MacOS/commander-cli"
if [ ! -x "$CMDR" ]; then
  fetch commander
  rm -rf "$TOOLS/commander-extract"; mkdir -p "$TOOLS/commander-extract"
  unzip -q -o "$FETCHED" -d "$TOOLS/commander-extract"
  if [ "$OS" = mac ]; then
    mkdir -p "$TOOLS/commander-cli"
    unzip -q -o "$TOOLS"/commander-extract/*/Commander-cli_osx_*.zip -d "$TOOLS/commander-cli"
  else
    # linux tarball unpacks to commander-linux/commander-cli/commander-cli; present it at the
    # mac .app path so package-ota.sh needs no platform branch
    rm -rf "$TOOLS/commander-linux"; mkdir -p "$TOOLS/commander-linux"
    tar -xjf "$TOOLS"/commander-extract/*/Commander-cli_linux_x86_64_*.tar.bz -C "$TOOLS/commander-linux"
    mkdir -p "$(dirname "$CMDR")"
    ln -sf "$TOOLS/commander-linux/commander-cli/commander-cli" "$CMDR"
  fi
fi
echo "commander: $("$CMDR" --version | head -1)"

echo "== configure slc =="
"$TOOLS/slc.sh" configuration --sdk "$SDK/gecko_sdk"
"$TOOLS/slc.sh" signature trust --sdk "$SDK/gecko_sdk"
"$TOOLS/slc.sh" configuration --gcc-toolchain "$(mise where gcc-arm-none-eabi)"
echo "slc: $("$TOOLS/slc.sh" --version | tail -1)"
echo "ALL TOOLCHAIN PIECES READY"

#!/usr/bin/env bash
# Container entrypoint: the same repo scripts a developer runs, under a
# virtual display (ZAP is an Electron binary). Xvfb is started directly:
# xvfb-run hangs waiting for SIGUSR1 when it runs as the container's PID 1 tree.
set -euo pipefail
cd "$(dirname "$0")/.."
Xvfb :99 -screen 0 1024x768x24 >/dev/null 2>&1 &
export DISPLAY=:99
sleep 3
tools/fetch-toolchain.sh
firmware/build-bootloader.sh
firmware/build.sh
firmware/package-ota.sh

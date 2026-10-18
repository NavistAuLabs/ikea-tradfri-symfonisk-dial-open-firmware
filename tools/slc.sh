#!/usr/bin/env bash
# slc-cli wrapper: slc ships x86_64-only JNI native libs, so it MUST run under an
# x86_64 JVM (via Rosetta) — an arm64 JDK fails to load the native lib. Uses the
# vendored Temurin 21 x64 JDK (tools/jdk-x64) regardless of the system java.
# On Linux (CI/containers) there is no Rosetta issue: JAVA_HOME or the system java.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
if [ "$(uname -s)" = Darwin ]; then
  export JAVA_HOME="$ROOT/tools/jdk-x64/Contents/Home"
else
  JAVA_HOME="${JAVA_HOME:-$(dirname "$(dirname "$(readlink -f "$(command -v java)")")")}"
  export JAVA_HOME
fi
# Force java.io.tmpdir to a writable dir. macOS JVMs default tmpdir to
# confstr(_CS_DARWIN_USER_TEMP_DIR) (/var/folders/.../T), ignoring $TMPDIR;
# that path is outside the command sandbox, so slc generate fails with
# "Operation not permitted". slc also forks child JVMs for AC generation, so
# the override must go via JAVA_TOOL_OPTIONS (inherited by child JVMs), not
# just a -D on the parent. Redirect to $TMPDIR (sandbox-writable).
SLC_TMP="${TMPDIR:-/tmp}/slc"
mkdir -p "$SLC_TMP"
export JAVA_TOOL_OPTIONS="${JAVA_TOOL_OPTIONS:-} -Djava.io.tmpdir=$SLC_TMP"
exec "$JAVA_HOME/bin/java" -Djava.io.tmpdir="$SLC_TMP" \
  -jar "$ROOT/tools/slc_cli/slc.jar" "$@"

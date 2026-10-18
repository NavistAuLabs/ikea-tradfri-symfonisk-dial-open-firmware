#!/usr/bin/env bash
# Thin HA REST helper. Reads HA_URL / HA_TOKEN from the environment, never prints the token.
#   ha.sh get <entity_id>
#   ha.sh call <domain> <service> <json-data>
#   ha.sh raw <METHOD> <path> [json]
set -euo pipefail
HA="${HA_URL:?set HA_URL (see tools/hil/bench.env.example)}"
TOKEN="${HA_TOKEN:?set HA_TOKEN (see tools/hil/bench.env.example)}"
cmd="${1:-}"; shift || true
case "$cmd" in
  get)   curl -s -m 8 -H "Authorization: Bearer $TOKEN" "$HA/api/states/$1" ;;
  call)  data="{}"; [ -n "${3:-}" ] && data="$3"
         curl -s -m 8 -X POST -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" \
             -d "$data" "$HA/api/services/$1/$2" ;;
  raw)   if [ -n "${3:-}" ]; then
           curl -s -m 8 -X "$1" -H "Authorization: Bearer $TOKEN" -H "Content-Type: application/json" -d "$3" "$HA/api/$2"
         else
           curl -s -m 8 -X "$1" -H "Authorization: Bearer $TOKEN" "$HA/api/$2"
         fi ;;
  *) echo "usage: ha.sh get|call|raw ..." >&2; exit 2 ;;
esac

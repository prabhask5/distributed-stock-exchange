#!/usr/bin/env bash
# What each service holds in memory with nothing to do (§ Performance): the real binaries, a data
# service, an engine with room for a million orders, and a gateway, left alone.
# Prints `<component>.idle.memory <megabytes> MB` for each, from the resident set size.
#
#   tests/bench/idle_memory.sh <build directory>
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
work=$(mktemp -d)
pids=()
cleanup() {
  for pid in "${pids[@]}"; do
    kill "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

export DSE_DISCOVERY=127.0.0.1:28931 DSE_DOMAIN_ID=131 DSE_LOG_LEVEL=warn
DSE_DATA_DIR="$work/data" DSE_SEED_DIR="$PWD/deploy/seed" DSE_DISCOVERY_SERVER=127.0.0.1:28931 \
  DSE_HEALTH_ADDR=127.0.0.1:28932 "$build/data-service/dse-data-service" >"$work/data.log" 2>&1 &
pids+=($!)
DSE_DATA_DIR="$work/engine" DSE_HEALTH_ADDR=127.0.0.1:28933 DSE_MAX_ORDERS=1000000 \
  "$build/matching-engine/dse-matching-engine" >"$work/engine.log" 2>&1 &
pids+=($!)
DSE_HEALTH_ADDR=127.0.0.1:28934 DSE_FIX_ADDR=127.0.0.1:28935 DSE_HTTP_ADDR=off \
  "$build/fix-gateway/dse-fix-gateway" >"$work/gateway.log" 2>&1 &
pids+=($!)

ready() {
  DSE_HEALTH_ADDR=127.0.0.1:$1 "$build/data-service/dse-data-service" healthcheck >/dev/null 2>&1
}
for _ in $(seq 1 120); do
  if ready 28932 && ready 28933 && ready 28934; then
    break
  fi
  sleep 0.5
done
if ! (ready 28932 && ready 28933 && ready 28934); then
  cat "$work"/*.log >&2
  exit 1
fi
# Past the start: everything a service takes at start has been taken.
sleep 5

megabytes() {
  awk '/^VmRSS:/ { printf "%d", ($2 + 512) / 1024 }' "/proc/$1/status"
}
echo "data.idle.memory $(megabytes "${pids[0]}") MB"
echo "engine.idle.memory $(megabytes "${pids[1]}") MB"
echo "gateway.idle.memory $(megabytes "${pids[2]}") MB"

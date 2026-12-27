#!/usr/bin/env bash
# How much of a processor an engine with nothing to do uses (§ Matching engine, `DSE_IDLE=adaptive`):
# the real binaries, a data service and an engine of every seeded market, left alone.
# Prints `engine.idle.cpu <per mille of one core> permille`.
#
#   tests/bench/idle_cpu.sh <build directory> [seconds]
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
seconds=${2:-10}
work=$(mktemp -d)
data_service=
engine=
cleanup() {
  [[ -n "$engine" ]] && kill "$engine" 2>/dev/null
  [[ -n "$data_service" ]] && kill "$data_service" 2>/dev/null
  wait 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

export DSE_DISCOVERY=127.0.0.1:28911 DSE_LOG_LEVEL=warn
DSE_DATA_DIR="$work/data" DSE_SEED_DIR="$PWD/deploy/seed" DSE_DISCOVERY_SERVER=127.0.0.1:28911 \
  DSE_HEALTH_ADDR=127.0.0.1:28901 "$build/data-service/dse-data-service" >"$work/data.log" 2>&1 &
data_service=$!
DSE_DATA_DIR="$work/engine" DSE_HEALTH_ADDR=127.0.0.1:28902 DSE_MAX_ORDERS=100000 \
  DSE_JOURNAL_SEGMENT_RECORDS=65536 "$build/matching-engine/dse-matching-engine" \
  >"$work/engine.log" 2>&1 &
engine=$!

for _ in $(seq 1 60); do
  if DSE_HEALTH_ADDR=127.0.0.1:28902 "$build/matching-engine/dse-matching-engine" healthcheck \
    >/dev/null 2>&1; then
    break
  fi
  sleep 0.5
done
DSE_HEALTH_ADDR=127.0.0.1:28902 "$build/matching-engine/dse-matching-engine" healthcheck >/dev/null || {
  cat "$work/engine.log" >&2
  exit 1
}
# Past its start: discovery has settled.
sleep 3

# The first number of schedstat is the nanoseconds the process's threads have run.
on_cpu() {
  local total=0 task ran
  for task in /proc/"$engine"/task/*; do
    read -r ran _ <"$task/schedstat"
    total=$((total + ran))
  done
  echo "$total"
}
before=$(on_cpu)
sleep "$seconds"
after=$(on_cpu)
echo "engine.idle.cpu $(((after - before) / (seconds * 1000000))) permille"

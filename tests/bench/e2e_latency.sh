#!/usr/bin/env bash
# Order to acknowledgement through the real binaries on one host (spec 11): a data service, an
# engine with the journal not made durable (`DSE_JOURNAL_SYNC=none`) and a gateway, one market
# that trades all day.
#
#   tests/bench/e2e_latency.sh <build directory> session [orders a second] [seconds]
#       the session API: order -> engine -> report, at 10,000 orders a second
#   tests/bench/e2e_latency.sh <build directory> fix [orders a second] [seconds]
#       a FIX client: D -> gateway -> engine -> gateway -> 8, at 40 a second (a FIX session
#       may send 50)
#
# Prints the load generator's `e2e.<mode>.*` lines.
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
mode=$2
rate=${3:-$([[ "$mode" == fix ]] && echo 40 || echo 10000)}
seconds=${4:-10}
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

mkdir "$work/seed"
cat >"$work/seed/exchange.toml" <<'SEED'
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = 86400
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "LOADA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
SEED

export DSE_DISCOVERY=127.0.0.1:28921 DSE_DOMAIN_ID=121 DSE_LOG_LEVEL=warn
DSE_DATA_DIR="$work/data" DSE_SEED_DIR="$work/seed" DSE_DISCOVERY_SERVER=127.0.0.1:28921 \
  DSE_HEALTH_ADDR=127.0.0.1:28922 "$build/data-service/dse-data-service" >"$work/data.log" 2>&1 &
pids+=($!)
DSE_DATA_DIR="$work/engine" DSE_HEALTH_ADDR=127.0.0.1:28923 DSE_MAX_ORDERS=100000 \
  DSE_JOURNAL_SYNC=none "$build/matching-engine/dse-matching-engine" >"$work/engine.log" 2>&1 &
pids+=($!)
DSE_HEALTH_ADDR=127.0.0.1:28924 DSE_FIX_ADDR=127.0.0.1:28925 \
  "$build/fix-gateway/dse-fix-gateway" >"$work/gateway.log" 2>&1 &
pids+=($!)

ready() {
  DSE_HEALTH_ADDR=127.0.0.1:$1 "$build/data-service/dse-data-service" healthcheck >/dev/null 2>&1
}
for _ in $(seq 1 120); do
  if ready 28922 && ready 28923 && ready 28924; then
    break
  fi
  sleep 0.5
done
if ! (ready 28922 && ready 28923 && ready 28924); then
  cat "$work"/*.log >&2
  exit 1
fi
# Past the start: discovery has settled and the market is trading.
sleep 3

if [[ "$mode" == fix ]]; then
  "$build/tests/dse-loadgen" fix 127.0.0.1:28925 LOADA 90 "$rate" "$seconds"
else
  "$build/tests/dse-loadgen" session LOADA 90 "$rate" "$seconds"
fi

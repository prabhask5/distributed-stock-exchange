#!/usr/bin/env bash
# A gateway with many WebSocket clients on one book (§ Performance): the real binaries, a book
# that changes forty times a second, and every client following it.
#
#   tests/bench/ws_fanout.sh <build directory> [clients] [seconds]
#
# Prints `gateway.ws.memory` (the gateway's resident memory with every client connected and
# the book changing) and `gateway.ws.fanout.p50`/`.p99` (from the first client having an
# update to the last having it), with how many clients and updates they are of.
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
clients=${2:-10000}
seconds=${3:-30}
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
cat >"$work/seed/exchange.toml" <<SEED
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = $(tests/fakes/open-day.sh)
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

# A socket a client, here and in the gateway.
ulimit -n "$(ulimit -Hn)"

export DSE_DISCOVERY=127.0.0.1:28941 DSE_DOMAIN_ID=141 DSE_LOG_LEVEL=warn
DSE_DATA_DIR="$work/data" DSE_SEED_DIR="$work/seed" DSE_DISCOVERY_SERVER=127.0.0.1:28941 \
  DSE_HEALTH_ADDR=127.0.0.1:28942 "$build/data-service/dse-data-service" >"$work/data.log" 2>&1 &
pids+=($!)
DSE_DATA_DIR="$work/engine" DSE_HEALTH_ADDR=127.0.0.1:28943 DSE_MAX_ORDERS=100000 \
  DSE_JOURNAL_SYNC=none "$build/matching-engine/dse-matching-engine" >"$work/engine.log" 2>&1 &
pids+=($!)
# Every client comes from this host: the limit of an address is lifted for the measurement.
DSE_HEALTH_ADDR=127.0.0.1:28944 DSE_FIX_ADDR=127.0.0.1:28945 DSE_HTTP_ADDR=127.0.0.1:28946 \
  DSE_WS_CONNECTIONS_PER_ADDRESS=1000000 DSE_WS_CONNECTIONS_TOTAL=1000000 DSE_HTTP_THREADS="${DSE_HTTP_THREADS:-4}" \
  "$build/fix-gateway/dse-fix-gateway" >"$work/gateway.log" 2>&1 &
gateway=$!
pids+=("$gateway")

ready() {
  DSE_HEALTH_ADDR=127.0.0.1:$1 "$build/data-service/dse-data-service" healthcheck >/dev/null 2>&1
}
for _ in $(seq 1 120); do
  if ready 28942 && ready 28943 && ready 28944; then
    break
  fi
  sleep 0.5
done
if ! (ready 28942 && ready 28943 && ready 28944); then
  cat "$work"/*.log >&2
  exit 1
fi
sleep 3

# The book changes for as long as the clients connect and measure, and a little longer.
"$build/tests/dse-loadgen" book LOADA 90 20 $((seconds + 150)) >"$work/loadgen.out" 2>&1 &
loadgen=$!
pids+=("$loadgen")

megabytes() {
  awk '/^VmRSS:/ { printf "%d", ($2 + 512) / 1024 }' "/proc/$1/status"
}
status=0
"$build/tests/dse-ws-fanout" 127.0.0.1:28946 LOADA "$clients" "$seconds" || status=$?
echo "gateway.ws.memory $(megabytes "$gateway") MB"
if ((status != 0)); then
  tail -5 "$work/gateway.log" "$work/loadgen.out" >&2 || true
fi
[[ "$status" -eq 0 ]]

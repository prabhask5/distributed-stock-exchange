#!/usr/bin/env bash
# Order to acknowledgement through the real binaries on one host (§ Performance): a data service, an
# engine with the journal not made durable (`DSE_JOURNAL_SYNC=none`) and a gateway, one market
# that trades all day.
#
#   tests/bench/e2e_latency.sh <build directory> session [orders a second] [seconds]
#       the session API: order -> engine -> report, at 10,000 orders a second, the three on one
#       host and through shared memory (`DSE_DDS_SHARED_MEMORY=on`)
#   tests/bench/e2e_latency.sh <build directory> session-batch [orders a second] [seconds]
#       the same with the journal made durable before each acknowledgement (`batch`): its lines
#       are `e2e.session_batch.*`
#   tests/bench/e2e_latency.sh <build directory> session-udp [orders a second] [seconds]
#       the same over UDP, as the services talk unless told otherwise; `e2e.session_udp.*`
#   tests/bench/e2e_latency.sh <build directory> fix [orders a second] [seconds]
#       a FIX client: D -> gateway -> engine -> gateway -> 8, at 40 a second (a FIX session
#       may send 50)
#
# With DSE_BENCH_DATA_SERVICES=2 (or 3) there are so many copies of the data service, which the
# budgets are not about: `copy.behind` and `copy.catchup` are then said of the last of them too.
#
# Prints `engine.start.ready` (from the engine's start to its health saying ready, its journal
# empty and the data service running), the load generator's `e2e.<mode>.*` lines and, for the
# session runs, `data.behind` (the
# reports the data service had yet to record when the load ended) and `data.catchup` (how long
# until it had them all).
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
mode=$2
sync=none
variant=
export DSE_DDS_SHARED_MEMORY=on
case "$mode" in
  session-batch)
    mode=session sync=batch variant=session_batch
    ;;
  session-udp)
    mode=session variant=session_udp
    export DSE_DDS_SHARED_MEMORY=off
    ;;
esac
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

export DSE_DISCOVERY=127.0.0.1:28921 DSE_DOMAIN_ID=121 DSE_LOG_LEVEL=warn
copies=${DSE_BENCH_DATA_SERVICES:-1}
for copy in $(seq 2 "$copies"); do
  DSE_DISCOVERY+=,127.0.0.1:$((28920 + copy * 10))
done
ready() {
  DSE_HEALTH_ADDR=127.0.0.1:$1 "$build/data-service/dse-data-service" healthcheck >/dev/null 2>&1
}
milliseconds() { date +%s%3N; }

# Every report is kept, so that they can be counted: they are one account's.
export DSE_ACCOUNT_HISTORY=1000000000
DSE_DATA_DIR="$work/data" DSE_SEED_DIR="$work/seed" DSE_DISCOVERY_SERVER=127.0.0.1:28921 \
  DSE_HEALTH_ADDR=127.0.0.1:28922 "$build/data-service/dse-data-service" >"$work/data.log" 2>&1 &
pids+=($!)
for copy in $(seq 2 "$copies"); do
  DSE_DATA_DIR="$work/data-$copy" DSE_SEED_DIR="$work/seed" \
    DSE_DISCOVERY_SERVER=127.0.0.1:$((28920 + copy * 10)) \
    DSE_HEALTH_ADDR=127.0.0.1:$((28921 + copy * 10)) \
    "$build/data-service/dse-data-service" >"$work/data-$copy.log" 2>&1 &
  pids+=($!)
done
for _ in $(seq 1 600); do
  ! ready 28922 || break
  sleep 0.05
done
# The engine's start, timed: the data service is there, as it is when an engine is restarted.
started=$(milliseconds)
DSE_DATA_DIR="$work/engine" DSE_HEALTH_ADDR=127.0.0.1:28923 DSE_MAX_ORDERS=100000 \
  DSE_JOURNAL_SYNC=$sync "$build/matching-engine/dse-matching-engine" >"$work/engine.log" 2>&1 &
pids+=($!)
for _ in $(seq 1 1200); do
  ! ready 28923 || break
  sleep 0.01
done
ready 28923 && echo "engine.start.ready $(($(milliseconds) - started)) ms"
DSE_HEALTH_ADDR=127.0.0.1:28924 DSE_FIX_ADDR=127.0.0.1:28925 DSE_HTTP_ADDR=off \
  "$build/fix-gateway/dse-fix-gateway" >"$work/gateway.log" 2>&1 &
pids+=($!)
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
  rate=0
fi
status=0
((rate == 0)) ||
  "$build/tests/dse-loadgen" session LOADA 90 "$rate" "$seconds" >"$work/loadgen.out" || status=$?
if [[ -f "$work/loadgen.out" ]]; then
  if [[ -n "$variant" ]]; then
    sed "s/^e2e\.session\./e2e.$variant./" "$work/loadgen.out"
  else
    cat "$work/loadgen.out"
  fi
fi
refused=$(awk '$1 == "e2e.session.refused" { print $2 }' "$work/loadgen.out" 2>/dev/null || true)
# The data service records every report (§ Data service): how far behind the engine it is when the
# load ends, and how long it takes to have them all. Up to a second of them waits for the next
# commit, so it is the time that says whether the queue grows. Each order that reached the engine is two
# reports, its acceptance and its cancel; one the gateway refused is none.
behind() {
  python3 - "$1" "$2" "$(((rate * seconds - ${refused:-0}) * 2))" <<'PYTHON'
import sqlite3, sys, time
what, database, expected = sys.argv[1], sys.argv[2], int(sys.argv[3])
def recorded():
    with sqlite3.connect(f"file:{database}?mode=ro", uri=True, timeout=30) as connection:
        return connection.execute("SELECT count(*) FROM executions").fetchone()[0]
if expected == 0:
    sys.exit(0)  # the FIX run: too few reports to say anything
began = time.monotonic()
first = recorded()
have = first
while have < expected and time.monotonic() - began < 120:
    time.sleep(0.05)
    have = recorded()
print(f"{what}.behind {max(0, expected - first)} reports")
print(f"{what}.catchup {int((time.monotonic() - began) * 1000)} ms")
if have < expected:
    print(f"dse-loadgen: the data service has {have} of {expected} reports", file=sys.stderr)
    sys.exit(1)
PYTHON
}
if ((copies > 1)); then
  behind copy "$work/data-$copies/dse.db"
fi
behind data "$work/data/dse.db"
[[ "$status" -eq 0 ]]

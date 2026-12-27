#!/usr/bin/env bash
# The soak (§ Performance): the exchange for hours, with two data services, an engine for each of its two
# markets and two gateways, the trading day shortened so that the run covers ten of them, the
# simulator making the market and a load generator standing in for people. It passes when every
# service is still ready at the end, none logged an error, the memory of each is flat once the
# first days are over, the data service has recorded the day's trades, and its copy has them too.
#
#   tests/soak/soak.sh <build directory>
#
# Environment:
#   DSE_SOAK_SECONDS   how long (default 18000: five hours, within a hosted runner's six)
#   DSE_SOAK_DAY       the length of a trading day in seconds (default 1800)
#   DSE_SOAK_RATE      the load generator's orders a second (default 20)
#
# Prints `soak.*` lines; the memory of each service, sampled every minute, is left in
# build/soak/memory.csv and the logs in build/soak/.
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
seconds=${DSE_SOAK_SECONDS:-18000}
day=${DSE_SOAK_DAY:-1800}
rate=${DSE_SOAK_RATE:-20}
out=build/soak
rm -rf "$out"
mkdir -p "$out"
work=$(mktemp -d)
pids=()
# shellcheck disable=SC2317 # called by the trap
cleanup() {
  for pid in "${pids[@]}"; do
    kill "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
  rm -rf "$work"
}
trap cleanup EXIT

# Two markets, each day `day` seconds long: closed, pre-open, open, closing call.
continuous=$((day - 60 - 120 - 120))
mkdir "$work/seed"
cat >"$work/seed/exchange.toml" <<SEED
[[market]]
id = 1
name = "main"
closed_seconds = 60
pre_open_seconds = 120
continuous_seconds = $continuous
closing_call_seconds = 120
closing_cutoff_seconds = 0

[[market]]
id = 2
name = "growth"
closed_seconds = 60
pre_open_seconds = 120
continuous_seconds = $continuous
closing_call_seconds = 120
closing_cutoff_seconds = 0

[[instrument]]
symbol = "SOAKA"
market = 1
name = "Example Alpha"
sector = "Technology"
reference_price = "100.00"
volatility = 2000

[[instrument]]
symbol = "SOAKB"
market = 1
name = "Example Beta"
sector = "Energy"
reference_price = "42.50"
volatility = 3000

[[instrument]]
symbol = "SOAKC"
market = 2
name = "Example Gamma"
sector = "Technology"
reference_price = "8.20"
volatility = 5000
SEED

export DSE_DISCOVERY=127.0.0.1:28931,127.0.0.1:28932 DSE_DOMAIN_ID=131 DSE_LOG_LEVEL=info
ready() {
  DSE_HEALTH_ADDR=127.0.0.1:$1 "$build/data-service/dse-data-service" healthcheck >/dev/null 2>&1
}
names=()
ports=()
# start <name> <health port> <program>: with the environment of the call.
start() {
  DSE_NODE_NAME=$1 DSE_HEALTH_ADDR=127.0.0.1:$2 "$build/$3" >"$out/$1.log" 2>&1 &
  pids+=($!)
  names+=("$1")
  ports+=("$2")
}
for number in 1 2; do
  DSE_DATA_DIR="$work/data-$number" DSE_SEED_DIR="$work/seed" \
    DSE_DISCOVERY_SERVER=127.0.0.1:$((28930 + number)) \
    start "data-$number" $((28940 + number)) data-service/dse-data-service
done
# The engines keep few messages for those who missed some, so that their rings are full in the
# first days and what grows after that is something else.
for market in main growth; do
  DSE_DATA_DIR="$work/engine-$market" DSE_MARKETS=$market DSE_MAX_ORDERS=100000 \
    DSE_RETRANSMIT_WINDOW=32768 \
    start "engine-$market" $((28943 + ${#names[@]})) matching-engine/dse-matching-engine
done
for number in 1 2; do
  DSE_FIX_ADDR=127.0.0.1:$((28950 + number)) DSE_HTTP_ADDR=127.0.0.1:$((28960 + number)) \
    DSE_SESSION_SECRET=FAKE-session-secret-of-the-soak-0123456789 DSE_SIM=on DSE_SIM_SEED=7 \
    start "gateway-$number" $((28970 + number)) fix-gateway/dse-fix-gateway
done
services=("${pids[@]}")
all_ready() {
  local port
  for port in "${ports[@]}"; do
    ready "$port" || return 1
  done
}
for _ in $(seq 1 240); do
  ! all_ready || break
  sleep 0.5
done
if ! all_ready; then
  echo "soak: the services did not become ready" >&2
  tail -20 "$out"/*.log >&2
  exit 1
fi

# People: immediate-or-cancel orders far below the market, all the time, whatever the phase. (Ten
# dollars under it was not far enough for five hours: the price came down to them, and they had
# spent their money after two.)
DSE_LOG_LEVEL=warn "$build/tests/dse-loadgen" session SOAKA 10 "$rate" "$seconds" \
  >"$out/loadgen.out" 2>"$out/loadgen.log" &
pids+=($!)
loadgen_pid=$!

rss() { awk '/^VmRSS/ { print int($2 / 1024) }' "/proc/$1/status" 2>/dev/null || echo 0; }
(IFS=, && echo "seconds,${names[*]}") >"$out/memory.csv"
began=$(date +%s)
while (($(date +%s) - began < seconds)); do
  for pid in "${services[@]}"; do
    if ! kill -0 "$pid" 2>/dev/null; then
      echo "soak: a service ended after $(($(date +%s) - began)) s" >&2
      tail -30 "$out"/*.log >&2
      exit 1
    fi
  done
  row=$(($(date +%s) - began))
  for pid in "${services[@]}"; do
    row+=,$(rss "$pid")
  done
  echo "$row" >>"$out/memory.csv"
  sleep 60
done
wait "$loadgen_pid" || true

status=0
for port in "${ports[@]}"; do
  ready "$port" || {
    echo "soak: the service with health on $port is not ready at the end" >&2
    status=1
  }
done
grep -q '^e2e.session.rate ' "$out/loadgen.out" || {
  echo "soak: the load generator did not finish" >&2
  status=1
}
sed 's/^e2e\.session\./soak.people./' "$out/loadgen.out"
python3 - "$out" "$work" "${names[@]}" <<'PYTHON' || status=1
import csv, re, sqlite3, sys, pathlib, time
out, work, services = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]), sys.argv[3:]
failed = False

# Memory: after the first fifth of the run (the books filled, the first days over), the most
# any service holds in the last fifth is no more than a tenth above the most it held in the
# second fifth, and 16 MB.
rows = list(csv.DictReader(open(out / "memory.csv")))
for service in services:
    values = [int(row[service]) for row in rows]
    fifth = max(1, len(values) // 5)
    early = max(values[fifth:2 * fifth] or values)
    late = max(values[-fifth:])
    print(f"soak.{service}.memory.early {early} MB")
    print(f"soak.{service}.memory.late {late} MB")
    if late > early * 1.1 + 16:
        print(f"soak: {service} grew from {early} MB to {late} MB", file=sys.stderr)
        failed = True

# Errors: none, in any service's log.
for log in (f"{service}.log" for service in services):
    errors = [line for line in open(out / log, errors="replace")
              if re.search(r" (ERROR|CRITICAL) ", line)]
    print(f"soak.{log.removesuffix('.log')}.errors {len(errors)} lines")
    for line in errors[:10]:
        print(f"soak: {log}: {line.rstrip()}", file=sys.stderr)
    failed |= bool(errors)

# What the data service recorded: the simulator traded.
with sqlite3.connect(f"file:{work / 'data-1' / 'dse.db'}?mode=ro", uri=True, timeout=30) as connection:
    count, = connection.execute("SELECT count(*) FROM executions").fetchone()
    trades, = connection.execute("SELECT count(*) FROM trades").fetchone()
    # A market that stopped, or a data service that no longer hears it, is seen by the longest time
    # without a trade: a day has a closed phase and two calls, and no more than that.
    quiet, = connection.execute(
        "SELECT max(gap) FROM (SELECT (lead(time, 1, ?) OVER (ORDER BY time) - time) / 1e9 AS gap"
        " FROM trades)", (time.time_ns(),)).fetchone()
print(f"soak.executions {count} reports kept")
print(f"soak.trades {trades} trades")
if trades == 0:
    print("soak: nothing traded: the simulator did not make a market", file=sys.stderr)
    failed = True
else:
    print(f"soak.longest_without_a_trade {quiet:.0f} s")
    if quiet > 600:
        print(f"soak: {quiet:.0f} s went by without a trade on record", file=sys.stderr)
        failed = True
# The two data services are the same record: what one has that the other has not is what was on its
# way when they were read, one after the other.
def recorded(name):
    with sqlite3.connect(f"file:{work / name / 'dse.db'}?mode=ro", uri=True, timeout=30) as connection:
        return dict(connection.execute("SELECT market_id, report_seq FROM applied"))
first, second = recorded("data-1"), recorded("data-2")
apart = max(abs(first[market] - second.get(market, 0)) for market in first)
print(f"soak.copy.apart {apart} reports")
if first.keys() != second.keys() or apart > 2000:
    print("soak: the copy of the data service does not have what the other has", file=sys.stderr)
    failed = True
sys.exit(1 if failed else 0)
PYTHON
exit "$status"

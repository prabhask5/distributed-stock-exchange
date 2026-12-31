#!/usr/bin/env bash
# What the whole exchange costs with the simulator at its default rate (§ Performance): the
# all-in-one with the seed's 24 symbols, every market open all day so that the bots never
# rest, measured for a minute after half a minute to settle. Prints, for
# scripts/check-budgets.py:
#
#   deployment.sim.cpu <thousandths of a processor> permille
#   deployment.sim.gateway <thousandths of a processor, the gateway alone> permille
#   deployment.sim.memory <megabytes> MB
#   deployment.sim.disk <kilobytes written to the disk a second> KB/s
#
#   tests/bench/sim_load.sh <build directory> [seconds]
set -euo pipefail
cd "$(dirname "$0")/../.."

build=$1
seconds=${2:-60}
work=$(mktemp -d)
pid=
cleanup() {
  if [[ -n "$pid" ]]; then
    kill "$pid" 2>/dev/null || true
    wait "$pid" 2>/dev/null || true
  fi
  rm -rf "$work"
}
trap cleanup EXIT

# The seed, with every market open all day.
mkdir -p "$work/seed"
python3 - "$PWD/deploy/seed/exchange.toml" "$work/seed/exchange.toml" "$(tests/fakes/open-day.sh)" <<'PYTHON'
import re
import sys

text = open(sys.argv[1]).read()
always = (
    f"closed_seconds = 1\npre_open_seconds = 1\ncontinuous_seconds = {sys.argv[3]}\n"
    "closing_call_seconds = 1\nclosing_cutoff_seconds = 0\n"
)
text = re.sub(r'(\[\[market\]\]\nid = \d+\nname = "[^"]+"\n)', lambda found: found.group(1) + always, text)
open(sys.argv[2], "w").write(text)
PYTHON

DSE_DATA_DIR="$work/state" DSE_SEED_DIR="$work/seed" DSE_HEALTH_ADDR=127.0.0.1:28951 \
  DSE_FIX_ADDR=127.0.0.1:28952 DSE_HTTP_ADDR=127.0.0.1:28953 DSE_SIM=on DSE_SIM_SEED=1 \
  DSE_LOG_LEVEL=warn DSE_JOURNAL_SYNC=batch \
  "$build/deploy/all-in-one/dse-all-in-one" "$build/data-service/dse-data-service" \
  "$build/matching-engine/dse-matching-engine" "$build/fix-gateway/dse-fix-gateway" \
  >"$work/log" 2>&1 &
pid=$!
for _ in $(seq 1 240); do
  if DSE_HEALTH_ADDR=127.0.0.1:28951 "$build/fix-gateway/dse-fix-gateway" healthcheck >/dev/null 2>&1; then
    break
  fi
  sleep 0.5
done
DSE_HEALTH_ADDR=127.0.0.1:28951 "$build/fix-gateway/dse-fix-gateway" healthcheck >/dev/null ||
  { tail -20 "$work/log" >&2; exit 1; }
sleep 30

mapfile -t children < <(pgrep -P "$pid")
ticks() {
  local total=0
  for child in "$@"; do
    # utime and stime: the 14th and 15th fields, after the command's name in parentheses.
    read -r -a fields < <(sed 's/^.*) //' "/proc/$child/stat")
    total=$((total + fields[11] + fields[12]))
  done
  echo "$total"
}
written() {
  local total=0
  for child in "${children[@]}"; do
    total=$((total + $(awk '/^write_bytes/ { print $2 }' "/proc/$child/io")))
  done
  echo "$total"
}
# The gateway runs the traders: what they remember must not cost more the longer it runs.
gateway=$(pgrep -P "$pid" dse-fix-gateway)
before=$(ticks "${children[@]}")
gateway_before=$(ticks "$gateway")
written_before=$(written)
sleep "$seconds"
after=$(ticks "${children[@]}")
gateway_after=$(ticks "$gateway")
written_after=$(written)
hertz=$(getconf CLK_TCK)
echo "deployment.sim.cpu $(((after - before) * 1000 / hertz / seconds)) permille"
echo "deployment.sim.gateway $(((gateway_after - gateway_before) * 1000 / hertz / seconds)) permille"
resident=0
for child in "${children[@]}"; do
  resident=$((resident + $(awk '/^VmRSS/ { print $2 }' "/proc/$child/status")))
done
echo "deployment.sim.memory $((resident / 1024)) MB"
disk=$(((written_after - written_before) / 1024 / seconds))
# A file system in memory writes nothing, and would hold any budget.
((disk > 0)) || { echo "dse-sim-load: $work is not on a disk" >&2; exit 1; }
echo "deployment.sim.disk $disk KB/s"
prints=$(curl -s "http://127.0.0.1:28953/api/v1/trades?symbol=QUILO" | grep -o '"trade_id"' | wc -l || true)
echo "dse-sim-load: QUILO has $prints prints on its first page" >&2

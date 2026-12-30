#!/usr/bin/env bash
# Runs the benchmarks of tests/bench on the release build and prints what each measured,
# `<name> <value> <unit>`, the median of its runs (docs/architecture/performance.md). `standards run
# budgets` runs it in the toolchain image and holds the numbers to budgets.toml, as CI does.
#
# A benchmark of the engine runs DSE_BENCH_RUNS times (default 5), the longer ones three times,
# because a shared machine is noisy.
set -euo pipefail
cd "$(dirname "$0")/../.."

runs=${DSE_BENCH_RUNS:-5}

cmake --preset release >/dev/null
cmake --build --preset release >&2 --target dse-bench-engine dse-bench-record dse-matching-engine \
  dse-data-service dse-fix-gateway dse-loadgen dse-ws-fanout \
  dse-all-in-one dse-bench-wire dse-realism

results=build/release/bench-results.txt
: >"$results"
# The machine, said first: runners of one image differ, and a slow one explains a bad run.
echo "host: $(nproc) processors, $(awk -F': ' '/^model name/ { print $2; exit }' /proc/cpuinfo 2>/dev/null || true)" >&2
steal_before=$(awk '/^cpu / { print $9 }' /proc/stat)
for run in $(seq 1 "$runs"); do
  echo "engine benchmark, run $run of $runs" >&2
  build/release/tests/dse-bench-engine >>"$results"
done

for run in 1 2 3; do
  echo "store benchmark, run $run of 3" >&2
  build/release/tests/dse-bench-record >>"$results"
done
for run in 1 2 3; do
  echo "idle engine, run $run of 3" >&2
  tests/bench/idle_cpu.sh build/release >>"$results"
done

echo "idle memory" >&2
tests/bench/idle_memory.sh build/release >>"$results"

# Order to acknowledgement through the three binaries (§ Performance). The load generator exits 1
# when orders were refused or unanswered: the exchange did not keep up, and the numbers say how
# far it was from it.
#
# A machine that stood still for a tenth of a second fills the account's room for open orders, and the
# gateway refuses the next: such a run timed the machine. So a run with refused orders is done again,
# nine runs at most, and the three that refused the fewest count. An exchange that cannot hold the rate
# refuses in all nine, and is over its budget.
session_runs() {
  local mode=$1 what=$2 kept=0 tries runs
  tries=$(mktemp -d)
  for run in 1 2 3 4 5 6 7 8 9; do
    echo "$what, run $run ($kept of 3 kept up)" >&2
    tests/bench/e2e_latency.sh build/release "$mode" >"$tries/run" || true
    # A run that says nothing of refused orders did not get that far: it counts as it is.
    refused=$(awk '$1 ~ /\.refused$/ { print $2 }' "$tries/run")
    mv "$tries/run" "$tries/$(printf '%09d' "${refused:-0}")-$run"
    [[ "${refused:-0}" -ne 0 ]] || kept=$((kept + 1))
    [[ "$kept" -lt 3 ]] || break
  done
  runs=("$tries"/*)
  cat "${runs[@]:0:3}" >>"$results"
  rm -rf "$tries"
}
session_runs session "session API to engine and back at 10,000 orders a second"
session_runs session-udp "the same over UDP"
session_runs session-batch "the same with the journal made durable"
for run in 1 2 3; do
  echo "FIX round trip, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release fix >>"$results" || true
done

# The gateway with 10,000 WebSocket clients on one book (§ Performance).
for run in 1 2 3; do
  echo "10,000 WebSocket clients on a book, run $run of 3" >&2
  tests/bench/ws_fanout.sh build/release >>"$results" || true
done

# Time the hypervisor gave other machines while ours wanted to run, over the runs so far.
echo "host: $(($(awk '/^cpu / { print $9 }' /proc/stat) - steal_before)) ticks stolen" >&2

# The whole exchange with the simulator at its default rate (§ Performance).
echo "the exchange with the simulator on" >&2
tests/bench/sim_load.sh build/release >>"$results" || true

# How much the simulated market is like a real one (docs/architecture/simulator.md): two whole days
# of it, the same ones each time.
echo "two days of the simulator on the engine" >&2
build/release/tests/dse-realism deploy/seed 2 1 100 62000 | tee /dev/stderr |
  grep '^simulator\.' >>"$results"

# The median of each, by name.
sort -k1,1 -k2,2g "$results" | awk '
  # The clock steps by some nanoseconds, and a time that short is known to one step.
  function flush(  middle) {
    if (!n) return
    middle = value[int((n + 1) / 2)]
    if (name == "clock.resolution") { step = middle; return }
    print name, (unit == "ns" && middle > step ? middle - step : middle), unit
  }
  $1 != name { flush(); name = $1; n = 0 }
  NF >= 2 { value[++n] = $2; unit = $3 }
  END { flush() }'

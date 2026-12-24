#!/usr/bin/env bash
# Runs the benchmarks of tests/bench on the release build and prints what each measured,
# `<name> <value> <unit>`, the median of its runs (docs/spec/11-performance.md). `standards run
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
  dse-all-in-one

results=build/release/bench-results.txt
: >"$results"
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

# Order to acknowledgement through the three binaries (spec 11). The load generator exits 1
# when orders were refused or unanswered: the exchange did not keep up, and the numbers say how
# far it was from it.
for run in 1 2 3; do
  echo "session API to engine and back at 10,000 orders a second, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release session >>"$results" || true
done
for run in 1 2 3; do
  echo "FIX round trip, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release fix >>"$results" || true
done

# The gateway with 10,000 WebSocket clients on one book (spec 11).
for run in 1 2 3; do
  echo "10,000 WebSocket clients on a book, run $run of 3" >&2
  tests/bench/ws_fanout.sh build/release >>"$results" || true
done

# The whole exchange with the simulator at its default rate (spec 11).
echo "the exchange with the simulator on" >&2
tests/bench/sim_load.sh build/release >>"$results" || true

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

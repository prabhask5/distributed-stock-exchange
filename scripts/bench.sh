#!/usr/bin/env bash
# Runs the benchmarks of tests/bench on the release build and holds them to
# budgets.toml (docs/spec/11-performance.md).
#
#   scripts/bench.sh            run and compare with the budgets
#   scripts/bench.sh --report   run and print; do not fail on a budget
#
# Run it inside the toolchain image (`scripts/ci.sh budgets` does). Each
# budgeted benchmark runs DSE_BENCH_RUNS times (default 5) and its median
# counts, because a shared machine is noisy.
set -euo pipefail
cd "$(dirname "$0")/.."

report=0
[[ "${1:-}" == "--report" ]] && report=1
runs=${DSE_BENCH_RUNS:-5}

cmake --preset release >/dev/null
cmake --build --preset release --target dse-bench-engine dse-bench-bitmap dse-bench-record dse-matching-engine \
  dse-data-service dse-fix-gateway dse-loadgen dse-ws-fanout dse-all-in-one dse-bench-wire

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

# Order to acknowledgement through the three binaries (spec 11). The load generator exits 1
# when orders were refused or unanswered: the exchange did not keep up, and the numbers say how
# far it was from it.
for run in 1 2 3; do
  echo "session API to engine and back at 10,000 orders a second, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release session >>"$results" || true
done
for run in 1 2 3; do
  echo "the same over UDP, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release session-udp >>"$results" || true
done
for run in 1 2 3; do
  echo "the same with the journal made durable, run $run of 3" >&2
  tests/bench/e2e_latency.sh build/release session-batch >>"$results" || true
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

# Time the hypervisor gave other machines while ours wanted to run, over the runs so far.
echo "host: $(($(awk '/^cpu / { print $9 }' /proc/stat) - steal_before)) ticks stolen" >&2

# The whole exchange with the simulator at its default rate (spec 11).
echo "the exchange with the simulator on" >&2
tests/bench/sim_load.sh build/release >>"$results" || true

echo
build/release/tests/dse-bench-bitmap --benchmark_min_time=0.2s
echo
if ((report == 1)); then
  scripts/check-budgets.py --except image. "$results" || true
else
  scripts/check-budgets.py --except image. "$results"
fi

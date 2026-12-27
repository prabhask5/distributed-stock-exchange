#!/usr/bin/env bash
# Where the matching path spends its time (§ Performance): the engine's benchmark under `perf record`
# with call graphs (the release build keeps frame pointers), folded into a flame graph when
# Brendan Gregg's FlameGraph scripts are on the PATH, and the functions it ran most, counted by
# the profile-guided build, either way.
#
#   scripts/profile.sh            writes build/profile/ (perf.data, engine.svg, counts.txt)
#
# `perf` is not in the toolchain image: run this on a Linux host that has it (`linux-perf` on
# Debian), with `kernel.perf_event_paranoid` at 1 or less. Without it, only the counts are made.
set -euo pipefail
cd "$(dirname "$0")/.."

out=build/profile
mkdir -p "$out"
scripts/pgo.sh
llvm-profdata show --topn=40 build/pgo/dse.profdata | c++filt >"$out/counts.txt"
echo "profile: the functions run most are in $out/counts.txt"

if ! command -v perf >/dev/null; then
  echo "profile: perf is not installed; no flame graph" >&2
  exit 0
fi
cmake --preset release >/dev/null
cmake --build --preset release --target dse-bench-engine
perf record -g -o "$out/perf.data" build/release/tests/dse-bench-engine >/dev/null
if command -v stackcollapse-perf.pl >/dev/null && command -v flamegraph.pl >/dev/null; then
  perf script -i "$out/perf.data" | stackcollapse-perf.pl | flamegraph.pl >"$out/engine.svg"
  echo "profile: $out/engine.svg"
else
  perf report -i "$out/perf.data" --stdio --no-children | head -60
fi

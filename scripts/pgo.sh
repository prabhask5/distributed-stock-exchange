#!/usr/bin/env bash
# Makes the profile the release images are built with (§ Performance): the engine's benchmark, run by
# a build that counts what it runs, its counts merged into build/pgo/dse.profdata for the
# `release-pgo` preset. The benchmark is the matching path's workload (a steady book of 16
# symbols: adds, cancels, replaces and marketable orders), which is what the profile is for.
#
#   scripts/pgo.sh
#
# Run it inside the toolchain image (the components' Dockerfiles do, before their build).
set -euo pipefail
cd "$(dirname "$0")/.."

cmake --preset pgo-generate >/dev/null
cmake --build --preset pgo-generate --target dse-bench-engine
rm -rf build/pgo
mkdir -p build/pgo/raw
LLVM_PROFILE_FILE="$PWD/build/pgo/raw/engine-%p.profraw" \
  build/pgo-generate/tests/dse-bench-engine --benchmark_min_time=0.2s >/dev/null
llvm-profdata merge -o build/pgo/dse.profdata build/pgo/raw/*.profraw
echo "pgo: build/pgo/dse.profdata from $(find build/pgo/raw -name '*.profraw' | wc -l) runs"

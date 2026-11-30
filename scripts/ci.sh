#!/usr/bin/env bash
# Runs what CI runs (spec 14).
#
#   scripts/ci.sh             every stage
#   scripts/ci.sh static unit some stages
#
# Stages that compile or run the code execute inside the toolchain image; from
# a plain checkout this script starts the container itself, so Docker is the
# only thing a machine needs. The image is the local `dse-toolchain:<hash>` if
# scripts/build-toolchain.sh has built it, otherwise the one pinned in
# deploy/toolchain.ref.
#
# Environment:
#   DSE_TIDY=full          clang-tidy on every file, not only those changed since main
#   DSE_FUZZ_SECONDS=60    how long each fuzz target runs
set -euo pipefail
cd "$(dirname "$0")/.."

toolchain_stages=(static build unit sanitizers fuzz integration compat fix api budgets)
host_stages=(e2e images)
all_stages=("${toolchain_stages[@]}" "${host_stages[@]}")

log() {
  printf '\n==> %s\n' "$*"
}

# --- stages -----------------------------------------------------------------

build_preset() {
  cmake --preset "$1" >/dev/null
  cmake --build --preset "$1"
}

web_install() {
  pnpm -C web install --frozen-lockfile
}

stage_static() {
  log "toolchain pin"
  scripts/build-toolchain.sh --check-ref

  log "clang-format"
  git ls-files '*.cpp' '*.hpp' ':!reference/' | xargs -r clang-format --dry-run --Werror

  log "cmake-format"
  git ls-files 'CMakeLists.txt' '*/CMakeLists.txt' ':!reference/' | xargs -r cmake-format --check

  log "shellcheck"
  git ls-files '*.sh' ':!reference/' | xargs -r shellcheck

  log "hygiene, test locations, links"
  scripts/check-hygiene.sh
  scripts/check-tests-location.sh
  scripts/check-links.py

  log "generated files"
  scripts/check-generated.sh

  log "clang-tidy"
  cmake --preset dev >/dev/null
  local base="" files
  if [[ "${DSE_TIDY:-changed}" != full ]]; then
    base=$(git merge-base HEAD origin/main 2>/dev/null || true)
  fi
  if [[ -n "$base" ]]; then
    files=$(git diff --name-only --diff-filter=d "$base" -- '*.cpp' ':!reference/')
  else
    files=$(git ls-files '*.cpp' ':!reference/')
  fi
  # Fuzz targets are compiled only by the fuzz preset.
  files=$(grep -v '^tests/fuzz/' <<<"$files" || true)
  if [[ -n "$files" ]]; then
    # shellcheck disable=SC2086 # one argument per file
    run-clang-tidy -quiet -p build/dev $files
  fi

  log "web: eslint, prettier, knip, tsc"
  web_install
  pnpm -C web lint
}

stage_build() {
  log "release"
  build_preset release
  log "debug"
  build_preset debug
  log "web"
  web_install
  pnpm -C web build
}

stage_unit() {
  build_preset dev
  ctest --preset dev -L unit
  log "web"
  web_install
  pnpm -C web test
}

stage_sanitizers() {
  log "AddressSanitizer and UndefinedBehaviorSanitizer"
  build_preset asan
  ctest --preset asan
  log "ThreadSanitizer"
  build_preset tsan
  ctest --preset tsan
}

stage_fuzz() {
  build_preset fuzz
  local seconds=${DSE_FUZZ_SECONDS:-60} binary target found artifacts
  for binary in build/fuzz/tests/fuzz/fuzz_*; do
    target=${binary##*/fuzz_}
    log "fuzz $target for ${seconds}s"
    # New inputs go to a scratch directory; the committed corpus is read-only input.
    found=build/fuzz/found/$target
    artifacts=build/fuzz/artifacts/$target/
    mkdir -p "$found" "$artifacts"
    "$binary" -max_total_time="$seconds" -timeout=10 -print_final_stats=1 \
      -artifact_prefix="$artifacts" "$found" "tests/fuzz/corpus/$target"
  done
}

stage_integration() {
  build_preset dev
  ctest --preset dev -L integration
}

# TODO(M1): run the previous release's binaries against this build (tests/compat).
stage_compat() {
  echo "compat: no release exists to compare with"
}

# TODO(M5): FIX conformance suites against the built gateway.
stage_fix() {
  echo "fix: the gateway has no FIX acceptor yet"
}

# TODO(M7): web API tests against a running gateway.
stage_api() {
  echo "api: the gateway has no web API yet"
}

# TODO(M2): benchmarks against budgets.toml.
stage_budgets() {
  echo "budgets: no benchmarks yet"
}

# TODO(M5): Playwright against deploy/compose.yml.
stage_e2e() {
  echo "e2e: no end-to-end scenarios yet"
}

# TODO(M1): discovery tests on Docker networks; TODO(M6): component images.
stage_images() {
  echo "images: no images yet"
}

# --- running stages -----------------------------------------------------------

toolchain_image() {
  local hash ref
  hash=$(scripts/build-toolchain.sh --print-hash)
  if docker image inspect "dse-toolchain:$hash" >/dev/null 2>&1; then
    echo "dse-toolchain:$hash"
    return
  fi
  ref=$(tr -d '[:space:]' <deploy/toolchain.ref 2>/dev/null || true)
  if [[ "$ref" == *":$hash@sha256:"* ]] && docker pull -q "$ref" >/dev/null 2>&1; then
    echo "$ref"
    return
  fi
  echo "ci: no toolchain image for the current inputs (hash $hash);" \
    "build it with scripts/build-toolchain.sh" >&2
  return 1
}

run_in_toolchain() {
  if [[ -n "${DSE_TOOLCHAIN:-}" ]]; then
    "stage_$1"
    return
  fi
  local image
  image=$(toolchain_image)
  docker run --rm --init \
    --volume "$PWD:/src" --workdir /src \
    --user "$(id -u):$(id -g)" \
    --env HOME=/tmp \
    --env DSE_TIDY --env DSE_FUZZ_SECONDS \
    "$image" scripts/ci.sh "$1"
}

if [[ -n "${DSE_TOOLCHAIN:-}" ]]; then
  export CCACHE_DIR=${CCACHE_DIR:-$PWD/build/.ccache}
  export CMAKE_CXX_COMPILER_LAUNCHER=${CMAKE_CXX_COMPILER_LAUNCHER:-ccache}
  export npm_config_store_dir=${npm_config_store_dir:-$PWD/build/.pnpm-store}
fi

requested=("$@")
if ((${#requested[@]} == 0)); then
  requested=("${all_stages[@]}")
fi
for stage in "${requested[@]}"; do
  if [[ " ${toolchain_stages[*]} " == *" $stage "* ]]; then
    log "stage: $stage"
    run_in_toolchain "$stage"
  elif [[ " ${host_stages[*]} " == *" $stage "* ]]; then
    log "stage: $stage"
    "stage_$stage"
  else
    echo "ci: unknown stage '$stage' (stages: ${all_stages[*]})" >&2
    exit 2
  fi
done
log "passed: ${requested[*]}"

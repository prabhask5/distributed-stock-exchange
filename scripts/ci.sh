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
#   DSE_TOOLCHAIN_IMAGE    the toolchain image to use instead of looking for one
#   DSE_TIDY=full          clang-tidy on every file, not only those changed since main
#   DSE_FUZZ_SECONDS=60    how long each fuzz target runs
#   DSE_FUZZ_BUDGET=6000   or: seconds for all targets together, shared equally (the nightly run,
#                          so that a new target never pushes it past its time limit)
set -euo pipefail
cd "$(dirname "$0")/.."

toolchain_stages=(static build unit sanitizers fuzz integration compat fix budgets e2e)
# Run in the toolchain image as part of a host stage, not by name.
helper_stages=(probe)
# Run by name only, at night: the soak (spec 11, five hours) and the dependency audit (spec 13).
nightly_stages=(soak audit)
host_stages=(images)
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
  scripts/pin-images.sh --check

  log "clang-format"
  git ls-files '*.cpp' '*.hpp' ':!reference/' ':!idl/generated/' | xargs -r clang-format --dry-run --Werror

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
  local seconds=${DSE_FUZZ_SECONDS:-60} binary target found artifacts targets
  targets=(build/fuzz/tests/fuzz/fuzz_*)
  if [[ -n "${DSE_FUZZ_BUDGET:-}" ]]; then
    seconds=$((DSE_FUZZ_BUDGET / ${#targets[@]}))
  fi
  for binary in "${targets[@]}"; do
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

# The previous release's build against this one (spec 03). Before the first
# release there is nothing older, and the harness runs this build against itself.
stage_compat() {
  build_preset dev
  local previous source
  previous=$(git describe --tags --abbrev=0 --match 'v[0-9]*' 2>/dev/null || true)
  if [[ -z "$previous" ]]; then
    log "no release yet: this build against itself"
    tests/compat/run.sh build/dev build/dev
    return
  fi
  log "this build against $previous"
  source=build/compat/$previous
  if [[ ! -d "$source" ]]; then
    git worktree prune
    git worktree add --detach "$source" "$previous" >/dev/null
  fi
  (cd "$source" && build_preset dev)
  tests/compat/run.sh build/dev "$source/build/dev"
}

# The FIX conformance suites (spec 07) against the built services: tests/fix/conftest.py starts
# them on a DDS domain of their own.
stage_fix() {
  build_preset dev
  PYTHONDONTWRITEBYTECODE=1 DSE_BUILD_DIR=build/dev python3 -m pytest tests/fix \
    -p no:cacheprovider -q
  # The supervisor of the all-in-one image (spec 12), as a process, with a FIX client.
  PYTHONDONTWRITEBYTECODE=1 DSE_BUILD_DIR=build/dev python3 -m pytest tests/deploy \
    -p no:cacheprovider -q
}

stage_budgets() {
  scripts/bench.sh
}

# The terminal in a browser (spec 14).
stage_e2e() {
  scripts/e2e.sh
}

# Known vulnerabilities in what the terminal ships (spec 13): new advisories appear without a
# change here, so it runs at night and not on pull requests.
stage_audit() {
  web_install
  pnpm -C web audit --prod --audit-level high
}

# Five hours of trading days of 30 minutes (spec 11): DSE_SOAK_SECONDS shortens it.
stage_soak() {
  cmake --preset release >/dev/null
  cmake --build --preset release --target dse-data-service dse-matching-engine dse-fix-gateway \
    dse-loadgen
  tests/soak/soak.sh build/release
}

# The probe that stands in for the services in the Docker network tests.
stage_probe() {
  cmake --preset dev >/dev/null
  cmake --build --preset dev --target dse-dds-probe dse-test-desk
}

# Docker itself: discovery on its networks, the components' images, compose and Swarm (spec 12).
stage_images() {
  run_in_toolchain probe
  log "discovery on a bridge and a Swarm overlay network"
  tests/deploy/discovery-test.sh build/dev/tests/dse-dds-probe
  log "the components' images"
  mkdir -p build
  : >build/image-results.txt
  scripts/check-image.sh "$(toolchain_image)" build/image-results.txt
  # The image budgets of spec 11, and nothing else of budgets.toml.
  python3 scripts/check-budgets.py --only image. build/image-results.txt
  log "deploy/compose.yml"
  tests/deploy/compose-test.sh "$(toolchain_image)"
  log "three Swarm services: a failed update rolled back, the gateway replaced under load"
  tests/deploy/swarm-test.sh "$(toolchain_image)" build/dev/tests/dse-test-desk
  log "FIX over TLS through Traefik"
  tests/deploy/traefik-test.sh "$(toolchain_image)"
}

# --- running stages -----------------------------------------------------------

toolchain_image() {
  local hash ref
  if [[ -n "${DSE_TOOLCHAIN_IMAGE:-}" ]]; then
    echo "$DSE_TOOLCHAIN_IMAGE"
    return
  fi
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
    --env DSE_TIDY --env DSE_FUZZ_SECONDS --env DSE_FUZZ_BUDGET \
    --env DSE_SOAK_SECONDS --env DSE_SOAK_DAY --env DSE_SOAK_RATE \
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
  if [[ -n "${DSE_TOOLCHAIN:-}" && " ${helper_stages[*]} " == *" $stage "* ]]; then
    "stage_$stage"
  elif [[ " ${toolchain_stages[*]} ${nightly_stages[*]} " == *" $stage "* ]]; then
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

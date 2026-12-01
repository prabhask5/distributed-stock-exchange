#!/usr/bin/env bash
# Builds the toolchain image (spec 12) from deploy/toolchain.Dockerfile.
#
#   scripts/build-toolchain.sh               build and tag dse-toolchain:<hash> locally
#   scripts/build-toolchain.sh --print-hash  print the hash of the image's inputs
#   scripts/build-toolchain.sh --print-args  print the build arguments, one NAME=value per line
#   scripts/build-toolchain.sh --check-ref   fail unless deploy/toolchain.ref pins this hash
#
# Extra arguments to a build are passed to `docker build`.
set -euo pipefail
cd "$(dirname "$0")/.."

node_version=$(tr -d '[:space:]' <.node-version)
vcpkg_commit=$(sed -n 's/.*"builtin-baseline": *"\([0-9a-f]\{40\}\)".*/\1/p' vcpkg.json)
pnpm_version=$(sed -n 's/.*"packageManager": *"pnpm@\([^"+]*\).*/\1/p' web/package.json)
for value in "$node_version" "$vcpkg_commit" "$pnpm_version"; do
  if [[ -z "$value" ]]; then
    echo "build-toolchain: could not read the Node version, vcpkg baseline or pnpm version" >&2
    exit 1
  fi
done

print_args() {
  printf 'NODE_VERSION=%s\nVCPKG_COMMIT=%s\nPNPM_VERSION=%s\n' \
    "$node_version" "$vcpkg_commit" "$pnpm_version"
}

print_hash() {
  {
    print_args
    cat deploy/toolchain.Dockerfile vcpkg.json vcpkg-configuration.json
    git ls-files -z deploy/vcpkg-ports | sort -z | xargs -0 cat
  } | sha256sum | cut -c1-16
}

case "${1:-}" in
  --print-hash)
    print_hash
    ;;
  --print-args)
    print_args
    ;;
  --check-ref)
    ref=$(tr -d '[:space:]' <deploy/toolchain.ref)
    if [[ "$ref" != *":$(print_hash)@sha256:"* ]]; then
      echo "deploy/toolchain.ref ($ref) does not pin the toolchain for the current inputs" >&2
      echo "(hash $(print_hash)); the toolchain workflow commits the new pin to the pull request" >&2
      exit 1
    fi
    ;;
  *)
    build_args=()
    while IFS= read -r arg; do
      build_args+=(--build-arg "$arg")
    done < <(print_args)
    docker build -f deploy/toolchain.Dockerfile "${build_args[@]}" \
      -t "dse-toolchain:$(print_hash)" "$@" .
    ;;
esac

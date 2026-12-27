#!/usr/bin/env bash
# Builds the toolchain image (§ Deployment) from deploy/toolchain.Dockerfile.
#
#   deploy/toolchain.sh               build and tag dse-toolchain:<hash> locally
#   deploy/toolchain.sh --print-hash  print the hash of the image's inputs
#   deploy/toolchain.sh --print-args  print the build arguments, one NAME=value per line
#   deploy/toolchain.sh --pin         write the pin of deploy/toolchain.ref into the Dockerfiles
#   deploy/toolchain.sh --check       fail unless deploy/toolchain.ref pins the current inputs' hash,
#                                     and every Dockerfile the image deploy/toolchain.ref names
#
# Extra arguments to a build are passed to `docker build`.
set -euo pipefail
cd "$(dirname "$0")/.."

dockerfiles=(fix-gateway/Dockerfile matching-engine/Dockerfile data-service/Dockerfile)
node_version=$(tr -d '[:space:]' <.node-version)
vcpkg_commit=$(sed -n 's/.*"builtin-baseline": *"\([0-9a-f]\{40\}\)".*/\1/p' vcpkg.json)
pnpm_version=$(sed -n 's/.*"packageManager": *"pnpm@\([^"+]*\).*/\1/p' web/package.json)
for value in "$node_version" "$vcpkg_commit" "$pnpm_version"; do
  if [[ -z "$value" ]]; then
    echo "toolchain: could not read the Node version, vcpkg baseline or pnpm version" >&2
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
  --pin)
    # A Dockerfile cannot read a file for its FROM, so each carries the pin as the default of its
    # TOOLCHAIN argument.
    ref=$(tr -d '[:space:]' <deploy/toolchain.ref)
    for dockerfile in "${dockerfiles[@]}"; do
      sed -i.bak "s|^ARG TOOLCHAIN=.*|ARG TOOLCHAIN=$ref|" "$dockerfile"
      rm -f "$dockerfile.bak"
    done
    ;;
  --check)
    ref=$(tr -d '[:space:]' <deploy/toolchain.ref)
    if [[ "$ref" != *":$(print_hash)@sha256:"* ]]; then
      echo "deploy/toolchain.ref ($ref) does not pin the toolchain for the current inputs" >&2
      echo "(hash $(print_hash)); the toolchain workflow commits the new pin to the pull request" >&2
      exit 1
    fi
    for dockerfile in "${dockerfiles[@]}"; do
      if ! grep -qxF "ARG TOOLCHAIN=$ref" "$dockerfile"; then
        echo "$dockerfile does not build in the toolchain of deploy/toolchain.ref ($ref); run deploy/toolchain.sh --pin" >&2
        exit 1
      fi
    done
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

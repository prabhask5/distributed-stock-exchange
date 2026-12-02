#!/usr/bin/env bash
# The components' Dockerfiles build in the toolchain image that deploy/toolchain.ref pins. A
# Dockerfile cannot read a file for its FROM, so each carries the pin as the default of its
# TOOLCHAIN argument, and this keeps them the same.
#
#   scripts/pin-images.sh           write the pin of deploy/toolchain.ref into the Dockerfiles
#   scripts/pin-images.sh --check   fail if a Dockerfile has another
set -euo pipefail
cd "$(dirname "$0")/.."

ref=$(tr -d '[:space:]' <deploy/toolchain.ref)
dockerfiles=(fix-gateway/Dockerfile matching-engine/Dockerfile data-service/Dockerfile)
status=0
for dockerfile in "${dockerfiles[@]}"; do
  if [[ "${1:-}" == --check ]]; then
    if ! grep -qxF "ARG TOOLCHAIN=$ref" "$dockerfile"; then
      echo "$dockerfile does not build in the toolchain of deploy/toolchain.ref ($ref);" \
        "run scripts/pin-images.sh" >&2
      status=1
    fi
  else
    sed -i.bak "s|^ARG TOOLCHAIN=.*|ARG TOOLCHAIN=$ref|" "$dockerfile"
    rm -f "$dockerfile.bak"
  fi
done
exit "$status"

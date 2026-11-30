#!/usr/bin/env bash
# Regenerates every committed file that is generated from the code.
#
#   scripts/gen.sh           write the files
#   scripts/gen.sh --check   fail if a committed file differs from what would be written
#
# Run it inside the toolchain image (scripts/ci.sh does); it builds what it needs
# with the dev preset.
set -euo pipefail
cd "$(dirname "$0")/.."

check=0
[[ "${1:-}" == "--check" ]] && check=1

cmake --preset dev >/dev/null
cmake --build --preset dev --target dse-data-service >/dev/null

status=0
emit() {
  local path=$1 generated
  generated=$(mktemp)
  cat >"$generated"
  if ((check == 1)); then
    if ! diff -u "$path" "$generated"; then
      echo "check-generated: $path is out of date; run scripts/gen.sh" >&2
      status=1
    fi
  else
    cp "$generated" "$path"
  fi
  rm -f "$generated"
}

# docs/configuration.md, from the option table in common/src/config.cpp.
build/dev/data-service/dse-data-service config-doc | emit docs/configuration.md

exit "$status"

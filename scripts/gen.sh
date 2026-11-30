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
status=0
[[ "${1:-}" == "--check" ]] && check=1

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

# idl/generated/, from idl/*.idl with the toolchain's fastddsgen (spec 03).
generate_idl() {
  local output
  output=$(mktemp -d)
  mkdir -p "$output/dse/wire"
  if ! (cd idl && fastddsgen -cs -ppPath "$PWD/../scripts/idl-preprocess.sh" -I . \
    -d "$output/dse/wire" -replace ./*.idl) >"$output/log" 2>&1 ||
    grep -q 'error' "$output/log"; then
    cat "$output/log" >&2
    echo "gen: fastddsgen failed" >&2
    exit 1
  fi
  rm "$output/log"
  if ((check == 1)); then
    if ! diff -r -q idl/generated "$output"; then
      echo "check-generated: idl/generated is out of date; run scripts/gen.sh" >&2
      status=1
    fi
  else
    rm -rf idl/generated
    cp -r "$output" idl/generated
    chmod -R u+rwX,go+rX idl/generated
  fi
  rm -rf "$output"
}

# Every wire type is @appendable (spec 03): the annotation is on the line above
# each struct and union.
unannotated=$(awk 'FNR == 1 { previous = "" }
  /^(struct|union) / && previous !~ /^@appendable$/ { print FILENAME ":" FNR ": " $0 }
  { previous = $0 }' idl/*.idl)
if [[ -n "$unannotated" ]]; then
  echo "$unannotated" >&2
  echo "gen: every struct and union in idl/ is annotated @appendable" >&2
  exit 1
fi

generate_idl

# docs/configuration.md, from the option table in common/src/config.cpp.
cmake --preset dev >/dev/null
cmake --build --preset dev --target dse-data-service >/dev/null
build/dev/data-service/dse-data-service config-doc | emit docs/configuration.md

exit "$status"

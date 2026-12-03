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
    chmod 644 "$path"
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

# The web API's contract (spec 08): the JSON Schema of the structs in
# fix-gateway/include/dse/gateway/api/messages.hpp, and from it the TypeScript types and the
# tables of docs/websocket-api.md; the examples of tests/contract/ws-examples.json as
# TypeScript the compiler holds to those types.
cmake --build --preset dev --target dse-fix-gateway >/dev/null
api_schema=$(mktemp)
build/dev/fix-gateway/dse-fix-gateway api-schema >"$api_schema"
scripts/gen-api.py schema "$api_schema" | emit web/packages/api/schema.json
scripts/gen-api.py types "$api_schema" | emit web/packages/api/src/messages.ts
scripts/gen-api.py examples tests/contract/ws-examples.json | emit web/packages/api/src/examples.ts
scripts/gen-api.py docs "$api_schema" tests/contract/ws-examples.json | emit docs/websocket-api.md
scripts/gen-api.py http-types "$api_schema" | emit web/packages/api/src/http.ts
scripts/gen-api.py http-examples tests/contract/http-examples.json |
  emit web/packages/api/src/http-examples.ts
scripts/gen-api.py http-docs "$api_schema" tests/contract/http-examples.json | emit docs/http-api.md
rm -f "$api_schema"

exit "$status"

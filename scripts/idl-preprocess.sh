#!/usr/bin/env bash
# The C preprocessor fastddsgen runs on each IDL file, given as its -ppPath by
# scripts/gen.sh. fastddsgen calls it the way GNU cpp is called, with the
# output file as the last argument; clang wants that as -o.
set -euo pipefail
arguments=("$@")
output=${arguments[-1]}
unset 'arguments[-1]'
exec clang -E -x c "${arguments[@]}" -o "$output"

#!/usr/bin/env bash
# Fails when a test, fake, fixture, benchmark or fuzz target lives outside
# tests/ (spec 14).
#
#   scripts/check-tests-location.sh [repository]
set -uo pipefail
cd "${1:-$(dirname "$0")/..}" || exit 2

failures=0
fail() {
  printf 'tests-location: %s: %s\n' "$1" "$2"
  failures=$((failures + 1))
}

outside=(':!tests/' ':!reference/' ':!scripts/check-tests-location.sh')

while IFS= read -r path; do
  name=${path##*/}
  case "$name" in
    *_test.cpp | *_test.hpp | *_fuzz.cpp | *_bench.cpp | *.test.ts | *.test.tsx | *.spec.ts | \
      *.spec.tsx | test_*.py | *_test.py | conftest.py | *-test.sh)
      fail "$path" "test files live under tests/"
      ;;
  esac
  case "/$path" in
    */test/* | */tests/* | */__tests__/* | */fixtures/* | */fakes/*)
      fail "$path" "test directories live under the top-level tests/"
      ;;
  esac
done < <(git ls-files -- "${outside[@]}")

while IFS= read -r match; do
  [[ -n "$match" ]] && fail "$(cut -d: -f1,2 <<<"$match")" "test code lives under tests/"
done < <(git grep -nIE \
  -e '#include [<"](gtest|gmock|rapidcheck|benchmark)[/.]' \
  -e 'LLVMFuzzerTestOneInput' \
  -e "from ['\"](vitest|@playwright/test)['\"]" \
  -e '^(import|from) pytest' \
  -- "${outside[@]}" ':!*.config.ts' 2>/dev/null)

if ((failures > 0)); then
  printf 'check-tests-location: %d problem(s)\n' "$failures" >&2
  exit 1
fi

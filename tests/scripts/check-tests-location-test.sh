#!/usr/bin/env bash
# Runs scripts/check-tests-location.sh against a fixture repository.
set -uo pipefail

script="$(cd "$(dirname "$0")/../.." && pwd)/scripts/check-tests-location.sh"
workspace=$(mktemp -d)
trap 'rm -rf "$workspace"' EXIT
failures=0

make_fixture() {
  rm -rf "$workspace/repo"
  mkdir -p "$workspace/repo/common/src" "$workspace/repo/tests/unit" "$workspace/repo/web/app/src"
  cd "$workspace/repo" || exit 2
  git init -q .
  echo 'int add(int a, int b) { return a + b; }' >common/src/add.cpp
  echo '#include <gtest/gtest.h>' >tests/unit/add_test.cpp
  echo "import { defineConfig } from 'vitest/config'" >web/app/vitest.config.ts
}

expect() {
  local name=$1 want=$2 expected=${3:-} output status=pass
  git add -A
  output=$("$script" "$workspace/repo" 2>&1) || status=fail
  if [[ "$status" != "$want" ]] || { [[ -n "$expected" ]] && ! grep -qF -- "$expected" <<<"$output"; }; then
    echo "FAIL: $name: wanted $want ($expected), got $status:"
    echo "$output"
    failures=$((failures + 1))
  fi
}

make_fixture
expect "clean fixture" pass

make_fixture
echo 'int main() {}' >common/src/add_test.cpp
expect "test file beside the code" fail "tests-location: common/src/add_test.cpp"

make_fixture
mkdir -p matching-engine/tests
echo 'int main() {}' >matching-engine/tests/book.cpp
expect "test directory inside a component" fail "tests-location: matching-engine/tests/book.cpp"

make_fixture
echo '#include <gtest/gtest.h>' >common/src/checks.cpp
expect "test framework used outside tests" fail "tests-location: common/src/checks.cpp:1"

make_fixture
echo "import { it } from 'vitest'" >web/app/src/app.ts
expect "vitest used outside tests" fail "tests-location: web/app/src/app.ts:1"

make_fixture
echo "it('works', () => {})" >web/app/src/app.test.ts
expect "TypeScript test beside the code" fail "tests-location: web/app/src/app.test.ts"

make_fixture
mkdir -p reference/original/test
echo '#include <gtest/gtest.h>' >reference/original/test/old_test.cpp
expect "reference is not examined" pass

if ((failures > 0)); then
  echo "check-tests-location-test: $failures failure(s)"
  exit 1
fi
echo "check-tests-location-test: all cases passed"

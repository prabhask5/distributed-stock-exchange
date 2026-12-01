#!/usr/bin/env bash
# Runs scripts/check-hygiene.sh against a fixture repository: the clean
# fixture passes in both modes, and each rule fails when broken once.
set -uo pipefail

script="$(cd "$(dirname "$0")/../.." && pwd)/scripts/check-hygiene.sh"
workspace=$(mktemp -d)
trap 'rm -rf "$workspace"' EXIT
failures=0

# A repository in the end state of spec 16, small but complete.
make_fixture() {
  rm -rf "$workspace/repo"
  mkdir -p "$workspace/repo"
  cd "$workspace/repo" || exit 2
  git init -q .
  mkdir -p .github/workflows common/src idl fix-gateway matching-engine data-service web deploy \
    docs/spec scripts tests/unit
  for file in README.md CLAUDE.md ARCHITECTURE.md LICENSE SECURITY.md CHANGELOG.md CMakeLists.txt \
    CMakePresets.json vcpkg.json budgets.toml .clang-format .clang-tidy idl/a.idl web/a.json \
    deploy/a.yml scripts/a.sh docs/market-rules.md docs/fix-api.md \
    docs/websocket-api.md docs/configuration.md docs/deploy-dokploy.md docs/deploy-docker.md \
    docs/performance.md docs/security.md docs/development.md fix-gateway/README.md \
    matching-engine/README.md data-service/README.md; do
    echo "fixture" >"$file"
  done
  echo "Write to owner@example.com." >SECURITY.md
  echo "- [x] Done. Test: Config.Defaults" >docs/spec/01-product.md
  printf 'int add(int a, int b) {\n  // Adds.\n  return a + b;\n}\n' >common/src/add.cpp
  printf 'TEST(Add, Works) {}\nTEST(Add, Ipv6) { GTEST_SKIP() << "reason: no IPv6 here"; }\n' \
    >tests/unit/add_test.cpp
  printf 'jobs:\n  a:\n    steps:\n      - uses: actions/checkout@%s # v1\n      - uses: ./.github/actions/local\n' \
    "0123456789abcdef0123456789abcdef01234567" >.github/workflows/ci.yml
  git add -A
}

run_check() {
  git add -A
  "$script" "$@" "$workspace/repo" 2>&1
}

expect_pass() {
  local name=$1 output
  shift
  if ! output=$(run_check "$@"); then
    echo "FAIL: $name: expected a pass, got:"
    echo "$output"
    failures=$((failures + 1))
  fi
}

# expect_fail <name> <expected text> [check arguments…]
expect_fail() {
  local name=$1 expected=$2 output
  shift 2
  if output=$(run_check "$@"); then
    echo "FAIL: $name: expected a failure, the check passed"
    failures=$((failures + 1))
  elif ! grep -qF -- "$expected" <<<"$output"; then
    echo "FAIL: $name: expected '$expected' in:"
    echo "$output"
    failures=$((failures + 1))
  elif (($(grep -c ': ' <<<"$output") != 2)); then
    echo "FAIL: $name: expected exactly one violation, got:"
    echo "$output"
    failures=$((failures + 1))
  fi
}

make_fixture
expect_pass "clean fixture"
expect_pass "clean fixture, release" --release

# --- rules of every commit ---------------------------------------------------
make_fixture
echo "notes" >notes.md
expect_fail "unexpected top-level path" "top-level: notes.md"

make_fixture
echo "x" >common/.DS_Store
expect_fail "stray file" "stray-file: common/.DS_Store"

make_fixture
echo "x" >common/src/add.cpp.orig
expect_fail "merge leftover" "stray-file: common/src/add.cpp.orig"

make_fixture
head -c 600000 /dev/zero | tr '\0' 'a' >docs/big.md
expect_fail "large file" "large-file: docs/big.md"

make_fixture
echo "x" >deploy/exchange.db
expect_fail "database" "binary: deploy/exchange.db"

make_fixture
printf '\x7fELF\x00\x01\x02\x00' >scripts/tool
expect_fail "binary content" "binary: scripts/tool"

make_fixture
mkdir -p tests/fuzz/corpus/http tests/e2e
printf '\x00\x01\x02' >tests/fuzz/corpus/http/seed
printf '\x89PNG\x0d\x0a\x1a\x0a\x00' >tests/e2e/trade.png
expect_pass "fuzz corpora and images may be binary"

make_fixture
echo 'void f() { std::cout << 1; }' >common/src/debug.cpp
expect_fail "debug output, C++" "debug-output: common/src/debug.cpp:1"

make_fixture
echo 'void f() { printf("%d", 1); }' >common/src/debug.cpp
expect_fail "debug output, printf" "debug-output: common/src/debug.cpp:1"

make_fixture
echo 'console.log(1)' >web/a.ts
expect_fail "debug output, TypeScript" "debug-output: web/a.ts:1"

make_fixture
echo 'void f() { fwrite("a", 1, 1, stdout); }' >common/src/service.cpp
expect_pass "the command-output file may write to standard streams"

make_fixture
echo 'int x = 0;  // TODO: remove' >common/src/todo.cpp
expect_fail "to-do marker" "todo-marker: common/src/todo.cpp:1"

make_fixture
echo '# FIXME later' >scripts/a.sh
expect_fail "fix-me marker" "todo-marker: scripts/a.sh:1"

make_fixture
echo 'int x = 0;  // TODO(M3): auctions' >common/src/todo.cpp
expect_pass "a to-do naming its milestone is allowed before release"

make_fixture
printf 'int f() {\n  // return old_value();\n  return 1;\n}\n' >common/src/old.cpp
expect_fail "commented-out code" "commented-out-code: common/src/old.cpp:2"

make_fixture
echo 'TEST(Add, DISABLED_Overflow) {}' >tests/unit/skip_test.cpp
expect_fail "disabled test" "skipped-test: tests/unit/skip_test.cpp:1"

make_fixture
echo "it.skip('renders', () => {})" >tests/unit/a.test.ts
expect_fail "skipped test, TypeScript" "skipped-test: tests/unit/a.test.ts:1"

make_fixture
echo "test.only('renders', () => {})" >tests/unit/a.test.ts
expect_fail "focused test" "skipped-test: tests/unit/a.test.ts:1"

make_fixture
printf 'jobs:\n  a:\n    steps:\n      - uses: actions/checkout@v4\n' >.github/workflows/b.yml
expect_fail "action pinned by tag" "unpinned-action: .github/workflows/b.yml:4"

# The shared CI pipeline is followed at main by design, and its hook lives in .githooks.
make_fixture
printf 'jobs:\n  ci:\n    uses: prabhask5/standards/.github/workflows/pipeline.yml@main\n' >.github/workflows/c.yml
mkdir -p .githooks && echo "#!/usr/bin/env bash" >.githooks/pre-push
expect_pass "the shared pipeline at main, and the hook"

make_fixture
printf 'jobs:\n  ci:\n    uses: someone/else/.github/workflows/x.yml@main\n' >.github/workflows/c.yml
expect_fail "another reusable workflow at main" "unpinned-action: .github/workflows/c.yml:3"

make_fixture
echo "Contact someone@corp.test for access." >docs/security.md
expect_fail "personal address" "personal-data: docs/security.md:1"

make_fixture
echo "cd /Users/somebody/code" >docs/development.md
expect_fail "home directory path" "personal-data: docs/development.md:1"

make_fixture
mkdir -p reference/original .claude
echo 'void f() { std::cout << 1; } // TODO' >reference/original/old.cpp
echo "x" >.claude/command.md
expect_pass "reference and agent files are allowed before release"

# --- rules of the release commit ---------------------------------------------
make_fixture
mkdir -p reference
echo "x" >reference/README.md
expect_fail "reference at release" "top-level: reference" --release

make_fixture
mkdir -p .claude
echo "x" >.claude/command.md
expect_fail "agent files at release" "top-level: .claude" --release

make_fixture
echo "x" >docs/agent-workflow.md
expect_fail "workflow document at release" "release: docs/agent-workflow.md" --release

make_fixture
echo 'int x = 0;  // TODO(M3): auctions' >common/src/todo.cpp
expect_fail "any to-do at release" "todo-marker: common/src/todo.cpp:1" --release

make_fixture
echo "- [ ] Not done." >>docs/spec/01-product.md
expect_fail "unticked acceptance box at release" "release: docs/spec/01-product.md:2" --release

make_fixture
echo "Built in milestone 4." >ARCHITECTURE.md
expect_fail "milestone wording at release" "release: ARCHITECTURE.md:1" --release

make_fixture
git rm -q -f docs/performance.md
expect_fail "missing document at release" "release: docs/performance.md" --release

make_fixture
git rm -q -f budgets.toml
expect_fail "missing top-level file at release" "release: budgets.toml" --release

if ((failures > 0)); then
  echo "check-hygiene-test: $failures failure(s)"
  exit 1
fi
echo "check-hygiene-test: all cases passed"

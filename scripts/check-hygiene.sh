#!/usr/bin/env bash
# Fails when the tracked files of a repository break a hygiene rule (spec 16).
#
#   scripts/check-hygiene.sh [--release] [repository]
#
# Every violation is printed as `<rule>: <path>[:<line>]: <detail>`. With
# --release the rules of the release commit apply as well: nothing left of how
# the project was built, every document in place, every acceptance box ticked.
set -uo pipefail

release=0
if [[ "${1:-}" == "--release" ]]; then
  release=1
  shift
fi
cd "${1:-$(dirname "$0")/..}" || exit 2

failures=0
fail() {
  printf '%s\n' "$1"
  failures=$((failures + 1))
}

# Paths whose content is not examined: the pre-overhaul code kept for porting,
# what fastddsgen generates,
# this script and its test (they spell out what is forbidden), and lock files.
content_exclusions=(
  ':!reference/'
  ':!idl/generated/'
  ':!scripts/check-hygiene.sh'
  ':!tests/scripts/check-hygiene-test.sh'
  ':!web/pnpm-lock.yaml'
)

# Prints `path:line:text` for tracked text files matching an extended regex.
search() {
  local pattern=$1
  shift
  git grep -nIE -e "$pattern" -- "$@" "${content_exclusions[@]}" 2>/dev/null
}

report() {
  local rule=$1 detail=$2 match
  while IFS= read -r match; do
    [[ -n "$match" ]] && fail "$rule: $(cut -d: -f1,2 <<<"$match"): $detail"
  done
}

mapfile -t tracked < <(git ls-files)

# --- unexpected top-level paths -------------------------------------------
allowed_top_level=(
  README.md CLAUDE.md ARCHITECTURE.md LICENSE SECURITY.md CHANGELOG.md CMakeLists.txt CMakePresets.json
  vcpkg.json vcpkg-configuration.json budgets.toml common idl fix-gateway matching-engine data-service web deploy docs
  scripts tests .github .clang-format .clang-tidy .cmake-format.yaml .dockerignore .editorconfig
  .gitattributes .gitignore .node-version .githooks
)
if ((release == 0)); then
  allowed_top_level+=(reference .claude)
fi
while IFS= read -r entry; do
  if [[ ! " ${allowed_top_level[*]} " == *" $entry "* ]]; then
    fail "top-level: $entry: not one of the paths spec 16 allows at the top level"
  fi
done < <(printf '%s\n' "${tracked[@]}" | cut -d/ -f1 | sort -u)

# --- stray, large and binary files -----------------------------------------
max_bytes=$((512 * 1024))
mapfile -t text_files < <(git grep -Il -e '' 2>/dev/null)
declare -A is_text=()
for path in "${text_files[@]}"; do
  is_text[$path]=1
done
for path in "${tracked[@]}"; do
  [[ -f "$path" ]] || continue
  name=${path##*/}
  case "$name" in
    .DS_Store | Thumbs.db | *.orig | *.rej | *.swp | *.swo | *~ | *.bak | *.tmp | *.log | *.pyc)
      fail "stray-file: $path: editor, merge or run leftovers are not committed"
      ;;
  esac
  case "$path" in
    */node_modules/* | node_modules/* | */__pycache__/* | build/*)
      fail "stray-file: $path: generated directories are not committed"
      ;;
  esac
  case "$name" in
    *.db | *.sqlite | *.sqlite3 | *.o | *.a | *.so | *.dylib | *.dll | *.exe | *.bin | *.class | *.jar)
      fail "binary: $path: binaries and databases are not committed"
      continue
      ;;
  esac
  [[ "$path" == reference/* ]] && continue
  size=$(wc -c <"$path")
  if ((size > max_bytes)) && [[ "$path" != web/pnpm-lock.yaml ]]; then
    fail "large-file: $path: $size bytes is over the limit of $max_bytes"
  fi
  if ((size > 0)) && [[ -z "${is_text[$path]:-}" ]]; then
    case "$path" in
      *.png | *.ico | *.woff2 | tests/fuzz/corpus/*) ;;
      *) fail "binary: $path: binaries and databases are not committed" ;;
    esac
  fi
done

# --- debug output -----------------------------------------------------------
# common/src/service.cpp is the one place in the services that writes command
# output and configuration errors to the standard streams; the test probe and
# the benchmarks are commands whose output scripts read.
report debug-output "writes to a standard stream; log through dse::log instead" < <(
  search 'std::(cout|cerr|clog|print|println)\b|\b(printf|fprintf|puts|fputs|perror)[[:space:]]*\(|\bstd(out|err)\b' \
    '*.cpp' '*.hpp' ':!common/src/service.cpp' ':!tests/probe/' ':!tests/bench/'
)
report debug-output "console output or a debugger statement" < <(
  search 'console\.(log|debug|trace)\b|\bdebugger\b' '*.ts' '*.tsx' '*.js' '*.mjs'
)

# --- to-do markers ----------------------------------------------------------
# Allowed until the release only as TODO(M<n>), naming the milestone that removes it.
marker='\b(TODO|FIXME|XXX|HACK)\b'
while IFS= read -r match; do
  [[ -z "$match" ]] && continue
  text=$(cut -d: -f3- <<<"$match")
  if ((release == 0)); then
    text=$(sed -E 's/TODO\(M[0-9]+\)//g' <<<"$text")
  fi
  if grep -qE "$marker" <<<"$text"; then
    fail "todo-marker: $(cut -d: -f1,2 <<<"$match"): to-do markers are written TODO(M<n>) and are gone at release"
  fi
done < <(search "$marker" ':!docs/milestones.md')

# --- commented-out code -----------------------------------------------------
report commented-out-code "looks like commented-out code" < <(
  search '^[[:space:]]*//[^/!].*[;{}][[:space:]]*$' '*.cpp' '*.hpp' '*.ts' '*.tsx'
)

# --- skipped tests ----------------------------------------------------------
report skipped-test "a skipped or focused test needs 'reason: …' on the same line" < <(
  search 'DISABLED_|GTEST_SKIP|\b(it|test|describe)\.(skip|only|todo|fixme)\b|\bx(it|describe)\(|pytest\.mark\.(skip|xfail)|pytest\.skip' \
    '*.cpp' '*.hpp' '*.ts' '*.tsx' '*.py' | grep -v 'reason:'
)

# --- Actions pinned by commit -----------------------------------------------
while IFS= read -r match; do
  [[ -z "$match" ]] && continue
  action=$(sed -E 's/.*uses:[[:space:]]*//; s/[[:space:]]+#.*$//; s/^["'\'']//; s/["'\'']$//' <<<"$match")
  # The shared CI pipeline (prabhask5/standards) is followed at main by design.
  [[ "$action" == prabhask5/standards/.github/workflows/pipeline.yml@main ]] && continue
  if [[ ! "$action" =~ ^\./ && ! "$action" =~ @[0-9a-f]{40}$ && ! "$action" =~ @sha256:[0-9a-f]{64}$ ]]; then
    fail "unpinned-action: $(cut -d: -f1,2 <<<"$match"): '$action' is not pinned by commit"
  fi
done < <(search '^[[:space:]]*(-[[:space:]]+)?uses:' '.github/')

# --- personal data and host-specific detail ---------------------------------
report personal-data "an address that is not at example.com" < <(
  search '[A-Za-z0-9._%+-]@[A-Za-z0-9-]+(\.[A-Za-z0-9-]+)*\.[A-Za-z]{2,}' |
    grep -vE '@([A-Za-z0-9-]+\.)*example\.(com|org|net)\b|git@github\.com|noreply'
)
report personal-data "a path inside somebody's home directory" < <(
  search '(/Users|/home)/[A-Za-z0-9._-]+/' | grep -vE '/home/(dse|runner)/'
)

# --- release only -----------------------------------------------------------
if ((release == 1)); then
  for path in docs/milestones.md docs/agent-workflow.md; do
    [[ -e "$path" ]] && fail "release: $path: removed at release"
  done
  required=(
    README.md CLAUDE.md ARCHITECTURE.md LICENSE SECURITY.md CHANGELOG.md CMakeLists.txt CMakePresets.json
    vcpkg.json budgets.toml .clang-format .clang-tidy .github common idl fix-gateway
    matching-engine data-service web deploy docs scripts tests
    docs/market-rules.md docs/fix-api.md docs/websocket-api.md
    docs/configuration.md docs/deploy-dokploy.md docs/deploy-docker.md docs/performance.md
    docs/security.md docs/development.md
    fix-gateway/README.md matching-engine/README.md data-service/README.md
  )
  for path in "${required[@]}"; do
    [[ -e "$path" ]] || fail "release: $path: missing from the end state of spec 16"
  done
  report release "an acceptance box is not ticked" < <(
    search '^[[:space:]]*[-*][[:space:]]+\[ \]' 'docs/spec/'
  )
  report release "milestone wording is gone at release" < <(
    search '[Mm]ilestone' ':!CHANGELOG.md'
  )
fi

if ((failures > 0)); then
  printf 'check-hygiene: %d problem(s)\n' "$failures" >&2
  exit 1
fi

#!/usr/bin/env bash
# Runs scripts/check-links.py against a fixture repository.
set -uo pipefail

script="$(cd "$(dirname "$0")/../.." && pwd)/scripts/check-links.py"
workspace=$(mktemp -d)
trap 'rm -rf "$workspace"' EXIT
failures=0

make_fixture() {
  rm -rf "$workspace/repo"
  mkdir -p "$workspace/repo/docs/spec"
  cd "$workspace/repo" || exit 2
  git init -q .
  cat >README.md <<'EOF'
# Exchange

See the [guide](docs/guide.md), its [set-up section](docs/guide.md#set-up--run),
the [spec](docs/spec/), [this section](#exchange) and
[another site](https://exchange.example.com/missing).

```
[not a link](nowhere.md)
```

Inline `[not a link](nowhere.md)` either.
EOF
  cat >docs/guide.md <<'EOF'
# Guide

## Set up & run

Back to the [top](../README.md) or [absolute](/README.md#exchange).

## Set up & run

The [second heading](#set-up--run-1) of the same name.
EOF
  echo "# Spec" >docs/spec/README.md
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
echo "See [the plan](docs/plan.md)." >>README.md
expect "missing file" fail "broken-link: README.md:12: 'docs/plan.md' does not exist"

make_fixture
echo "See [tuning](docs/guide.md#tuning)." >>README.md
expect "missing heading" fail "broken-link: README.md:12: 'docs/guide.md#tuning' has no such heading"

make_fixture
echo "See [above](#nowhere)." >>docs/guide.md
expect "missing heading in the same file" fail "broken-link: docs/guide.md:10: '#nowhere' has no such heading"

make_fixture
echo "See [outside](../../etc/hosts)." >>README.md
expect "link out of the repository" fail "broken-link: README.md:12"

make_fixture
mkdir -p reference
echo "See [gone](gone.md)." >reference/README.md
expect "reference is not examined" pass

if ((failures > 0)); then
  echo "check-links-test: $failures failure(s)"
  exit 1
fi
echo "check-links-test: all cases passed"

#!/usr/bin/env bash
# One build's processes against another's on real Fast DDS (§ Messaging,
# compatibility): every topic written by build A is read by build B, and the
# other way round, through A's discovery server and then through B's.
#
#   tests/compat/run.sh [<build directory A> <build directory B>]
#
# A build directory is what a CMake preset wrote (build/dev). Without them it is this checkout's
# against the last release's, which is built here; before the first release there is nothing
# older, and this build runs against itself, which only shows that the harness works.
set -euo pipefail

if (($# == 0)); then
  git fetch --quiet --tags --depth 1 origin 2>/dev/null || true
  previous=$(git tag --list 'v[0-9]*' --sort=-version:refname | head -n 1)
  if [[ -z "$previous" ]]; then
    echo "compat: no release yet: this build against itself"
    set -- build/dev build/dev
  else
    echo "compat: this build against $previous"
    source=build/compat/$previous
    git worktree prune
    [[ -d "$source" ]] || git worktree add --detach "$source" "$previous" >/dev/null
    (cd "$source" && cmake --preset dev >/dev/null && cmake --build --preset dev)
    set -- build/dev "$source/build/dev"
  fi
fi

usage="usage: run.sh [<build directory A> <build directory B>]"
a=${1:?$usage}/tests/dse-dds-probe
b=${2:?$usage}/tests/dse-dds-probe
for probe in "$a" "$b"; do
  if [[ ! -x "$probe" ]]; then
    echo "compat: no probe at $probe" >&2
    exit 1
  fi
done

pids=()
logs=$(mktemp -d)
cleanup() {
  local status=$?
  ((${#pids[@]} == 0)) || kill "${pids[@]}" 2>/dev/null || true
  wait 2>/dev/null || true
  if ((status != 0)); then
    tail -n 20 "$logs"/* >&2 || true
  fi
  rm -rf "$logs"
  exit "$status"
}
trap cleanup EXIT

# $1 serves discovery and publishes; $2 subscribes. $3 names the direction.
exchange() {
  local writer=$1 reader=$2 name=$3 port topic
  local unwritten=()
  # A topic that is new in this version is not written by the one before.
  for topic in $(sed -n 's/^    \.name = "\(dse\..*\)",$/\1/p' common/include/dse/dds/topics.hpp); do
    grep -aqF "$topic" "$writer" || unwritten+=("$topic")
  done
  # A port of this run's own: a domain nothing else on the machine is in.
  port=$((20000 + RANDOM % 20000))
  export DSE_DISCOVERY=127.0.0.1:$port DSE_DISCOVERY_SERVER=127.0.0.1:$port
  "$writer" server >"$logs/$name.server" 2>&1 &
  pids+=($!)
  DSE_NODE_NAME=writer "$writer" publish >"$logs/$name.publish" 2>&1 &
  pids+=($!)
  if ! DSE_NODE_NAME=reader "$reader" subscribe 60 "${unwritten[@]}" >"$logs/$name.subscribe" 2>&1; then
    echo "compat: $name: the reader did not get every topic" >&2
    return 1
  fi
  kill "${pids[@]}"
  wait "${pids[@]}" 2>/dev/null || true
  pids=()
  echo "compat: $name: every topic read${unwritten[*]:+, but those it does not have: ${unwritten[*]}}"
}

exchange "$a" "$b" "A writes, B reads"
exchange "$b" "$a" "B writes, A reads"

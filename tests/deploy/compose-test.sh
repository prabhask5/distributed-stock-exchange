#!/usr/bin/env bash
# deploy/compose.yml as a self-hoster runs it (§ Deployment): the three containers come up healthy,
# find one another by service name, and a FIX logon is answered through the published port's
# gateway, each with a read-only root, no capabilities and no way to gain privileges (§ Security).
# Then they are stopped and everything of the run is removed.
#
#   tests/deploy/compose-test.sh <toolchain image>
#
# Uses the Docker daemon it is pointed at. Meant for the `deploy` suite on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=${1:?usage: compose-test.sh <toolchain image>}
project=dse-compose-$$
compose=(docker compose -p "$project" -f deploy/compose.yml)
export TOOLCHAIN=$toolchain

cleanup() {
  local status=$?
  if ((status != 0)); then
    "${compose[@]}" ps --all >&2 || true
    "${compose[@]}" logs --tail 60 >&2 || true
  fi
  "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
  exit "$status"
}
trap cleanup EXIT

if ! "${compose[@]}" up --build --detach --wait --wait-timeout 300 >/dev/null 2>&1; then
  echo "compose-test: the exchange did not come up" >&2
  exit 1
fi
gateway=$("${compose[@]}" ps -q fix-gateway)
for container in $("${compose[@]}" ps -q); do
  hardened=$(docker inspect "$container" \
    --format '{{.HostConfig.ReadonlyRootfs}} {{.HostConfig.CapDrop}} {{.HostConfig.SecurityOpt}}')
  [[ "$hardened" == "true [ALL] [no-new-privileges:true]" ]] ||
    { echo "compose-test: a container is not hardened: $hardened" >&2; exit 1; }
done
docker run --rm -i --network "container:$gateway" --entrypoint python3 "$toolchain" - \
  <tests/deploy/logon_probe.py

# Each keeps its state in its volume: the data service comes back with what it had, and the
# other two, which were not touched, go on with the one that took its place.
"${compose[@]}" restart data-service >/dev/null 2>&1
data=$("${compose[@]}" ps -q data-service)
for _ in $(seq 1 120); do
  [[ "$(docker inspect "$data" --format '{{.State.Health.Status}}')" == healthy ]] && break
  sleep 1
done
[[ "$("${compose[@]}" ps -q fix-gateway)" == "$gateway" ]] ||
  { echo "compose-test: the gateway was replaced by a restart of the data service" >&2; exit 1; }
# The gateway finds the new data service when the old one's lease has run out (5 s); until
# then a logon is answered `exchange busy`.
for attempt in $(seq 1 30); do
  if docker run --rm -i --network "container:$gateway" --entrypoint python3 "$toolchain" - \
    <tests/deploy/logon_probe.py 2>/dev/null; then
    break
  fi
  ((attempt < 30)) || { echo "compose-test: no logon through the restarted data service" >&2; exit 1; }
  sleep 1
done
starts=$("${compose[@]}" logs data-service 2>&1 | grep -c "database .*: 3 markets" || true)
[[ "$starts" == 2 ]] || { echo "compose-test: the data service did not start twice on one database" >&2; exit 1; }
echo "compose-test: deploy/compose.yml runs the exchange"

#!/usr/bin/env bash
# deploy/compose.topology.yml (spec 12): three gateways, three engines with a market each and one
# data service come up healthy and are one exchange, as each gateway tells it, and each gateway
# answers a FIX logon by way of the data service. That orders cross between gateways in every
# market is tests/fix/topology. Then everything of the run is removed.
#
#   tests/deploy/topology-test.sh <toolchain image>
#
# Uses the Docker daemon it is pointed at. Meant for the `deploy` suite on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=${1:?usage: topology-test.sh <toolchain image>}
project=dse-topology-$$
compose=(docker compose -p "$project" -f deploy/compose.topology.yml)
export TOOLCHAIN=$toolchain

cleanup() {
  local status=$?
  if ((status != 0)); then
    "${compose[@]}" ps --all >&2 || true
    "${compose[@]}" logs --tail 40 >&2 || true
  fi
  "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
  exit "$status"
}
trap cleanup EXIT

if ! "${compose[@]}" up --build --detach --wait --wait-timeout 300 >/dev/null 2>&1; then
  echo "topology-test: the exchange did not come up" >&2
  exit 1
fi
for gateway in gateway-a gateway-b gateway-c; do
  beside=(docker run --rm -i --network "container:$("${compose[@]}" ps -q "$gateway")"
    --entrypoint python3 "$toolchain" -)
  "${beside[@]}" "$gateway" <tests/deploy/topology_probe.py
  "${beside[@]}" <tests/deploy/logon_probe.py
done
echo "topology-test: deploy/compose.topology.yml runs the exchange"

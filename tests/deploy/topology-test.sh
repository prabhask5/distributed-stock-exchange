#!/usr/bin/env bash
# deploy/compose.topology.yml (spec 12): three gateways behind one address, three engines with a
# market each and one data service come up healthy and are one exchange, as each gateway tells it,
# and each gateway answers a FIX logon by way of the data service, as does the address of them all.
# Then people trade through that address, on whichever gateways it sends them to, while one
# gateway is killed, one is stopped and two are added (balanced_scenario.py). Everything of the
# run is removed after it.
#
#   tests/deploy/topology-test.sh <toolchain image>
#
# Uses the Docker daemon it is pointed at. Meant for the `deploy` suite on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=${1:?usage: topology-test.sh <toolchain image>}
project=dse-topology-$$
export TOOLCHAIN=$toolchain
client=$project-client
context=$(mktemp -d)
compose=(docker compose -p "$project" -f deploy/compose.topology.yml -f "$context/open-day.yml")

# The same companies, on markets that are open for as long as the test runs: the seed of the
# images has the compressed day, which is closed for twenty minutes of every four hours.
mkdir "$context/seed"
awk -v open="$(tests/fakes/open-day.sh)" '
  { print }
  /^\[\[market\]\]/ {
    print "closed_seconds = 1\npre_open_seconds = 1\ncontinuous_seconds = " open
    print "closing_call_seconds = 1\nclosing_cutoff_seconds = 0"
  }' deploy/seed/exchange.toml >"$context/seed/exchange.toml"
chmod -R a+rX "$context/seed"
cat >"$context/open-day.yml" <<YAML
services:
  data-service:
    environment:
      DSE_SEED_DIR: /etc/dse/seed
    volumes: ["$context/seed:/etc/dse/seed:ro"]
YAML

cleanup() {
  local status=$?
  if ((status != 0)); then
    "${compose[@]}" ps --all >&2 || true
    "${compose[@]}" logs --tail 40 >&2 || true
    docker logs --tail 40 "$client" >&2 || true
  fi
  docker rm -f "$client" >/dev/null 2>&1 || true
  docker image rm -f "$client" >/dev/null 2>&1 || true
  "${compose[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
  rm -rf "$context"
  exit "$status"
}
trap cleanup EXIT

if ! "${compose[@]}" up --build --detach --wait --wait-timeout 300 >/dev/null 2>&1; then
  echo "topology-test: the exchange did not come up" >&2
  exit 1
fi
mapfile -t gateways < <("${compose[@]}" ps -q gateway)
((${#gateways[@]} == 3)) || {
  echo "topology-test: ${#gateways[@]} gateways are up, not three" >&2
  exit 1
}
for at in 0 1 2; do
  # A container's name for itself, which is the node's: the first twelve digits of its id.
  others=()
  for gateway in "${gateways[@]}"; do
    [[ "$gateway" == "${gateways[at]}" ]] || others+=("${gateway:0:12}")
  done
  beside=(docker run --rm -i --network "container:${gateways[at]}" --entrypoint python3 "$toolchain" -)
  "${beside[@]}" "${gateways[at]:0:12}" "${others[@]}" <tests/deploy/topology_probe.py
  "${beside[@]}" <tests/deploy/logon_probe.py
done

network=${project}_default
docker run --rm -i --network "$network" --entrypoint python3 "$toolchain" - balancer \
  <tests/deploy/logon_probe.py

mkdir "$context/client"
cp tests/deploy/balanced_scenario.py tests/fix/wsclient.py "$context/client/"
printf 'FROM %s\nCOPY balanced_scenario.py wsclient.py /scenario/\n' "$toolchain" \
  >"$context/client/Dockerfile"
docker build -q -t "$client" "$context/client" >/dev/null
docker run -d --name "$client" --network "$network" --entrypoint python3 "$client" \
  /scenario/balanced_scenario.py balancer >/dev/null
for _ in $(seq 1 120); do
  [[ "$(docker logs "$client" 2>&1)" == *trading* ]] && break
  sleep 1
done
[[ "$(docker logs "$client" 2>&1)" == *trading* ]] || {
  echo "topology-test: nobody traded through the balancer" >&2
  exit 1
}
sleep 10
echo "topology-test: a gateway is killed"
docker kill "${gateways[0]}" >/dev/null
sleep 30
echo "topology-test: another is stopped"
docker stop "${gateways[1]}" >/dev/null
sleep 10
echo "topology-test: and five are asked for"
"${compose[@]}" up --detach --no-build --scale gateway=5 --wait --wait-timeout 120 >/dev/null 2>&1
sleep 20
docker exec "$client" touch /tmp/enough
status=$(docker wait "$client")
docker logs "$client"
((status == 0)) || exit 1
echo "topology-test: deploy/compose.topology.yml runs the exchange"

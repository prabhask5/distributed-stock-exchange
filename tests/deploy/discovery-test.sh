#!/usr/bin/env bash
# Discovery on real Docker networks, where multicast does not exist (§ Messaging):
# participants find each other through a Discovery Server on a bridge network
# and on a Swarm overlay network, and find it again after its container is
# replaced by one with another address.
#
#   tests/deploy/discovery-test.sh <dse-dds-probe binary> [bridge] [overlay-vip] [overlay-dnsrr]
#
# Uses the Docker daemon it is pointed at: creates networks, containers and,
# for the overlay scenarios, a single-node swarm (left again if this script
# made it). Meant for the `deploy` suite on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

probe=${1:?usage: discovery-test.sh <dse-dds-probe binary> [scenario…]}
shift
scenarios=("$@")
((${#scenarios[@]} > 0)) || scenarios=(bridge overlay-vip overlay-dnsrr)

prefix=dse-discovery-$$
image=$prefix-probe
network=$prefix-net
port=11811
made_swarm=0
# How long a subscriber may take to hear every topic. A publisher notices a
# dead discovery server after its 5 s lease, then resolves its name again.
patience=90

log() {
  printf '\n--> %s\n' "$*"
}

# Removes this run's services, containers and network.
remove_all() {
  if [[ "$(docker info --format '{{.Swarm.LocalNodeState}}')" == active ]]; then
    docker service ls -q --filter "name=$prefix" | xargs -r docker service rm >/dev/null
  fi
  docker ps -aq --filter "name=$prefix" | xargs -r docker rm -f >/dev/null
  # A service's containers go a moment after the service; the network needs them gone.
  for _ in $(seq 1 30); do
    docker network rm "$network" >/dev/null 2>&1 || true
    docker network inspect "$network" >/dev/null 2>&1 || return 0
    sleep 1
  done
  echo "discovery-test: could not remove network $network" >&2
  return 1
}

cleanup() {
  local status=$?
  if ((status != 0)); then
    for container in $(docker ps -aq --filter "name=$prefix"); do
      echo "--- $(docker inspect --format '{{.Name}}' "$container")"
      docker logs --tail 40 "$container" 2>&1 || true
    done
  fi
  remove_all || true
  if ((made_swarm == 1)); then
    docker swarm leave --force >/dev/null 2>&1 || true
  fi
  docker image rm -f "$image" >/dev/null 2>&1 || true
  rm -rf "$context"
  exit "$status"
}
context=$(mktemp -d)
trap cleanup EXIT

# The probe runs on the distribution the toolchain built it on.
base=$(sed -n 's/^FROM \(debian:trixie-slim@sha256:[0-9a-f]*\)$/\1/p' deploy/toolchain.Dockerfile)
cp "$probe" "$context/dse-dds-probe"
printf 'FROM %s\nCOPY dse-dds-probe /usr/local/bin/dse-dds-probe\nENTRYPOINT ["dse-dds-probe"]\n' \
  "$base" >"$context/Dockerfile"
docker build -q -t "$image" "$context" >/dev/null

address_of() {
  docker inspect --format "{{(index .NetworkSettings.Networks \"$network\").IPAddress}}" "$1"
}

# --- bridge ---------------------------------------------------------------------

start_server() {
  docker run -d --name "$prefix-discovery" --network "$network" --network-alias discovery \
    -e DSE_DISCOVERY_SERVER="0.0.0.0:$port" "$image" server >/dev/null
}

subscribe() {
  docker run --rm --name "$prefix-$1" --network "$network" \
    -e DSE_DISCOVERY="discovery:$port" -e DSE_NODE_NAME="$1" "$image" subscribe "$patience"
}

scenario_bridge() {
  docker network create "$network" >/dev/null
  start_server
  docker run -d --name "$prefix-publisher" --network "$network" \
    -e DSE_DISCOVERY="discovery:$port" -e DSE_NODE_NAME=publisher "$image" publish >/dev/null

  log "bridge: a subscriber hears the publisher through the discovery server"
  subscribe first

  log "bridge: the discovery server is replaced by a container with another address"
  local before after
  before=$(address_of "$prefix-discovery")
  docker rm -f "$prefix-discovery" >/dev/null
  # Something else takes the old address, as on a busy network.
  docker run -d --name "$prefix-squatter" --network "$network" --entrypoint sleep "$image" 600 >/dev/null
  start_server
  after=$(address_of "$prefix-discovery")
  if [[ "$before" == "$after" ]]; then
    echo "discovery-test: the new discovery server got the old address $before" >&2
    exit 1
  fi
  echo "discovery server moved from $before to $after"

  log "bridge: a new subscriber hears the publisher that was there before"
  subscribe second
}

# --- overlay --------------------------------------------------------------------

# Runs a subscriber as a one-shot service and waits for it to finish.
subscribe_service() {
  local name=$prefix-$1 state
  docker service create -q --no-resolve-image -d --name "$name" --network "$network" --restart-condition none \
    -e DSE_DISCOVERY="$prefix-discovery:$port" -e DSE_NODE_NAME="$1" \
    "$image" subscribe "$patience" >/dev/null
  for _ in $(seq 1 $((patience + 60))); do
    state=$(docker service ps --no-trunc --format '{{.CurrentState}} {{.Error}}' "$name" | head -1)
    case "$state" in
      Complete*)
        docker service logs --raw "$name" 2>&1 | tail -1
        return 0
        ;;
      Failed* | Rejected* | Shutdown*)
        echo "discovery-test: subscriber $1: $state" >&2
        docker service logs --raw "$name" >&2 || true
        return 1
        ;;
    esac
    sleep 1
  done
  echo "discovery-test: subscriber $1 did not finish: $state" >&2
  return 1
}

discovery_task() {
  docker service ps -q --filter desired-state=running "$prefix-discovery" | head -1
}

# $1: the endpoint mode of the discovery server's service. `vip` gives its
# name one stable virtual address; `dnsrr` resolves the name to the task's own
# address, which changes when the task is replaced.
scenario_overlay() {
  local mode=$1 before after
  if [[ "$(docker info --format '{{.Swarm.LocalNodeState}}')" != active ]]; then
    docker swarm init --advertise-addr 127.0.0.1 >/dev/null
    made_swarm=1
  fi
  docker network create --driver overlay "$network" >/dev/null
  docker service create -q --no-resolve-image --name "$prefix-discovery" --network "$network" --endpoint-mode "$mode" \
    -e DSE_DISCOVERY_SERVER="0.0.0.0:$port" "$image" server >/dev/null
  docker service create -q --no-resolve-image --name "$prefix-publisher" --network "$network" \
    -e DSE_DISCOVERY="$prefix-discovery:$port" -e DSE_NODE_NAME=publisher "$image" publish >/dev/null

  log "overlay ($mode): a subscriber hears the publisher through the discovery server"
  subscribe_service first

  log "overlay ($mode): the discovery server's task is replaced"
  before=$(discovery_task)
  docker service update -q --no-resolve-image --force "$prefix-discovery" >/dev/null
  after=$(discovery_task)
  if [[ -z "$after" || "$before" == "$after" ]]; then
    echo "discovery-test: the discovery server's task was not replaced" >&2
    exit 1
  fi

  log "overlay ($mode): a new subscriber hears the publisher that was there before"
  subscribe_service second
}

for scenario in "${scenarios[@]}"; do
  case "$scenario" in
    bridge) scenario_bridge ;;
    overlay-vip) scenario_overlay vip ;;
    overlay-dnsrr) scenario_overlay dnsrr ;;
    *)
      echo "discovery-test: unknown scenario '$scenario'" >&2
      exit 2
      ;;
  esac
  remove_all
done
log "discovery: passed (${scenarios[*]})"

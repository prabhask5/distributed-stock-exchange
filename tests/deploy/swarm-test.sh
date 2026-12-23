#!/usr/bin/env bash
# The exchange as three Swarm services, as docs/deploy-docker.md runs them on a Swarm (spec 12): an
# overlay network, service names, volumes, the images' own health checks, updates that roll
# back by themselves.
#
#   1. The three services come up and a FIX logon is answered through the gateway.
#   2. An update of the gateway that cannot start is rolled back, and the gateway that was
#      there goes on serving.
#   3. The gateway is replaced `start-first` while a client trades through it: the client is
#      logged out with `gateway restarting`, logs on to the new one, and every order that was
#      acknowledged to it is in the exchange's record.
#
#   tests/deploy/swarm-test.sh <toolchain image> <dse-test-desk binary>
#
# Needs the images `tests/deploy/run.sh` builds (`dse-<component>:check`). Uses the Docker
# daemon it is pointed at: a single-node swarm (left again if this script made it), services,
# volumes, a network and a config. Meant for the `images` stage on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=${1:?usage: swarm-test.sh <toolchain image> <dse-test-desk binary>}
desk=${2:?usage: swarm-test.sh <toolchain image> <dse-test-desk binary>}
prefix=dse-swarm-$$
network=$prefix-net
client=$prefix-client
made_swarm=0
context=$(mktemp -d)

log() {
  printf '\n--> %s\n' "$*"
}
fail() {
  echo "swarm-test: $*" >&2
  exit 1
}

cleanup() {
  local status=$?
  if ((status != 0)); then
    docker service ls >&2 || true
    for service in data engine gateway; do
      echo "--- $service" >&2
      docker service ps --no-trunc "$prefix-$service" >&2 || true
      docker service logs --tail 30 "$prefix-$service" >&2 || true
    done
    docker logs --tail 40 "$prefix-scenario" >&2 || true
  fi
  docker rm -f "$prefix-scenario" >/dev/null 2>&1 || true
  docker service ls -q --filter "name=$prefix" | xargs -r docker service rm >/dev/null 2>&1 || true
  for _ in $(seq 1 30); do
    [[ -z "$(docker ps -aq --filter "name=$prefix")" ]] && break
    sleep 1
  done
  docker config rm "$prefix-seed" >/dev/null 2>&1 || true
  docker network rm "$network" >/dev/null 2>&1 || true
  docker volume ls -q --filter "name=$prefix" | xargs -r docker volume rm >/dev/null 2>&1 || true
  docker image rm -f "$client" >/dev/null 2>&1 || true
  if ((made_swarm == 1)); then
    docker swarm leave --force >/dev/null 2>&1 || true
  fi
  rm -rf "$context"
  exit "$status"
}
trap cleanup EXIT

if [[ "$(docker info --format '{{.Swarm.LocalNodeState}}')" != active ]]; then
  docker swarm init --advertise-addr 127.0.0.1 >/dev/null
  made_swarm=1
fi
docker network create --driver overlay --attachable "$network" >/dev/null

# One market that trades all day, whenever the test runs: the seed of the images has the
# compressed day, which is closed for twenty minutes of every four hours.
cat >"$context/exchange.toml" <<'SEED'
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = 86400
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
SEED
docker config create "$prefix-seed" "$context/exchange.toml" >/dev/null

# The client: the suite's FIX client and the desk that makes an account, on the overlay.
cp "$desk" "$context/dse-test-desk"
cp tests/fix/fixclient.py tests/deploy/swarm_scenario.py tests/deploy/logon_probe.py "$context/"
printf 'FROM %s\nCOPY dse-test-desk /usr/local/bin/\nCOPY *.py /scenario/\n' "$toolchain" \
  >"$context/Dockerfile"
docker build -q -t "$client" "$context" >/dev/null

# What every service has, as a Swarm deployment sets a service up: on the network, restarted when
# it ends, an update that fails rolled back.
common=(--detach --network "$network" --env "DSE_DISCOVERY=$prefix-data:11811"
  --restart-condition any --update-failure-action rollback --update-monitor 10s
  --no-resolve-image)

log "the three services"
docker service create --name "$prefix-data" "${common[@]}" \
  --mount "type=volume,source=$prefix-database,destination=/var/lib/dse" \
  --config "source=$prefix-seed,target=/etc/dse/seed/exchange.toml" \
  --env DSE_SEED_DIR=/etc/dse/seed \
  --update-order stop-first dse-data-service:check >/dev/null
docker service create --name "$prefix-engine" "${common[@]}" \
  --mount "type=volume,source=$prefix-journal,destination=/var/lib/dse" \
  --env DSE_MAX_ORDERS=100000 --env DSE_JOURNAL_SEGMENT_RECORDS=65536 \
  --update-order stop-first dse-matching-engine:check >/dev/null
# The gateway drains for up to eight seconds (spec 12): it is given fifteen to stop.
docker service create --name "$prefix-gateway" "${common[@]}" \
  --env DSE_MODE=gateway --env DSE_FIX_LOGONS_PER_MINUTE=10000 \
  --stop-grace-period 15s --update-order start-first dse-fix-gateway:check >/dev/null

running() {
  docker service ls --filter "name=$prefix" --format '{{.Replicas}}' | grep -c '^1/1' || true
}
for _ in $(seq 1 180); do
  [[ "$(running)" == 3 ]] && break
  sleep 1
done
[[ "$(running)" == 3 ]] || fail "the services did not come up"

probe() {
  docker run --rm --network "$network" --entrypoint python3 "$client" \
    /scenario/logon_probe.py "$prefix-gateway"
}
probe

log "an update of the gateway that cannot start is rolled back"
# A mode the image does not have: the new task ends at once, with status 2.
docker service update --detach=false --env-add DSE_MODE=everything "$prefix-gateway" \
  >"$context/update.log" 2>&1 || true
state=$(docker service inspect "$prefix-gateway" --format '{{.UpdateStatus.State}}')
[[ "$state" == rollback_completed ]] ||
  { cat "$context/update.log" >&2; fail "the failed update ended as '$state'"; }
settings=$(docker service inspect "$prefix-gateway" --format '{{json .Spec.TaskTemplate.ContainerSpec.Env}}')
[[ "$settings" == *'"DSE_MODE=gateway"'* ]] || fail "the gateway's settings were not rolled back"
[[ "$(running)" == 3 ]] || fail "a service is down after the rollback"
probe

# Whether the client has written a line that matches. (Read whole: `grep -q` would end the pipe early.)
said() { grep -q "$1" <<<"$(docker logs "$prefix-scenario" 2>&1)"; }

log "the gateway is replaced, start-first, under a client that trades"
docker run -d --name "$prefix-scenario" --network "$network" --entrypoint python3 "$client" \
  /scenario/swarm_scenario.py "$prefix-data" "$prefix-gateway" >/dev/null
for _ in $(seq 1 120); do
  said '^trading$' && break
  [[ "$(docker inspect "$prefix-scenario" --format '{{.State.Running}}')" == true ]] ||
    fail "the client ended before it traded"
  sleep 1
done
said '^trading$' || fail "the client never traded"
before=$(docker service ps -q --filter desired-state=running "$prefix-gateway")
docker service update --detach=false --force "$prefix-gateway" >"$context/update.log" 2>&1 ||
  { cat "$context/update.log" >&2; fail "the gateway's update failed"; }
state=$(docker service inspect "$prefix-gateway" --format '{{.UpdateStatus.State}}')
[[ "$state" == completed ]] || fail "the gateway's update ended as '$state'"
after=$(docker service ps -q --filter desired-state=running "$prefix-gateway")
[[ "$before" != "$after" ]] || fail "the gateway's task was not replaced"
status=$(docker wait "$prefix-scenario")
docker logs "$prefix-scenario"
[[ "$status" == 0 ]] || fail "the client ended with $status"
said '^logged out: gateway restarting$' ||
  fail "the client was not told that the gateway was restarting"

echo "swarm-test: deployed, rolled back, and replaced under load without a lost order"

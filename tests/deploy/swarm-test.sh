#!/usr/bin/env bash
# The exchange as three Swarm services, as docs/deploy-docker.md runs them on a Swarm (§ Deployment): an
# overlay network, service names, volumes, the images' own health checks, updates that roll
# back by themselves.
#
#   1. The three services come up and a FIX logon is answered through the gateway.
#   2. An update of the gateway that cannot start is rolled back, and the gateway that was
#      there goes on serving.
#   3. The gateway is replaced `start-first` while a client trades through it: the client is
#      logged out with `gateway restarting`, logs on to the new one, and every order that was
#      acknowledged to it is in the exchange's record.
#   4. Chaos (§ Security, integrity): while an account trades with the simulator's bots, each
#      service's container is killed in turn, and then all three are stopped and started again
#      in a random order; every order acknowledged to it is still in the record, and nothing it
#      was told it bought is taken back.
#   5. From the host, outside the deployment's network, the only ports the deployment added
#      are the two the gateway publishes, its web and FIX ports (§ Security): every TCP port of
#      the host is tried before the exchange is deployed and after.
#
#   tests/deploy/swarm-test.sh <toolchain image> <dse-test-desk binary>
#
# Needs the images `tests/deploy/run.sh` builds (`dse-<component>:check`). Uses the Docker
# daemon it is pointed at: a single-node swarm (left again if this script made it), services,
# volumes, a network and a config. Meant for the `deploy` suite on a throwaway runner.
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
    docker logs --tail 40 "$prefix-chaos" >&2 || true
  fi
  docker rm -f "$prefix-scenario" "$prefix-chaos" >/dev/null 2>&1 || true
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

# One market that is open for as long as the test runs: the seed of the images has the
# compressed day, which is closed for twenty minutes of every four hours.
cat >"$context/exchange.toml" <<SEED
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = $(tests/fakes/open-day.sh)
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
cp tests/fix/fixclient.py tests/deploy/swarm_scenario.py tests/deploy/logon_probe.py \
  tests/deploy/port_scan.py tests/deploy/chaos_scenario.py "$context/"
printf 'FROM %s\nCOPY dse-test-desk /usr/local/bin/\nCOPY *.py /scenario/\n' "$toolchain" \
  >"$context/Dockerfile"
docker build -q -t "$client" "$context" >/dev/null
scan() {
  docker run --rm --network host --entrypoint python3 "$client" /scenario/port_scan.py
}
# The host's ports before the exchange: whatever else the machine serves.
before_ports=$(scan)
# Published the way the deployment publishes them, on ports of the host no one else uses.
web_port=$((20000 + $$ % 10000))
fix_port=$((web_port + 1))

# What every service has, as a Swarm deployment sets a service up: on the network, restarted when
# it ends, an update that fails rolled back.
common=(--detach --network "$network" --env "DSE_DISCOVERY=$prefix-data:11811"
  --restart-condition any --update-failure-action rollback --update-monitor 10s
  --no-resolve-image --read-only --mount "type=tmpfs,destination=/tmp" --cap-drop ALL)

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
# The gateway drains for up to eight seconds (§ Deployment): it is given fifteen to stop.
docker service create --name "$prefix-gateway" "${common[@]}" \
  --env DSE_MODE=gateway --env DSE_FIX_LOGONS_PER_MINUTE=10000 \
  --publish "published=$web_port,target=8080" --publish "published=$fix_port,target=9878" \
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

log "chaos: each service killed while an account trades, then all three restarted in any order"
# The bots make the market it trades with: the simulator, on in the gateway.
docker service update --detach=false --env-add DSE_SIM=on "$prefix-gateway" >/dev/null 2>&1 ||
  fail "the gateway did not take the simulator on"
docker run -d --name "$prefix-chaos" --network "$network" --entrypoint python3 "$client" \
  /scenario/chaos_scenario.py "$prefix-data" "$prefix-gateway" 240 >/dev/null
for _ in $(seq 1 180); do
  docker logs "$prefix-chaos" 2>&1 | grep -q '^trading$' && break
  [[ "$(docker inspect "$prefix-chaos" --format '{{.State.Running}}')" == true ]] ||
    fail "the chaos client ended before it traded"
  sleep 1
done
docker logs "$prefix-chaos" 2>&1 | grep -q '^trading$' || fail "the chaos client never traded"
# A kill, as a crash is: the container ends at once and Swarm starts another task.
kill_task() {
  docker kill "$(docker ps -q --filter "label=com.docker.swarm.service.name=$prefix-$1" | head -1)" \
    >/dev/null
}
wait_running() {
  for _ in $(seq 1 180); do
    [[ "$(running)" == 3 ]] && return
    sleep 1
  done
  fail "the services did not come back"
}
for service in engine data gateway; do
  sleep 15
  echo "killing the $service"
  kill_task "$service"
  wait_running
done
sleep 10
# The client trades for a fixed time: it must still be at it, so that the restart is under it.
[[ "$(docker inspect "$prefix-chaos" --format '{{.State.Running}}')" == true ]] ||
  fail "the chaos client stopped trading before the restart of all three"
order=$(printf '%s\n' data engine gateway | shuf | tr '\n' ' ')
echo "stopping all three, and starting them again in the order: $order"
for service in data engine gateway; do
  docker service scale --detach "$prefix-$service=0" >/dev/null
done
tasks() {
  for service in data engine gateway; do
    docker ps -q --filter "label=com.docker.swarm.service.name=$prefix-$service"
  done
}
for _ in $(seq 1 60); do
  [[ -z "$(tasks)" ]] && break
  sleep 1
done
[[ -z "$(tasks)" ]] || fail "the services did not stop"
for service in $order; do
  docker service scale --detach "$prefix-$service=1" >/dev/null
  sleep 3
done
wait_running
status=$(docker wait "$prefix-chaos")
docker logs "$prefix-chaos"
[[ "$status" == 0 ]] || fail "the chaos client ended with $status"

log "from outside the network, only the gateway's web and FIX ports answer"
probe_published() {
  docker run --rm --network host --entrypoint python3 "$client" /scenario/logon_probe.py \
    127.0.0.1 "$fix_port"
}
probe_published
after_ports=$(scan)
# A port the host's own programs took for a while comes from its ephemeral range; the
# deployment publishes below it (the two ports above), and its own ports are fixed.
read -r ephemeral_low _ </proc/sys/net/ipv4/ip_local_port_range
added=$(comm -13 <(tr ' ' '\n' <<<"$before_ports" | sort) <(tr ' ' '\n' <<<"$after_ports" | sort) |
  awk -v low="$ephemeral_low" '$1 < low' | sort -n | tr '\n' ' ' | sed 's/ $//')
for internal in 8081 11811; do
  [[ " $after_ports " != *" $internal "* || " $before_ports " == *" $internal "* ]] ||
    fail "the deployment's internal port $internal answers from outside"
done
expected=$(printf '%s %s' "$web_port" "$fix_port")
[[ "$added" == "$expected" ]] ||
  fail "the deployment added ports '$added' to the host; only '$expected' were published"

echo "swarm-test: deployed, rolled back, replaced under load without a lost order, and reachable" \
  "from outside only on its two ports"

#!/usr/bin/env bash
# What only Docker itself can show (§ Deployment): discovery on its networks, the three images under
# Compose and as Swarm services, and FIX over TLS through Traefik. The programs that stand in for
# the services and drive them come from build/dev.
#
#   tests/deploy/run.sh
#
# Uses the Docker daemon it is pointed at: meant for a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=$(tr -d '[:space:]' <deploy/toolchain.ref)

echo "==> discovery on a bridge and a Swarm overlay network"
tests/deploy/discovery-test.sh build/dev/tests/dse-dds-probe
# The gateway's image builds all three programs; the other two then find theirs compiled.
for component in fix-gateway matching-engine data-service; do
  echo "==> the image of $component"
  docker build -q -f "$component/Dockerfile" -t "dse-$component:check" . >/dev/null
done
echo "==> deploy/compose.yml"
tests/deploy/compose-test.sh "$toolchain"
echo "==> deploy/compose.topology.yml"
tests/deploy/topology-test.sh "$toolchain"
echo "==> three Swarm services: a failed update rolled back, the gateway replaced under load"
tests/deploy/swarm-test.sh "$toolchain" build/dev/tests/dse-test-desk
echo "==> FIX over TLS through Traefik"
tests/deploy/traefik-test.sh "$toolchain"

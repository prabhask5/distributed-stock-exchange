#!/usr/bin/env bash
# FIX over TLS through Traefik (§ Deployment): Traefik takes the connection on its `websecure`
# entry point as TCP, tells it by the name in the TLS handshake, ends the TLS, and passes the
# bytes to the gateway's FIX port. The routing is deploy/traefik/dse-fix.yml as it is, but
# for the certificate: here one made for the test, there the resolver of the deployment.
#
#   tests/deploy/traefik-test.sh <toolchain image>
#
# Needs the gateway's image of `tests/deploy/run.sh` (`dse-fix-gateway:check`). Uses the
# Docker daemon it is pointed at. Meant for the `deploy` suite on a throwaway runner.
set -euo pipefail
cd "$(dirname "$0")/../.."

toolchain=${1:?usage: traefik-test.sh <toolchain image>}
# The Traefik this was checked against (ARCHITECTURE.md, outside programs).
traefik=traefik:v3.6
prefix=dse-traefik-$$
network=$prefix-net
name=fix.exchange.example.com
context=$(mktemp -d)

fail() {
  echo "traefik-test: $*" >&2
  exit 1
}
cleanup() {
  local status=$?
  if ((status != 0)); then
    docker logs --tail 30 "$prefix-proxy" >&2 || true
    docker logs --tail 30 "$prefix-exchange" >&2 || true
  fi
  docker rm -f "$prefix-proxy" "$prefix-exchange" >/dev/null 2>&1 || true
  docker network rm "$network" >/dev/null 2>&1 || true
  docker image rm -f "$prefix-proxy" "$prefix-client" >/dev/null 2>&1 || true
  rm -rf "$context"
  exit "$status"
}
trap cleanup EXIT

docker network create "$network" >/dev/null
# The exchange in one container, under the name the template sends FIX to.
docker run -d --name "$prefix-exchange" --network "$network" --network-alias fix-gateway \
  dse-fix-gateway:check >/dev/null

# A certificate for the name, and the template with that certificate in place of a resolver.
docker run --rm --entrypoint sh "$toolchain" -c "
  openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 2 \
    -keyout /tmp/key.pem -out /tmp/cert.pem -subj /CN=$name \
    -addext subjectAltName=DNS:$name 2>/dev/null && cat /tmp/cert.pem /tmp/key.pem" \
  >"$context/both.pem"
sed -n '/BEGIN CERTIFICATE/,/END CERTIFICATE/p' "$context/both.pem" >"$context/cert.pem"
sed -n '/BEGIN PRIVATE KEY/,/END PRIVATE KEY/p' "$context/both.pem" >"$context/key.pem"
grep -q "certResolver: letsencrypt" deploy/traefik/dse-fix.yml ||
  fail "the template no longer names its certificate resolver as this test expects"
sed -e '/# The certificate resolver/d' -e '/certResolver: letsencrypt/d' \
  -e 's/^\( *\)tls:$/\1tls: {}/' deploy/traefik/dse-fix.yml >"$context/dse-fix.yml"
cat >"$context/certificate.yml" <<'CERTIFICATE'
tls:
  certificates:
    - certFile: /etc/traefik/certs/cert.pem
      keyFile: /etc/traefik/certs/key.pem
CERTIFICATE
cat >"$context/Dockerfile" <<DOCKERFILE
FROM $traefik
COPY dse-fix.yml certificate.yml /etc/traefik/dynamic/
COPY cert.pem key.pem /etc/traefik/certs/
DOCKERFILE
docker build -q -t "$prefix-proxy" "$context" >/dev/null
docker run -d --name "$prefix-proxy" --network "$network" --network-alias "$name" \
  "$prefix-proxy" --entrypoints.websecure.address=:443 \
  --providers.file.directory=/etc/traefik/dynamic >/dev/null

mkdir "$context/client"
cp tests/deploy/logon_probe.py "$context/cert.pem" "$context/client/"
printf 'FROM %s\nCOPY logon_probe.py cert.pem /probe/\n' "$toolchain" >"$context/client/Dockerfile"
docker build -q -t "$prefix-client" "$context/client" >/dev/null

for _ in $(seq 1 120); do
  [[ "$(docker inspect "$prefix-exchange" --format '{{.State.Health.Status}}')" == healthy ]] && break
  sleep 1
done
probe() {
  docker run --rm --network "$network" --entrypoint python3 "$prefix-client" \
    /probe/logon_probe.py "$name" 443 "$1" /probe/cert.pem
}
# Traefik reads its files a moment after it starts.
for attempt in $(seq 1 20); do
  if probe "$name" 2>"$context/probe.log"; then
    break
  fi
  ((attempt < 20)) || { cat "$context/probe.log" >&2; fail "no FIX session through Traefik"; }
  sleep 1
done
# Another name in the handshake is not this router's: nothing of FIX answers.
if probe other.example.com >/dev/null 2>&1; then
  fail "a client that asked for another name reached the gateway"
fi
echo "traefik-test: FIX over TLS through Traefik, by the name in the handshake"

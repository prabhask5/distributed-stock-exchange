#!/usr/bin/env bash
# Builds the three components' images and holds them to spec 12 and the image budgets of
# spec 11: size, a user that is not root, a health check, nothing to build or install with
# left inside; and runs the gateway's image as the whole exchange, with `docker run` alone.
#
#   scripts/check-image.sh <toolchain image> [<results file>]
#
# Prints `image.<component>.size <megabytes> MB` (compressed, as a registry holds it), to the
# results file too if one is given, for scripts/check-budgets.py. Uses the Docker daemon it is
# pointed at and removes the containers it made; the images stay (`dse-<component>:check`).
set -euo pipefail
cd "$(dirname "$0")/.."

toolchain=${1:?usage: check-image.sh <toolchain image> [<results file>]}
results=${2:-/dev/null}
container=dse-check-$$

log() {
  printf '\n--> %s\n' "$*"
}
fail() {
  echo "check-image: $*" >&2
  exit 1
}
cleanup() {
  docker rm -f "$container" >/dev/null 2>&1 || true
}
trap cleanup EXIT

# The gateway's image builds all three programs; the other two then find theirs compiled.
for component in fix-gateway matching-engine data-service; do
  log "building $component"
  DOCKER_BUILDKIT=1 docker build -q -f "$component/Dockerfile" \
    --build-arg "TOOLCHAIN=$toolchain" -t "dse-$component:check" . >/dev/null
done

for component in fix-gateway matching-engine data-service; do
  image=dse-$component:check
  log "$component"
  megabytes=$(docker save "$image" | gzip | wc -c | awk '{ printf "%d", ($1 + 524288) / 1048576 }')
  echo "image.$component.size $megabytes MB" | tee -a "$results"

  user=$(docker image inspect "$image" --format '{{.Config.User}}')
  [[ "$user" == 10001:10001 ]] || fail "$component runs as '$user', not as 10001:10001"
  check=$(docker image inspect "$image" --format '{{json .Config.Healthcheck.Test}}')
  [[ "$check" == "[\"CMD\",\"dse-$component\",\"healthcheck\"]" ]] ||
    fail "$component has the health check $check"

  # Inside, as the image's own user: who it is, and what is not there.
  docker run --rm --entrypoint /bin/sh "$image" -ec '
    [ "$(id -u)" = 10001 ] || { echo "runs as $(id -u)"; exit 1; }
    for tool in cc gcc g++ clang clang++ ld make cmake ninja git curl wget python3 pip; do
      if command -v "$tool" >/dev/null; then echo "has $tool"; exit 1; fi
    done
    for leftover in /var/lib/apt/lists/* /var/cache/apt /root/.cache /src /opt/dse; do
      if [ -e "$leftover" ]; then echo "has $leftover"; exit 1; fi
    done
    [ -w /var/lib/dse ] || { echo "cannot write its data directory"; exit 1; }
  ' || fail "$component: the image is not what spec 12 says"
  docker run --rm --entrypoint "dse-$component" "$image" version
done

log "the gateway's image as the whole exchange"
docker run -d --name "$container" dse-fix-gateway:check >/dev/null
for _ in $(seq 1 120); do
  health=$(docker inspect "$container" --format '{{.State.Health.Status}}')
  [[ "$health" != healthy ]] || break
  [[ "$(docker inspect "$container" --format '{{.State.Running}}')" == true ]] ||
    { docker logs "$container" >&2; fail "the exchange ended"; }
  sleep 1
done
[[ "$health" == healthy ]] || { docker logs "$container" >&2; fail "the exchange is $health"; }
# A FIX client beside it: the toolchain image has one, and shares the container's network.
docker run --rm -i --network "container:$container" --entrypoint python3 "$toolchain" - \
  <tests/deploy/logon_probe.py
# And the public status, on the port the image names for the web.
docker run --rm --network "container:$container" --entrypoint python3 "$toolchain" -c '
import urllib.request
answer = urllib.request.urlopen("http://127.0.0.1:8080/api/v1/status", timeout=5)
assert (answer.status, answer.read()) == (200, b"ok\n")
print("the public status says ok")
# The terminal is in the image, with its compressed variants, and is a page at any path.
import re
page = urllib.request.urlopen("http://127.0.0.1:8080/", timeout=5)
html = page.read().decode()
assert "id=\"app\"" in html and "script-src" in page.headers["Content-Security-Policy"], html
assert urllib.request.urlopen("http://127.0.0.1:8080/markets", timeout=5).read().decode() == html
script = re.search(r"/assets/[^\"]+\.js", html).group(0)
asked = urllib.request.Request("http://127.0.0.1:8080" + script, headers={"Accept-Encoding": "br"})
asset = urllib.request.urlopen(asked, timeout=5)
assert asset.headers["Content-Encoding"] == "br", dict(asset.headers)
assert "immutable" in asset.headers["Cache-Control"]
print("the terminal is served:", script)
# And as it starts, with nothing set, its own page can make a guest (spec 08).
import json
guest = urllib.request.Request("http://127.0.0.1:8080/api/v1/auth/guest", data=b"{}", method="POST",
    headers={"Origin": "http://127.0.0.1:8080", "Content-Type": "application/json"})
made = json.loads(urllib.request.urlopen(guest, timeout=10).read())
assert made["account"]["kind"] == "guest" and made["cash"] == "100000.00", made
print("a guest is made:", made["account"]["name"])'
docker stop --time 30 "$container" >/dev/null
status=$(docker inspect "$container" --format '{{.State.ExitCode}}')
[[ "$status" == 0 ]] || { docker logs "$container" >&2; fail "the exchange stopped with $status"; }
docker logs "$container" 2>&1 | grep -q "drained" || fail "the gateway did not drain"
echo "check-image: the three images are as spec 12 has them"

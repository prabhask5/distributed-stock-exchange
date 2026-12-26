"""Asks the gateway at 127.0.0.1:8080 what is running, until it is the whole of
deploy/compose.topology.yml: three gateways, three engines with a market each and two data
services, all ready. `topology-test.sh` runs it beside each gateway.

    topology_probe.py <this gateway's name> <the other gateways' names>...
"""

import json
import sys
import time
import urllib.request

WANTED = {
    ("data-service", "data-service-1", ()),
    ("data-service", "data-service-2", ()),
    ("engine", "engine-growth", ("growth",)),
    ("engine", "engine-main", ("main",)),
    ("engine", "engine-micro", ("micro",)),
}

name = sys.argv[1]
WANTED |= {("gateway", gateway, ()) for gateway in sys.argv[1:]}
deadline = time.monotonic() + 60
while True:
    with urllib.request.urlopen("http://127.0.0.1:8080/api/v1/topology", timeout=10) as answer:
        nodes = json.loads(answer.read())["nodes"]
    seen = {(node["kind"], node["name"], tuple(node.get("markets", []))) for node in nodes}
    unwell = [node["name"] for node in nodes if node["health"] != "ready"]
    answering = [node["name"] for node in nodes if node.get("self")]
    if seen == WANTED and not unwell and answering == [name]:
        break
    if time.monotonic() > deadline:
        sys.exit(f"{name} knows of {sorted(seen)}; not ready: {unwell}; it says it is {answering}")
    time.sleep(1)
print(f"{name} knows of the eight programs")

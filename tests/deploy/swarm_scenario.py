"""The client of `swarm-test.sh`: it trades over FIX while the gateway is replaced under it.

    swarm_scenario.py <data service host> <gateway host>

It makes an account whose orders outlive its sessions, then places resting orders one after
another for as long as it takes: it prints `trading` when the first are acknowledged, is
logged out by the gateway that is being replaced (`gateway restarting`), logs on again to
the one that took its place, and places some more. At the end it asks how its orders stand:
every order that was ever acknowledged to it must be there. Exit status 0 when that is so.
"""

import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fixclient import Client  # noqa: E402

PASSWORD = "FAKEPASSWORD-swarm"
data_service, gateway = sys.argv[1], sys.argv[2]
ORDERS_AFTER = 40
DEADLINE = time.monotonic() + 240


def say(text):
    print(text, flush=True)


def log_on(sender):
    """A session, as soon as a gateway takes one."""
    while time.monotonic() < DEADLINE:
        try:
            client = Client(9878, sender, host=gateway)
            client.logon(PASSWORD)
            answer = client.receive(timeout=10)
            if answer is not None and answer[35] == "A":
                return client
            client.close()
        except OSError:
            pass
        time.sleep(0.5)
    sys.exit("no gateway took the logon")


made = subprocess.run(
    ["dse-test-desk", "trader", "9001", PASSWORD, "keep"],
    env={**os.environ, "DSE_DISCOVERY": f"{data_service}:11811"},
    capture_output=True,
    text=True,
    timeout=120,
    check=True,
)
sender = made.stdout.split()[1]
client = log_on(sender)

acknowledged = {}  # ClOrdID -> the exchange's order id
restarts = 0
after = 0
number = 0
while after < ORDERS_AFTER:
    if time.monotonic() > DEADLINE:
        sys.exit(f"gave up: {len(acknowledged)} acknowledged, {restarts} restarts")
    number += 1
    identity = f"swarm-{number}"
    try:
        client.send("D", [(11, identity), (55, "TESTA"), (54, 1), (38, 1), (40, 2), (44, "95.00"), (59, 1)])
        report = client.told(timeout=10)
    except OSError:
        report = None
    if report is not None and report[35] == "8" and report.get(150) == "0":
        acknowledged[identity] = report[37]
        after += 1 if restarts else 0
        if len(acknowledged) == 20:
            say("trading")
    elif report is not None and report[35] == "8" and report.get(58) == "exchange busy":
        pass  # not acknowledged: the engine was not reached, and the client was told so
    elif report is not None and report[35] == "8":
        sys.exit(f"an order was refused: {report}")
    else:
        # A logout, or the connection gone: the gateway is being replaced.
        if report is not None and report[35] == "5":
            say(f"logged out: {report.get(58)}")
            if report.get(58) != "gateway restarting":
                sys.exit(f"logged out for another reason: {report}")
        client.close()
        restarts += 1
        client = log_on(sender)
        say("logged on again")
    # Slowly: an account may have 500 orders open, and a replacement takes a while.
    time.sleep(0.2)

# Every acknowledged order is in the exchange's record, and open. The record is a moment behind.
missing = set(acknowledged.values())
for attempt in range(40):
    client.send("AF", [(584, f"status-{attempt}"), (585, 7)])
    there = set()
    while True:
        report = client.told(timeout=10)
        if report is None:
            sys.exit("no answer to the mass status request")
        if report[35] == "8" and report.get(150) == "I":
            if report.get(39) in ("0", "1"):
                there.add(report[37])
            if report.get(912) == "Y":
                break
    missing = set(acknowledged.values()) - there
    if not missing:
        break
    time.sleep(0.5)
if missing:
    sys.exit(f"{len(missing)} of {len(acknowledged)} acknowledged orders are not in the record: {sorted(missing)[:5]}")
client.send("5")
say(f"ok: {len(acknowledged)} orders acknowledged across {restarts} gateway restarts, every one in the record")

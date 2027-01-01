"""The client of `swarm-test.sh`'s chaos: an account trades over FIX with the simulator's bots
while the test kills the services under it.

    chaos_scenario.py <data service host> <gateway host> <seconds>

For `seconds` after it prints `trading` it places, one after the other, a resting buy far below
the market (below the band: it rests and never trades) and a market order for one share that
takes the bots' offer, logging on again whenever its session is lost. At the end:

- every order acknowledged to it is in the exchange's record and open, and
- it can sell every share it was told it bought: a fill reported to a client was journaled
  first, so no restart can take it back, and a sell of more shares than the record gives the
  account is refused (`not enough shares`).

Prints `ok: …` and exits 0 when that is so.
"""

import os
import subprocess
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from fixclient import Client  # noqa: E402

PASSWORD = "FAKEPASSWORD-chaos"
data_service, gateway, seconds = sys.argv[1], sys.argv[2], int(sys.argv[3])
DEADLINE = time.monotonic() + seconds + 600


def say(text):
    print(text, flush=True)


def shown(report):
    """What a report says, short: for whoever looks for what went wrong."""
    return {tag: report.get(tag) for tag in (35, 11, 37, 150, 39, 14, 103, 58) if report.get(tag)}


def trader(key):
    """A new account and its FIX credential, whose orders outlive its sessions."""
    while True:
        made = subprocess.run(
            ["dse-test-desk", "trader", str(key), PASSWORD, "keep"],
            env={**os.environ, "DSE_DISCOVERY": f"{data_service}:11811"},
            capture_output=True,
            text=True,
            timeout=120,
            check=False,
        )
        if made.returncode == 0:
            return made.stdout.split()[1]
        if time.monotonic() > DEADLINE:
            sys.exit(f"no account: {made.stderr}")
        time.sleep(1)


def log_on(sender):
    """A session, as soon as a gateway takes one: after a kill it may take a while."""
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
        time.sleep(1)
    sys.exit("no gateway took the logon")


class Trader:
    def __init__(self, key):
        self.sender = trader(key)
        self.client = log_on(self.sender)
        self.sessions = 1

    def again(self):
        try:
            self.client.close()
        except OSError:
            pass
        self.client = log_on(self.sender)
        self.sessions += 1

    def order(self, fields):
        """Sends an order; returns its execution reports up to the one that settles it (for a
        resting order, its acknowledgement), or None when the session was lost on the way:
        what became of the order is then unknown."""
        resting = (59, 3) not in fields
        try:
            self.client.send("D", fields)
            reports = []
            while True:
                report = self.client.told(timeout=10)
                if report is None or report[35] != "8":
                    return None
                if report.get(11) != dict(fields)[11]:
                    # Not an answer to this one. An order that an engine took and was killed before
                    # it said so is refused after 5 s (`exchange busy`); when the engine is back,
                    # the account is told of the order, without the ClOrdID, and that it is
                    # cancelled: its client was told that there is none (§ FIX gateway).
                    say(f"asked about {dict(fields)[11]}, told {shown(report)}")
                    continue
                reports.append(report)
                status = report.get(39)
                if status in ("2", "4", "8") or (resting and status in ("0", "1")):
                    return reports
        except OSError:
            return None

    def open_orders(self):
        """The exchange's record of this account's open orders: order id -> traded quantity."""
        for attempt in range(60):
            try:
                self.client.send("AF", [(584, f"status-{time.monotonic_ns()}"), (585, 7)])
                there = {}
                while True:
                    report = self.client.told(timeout=10)
                    if report is None or report[35] != "8":
                        break
                    if report.get(150) == "I":
                        if report.get(39) in ("0", "1"):
                            there[report[37]] = int(report.get(14, "0"))
                        if report.get(912) == "Y":
                            return there
            except OSError:
                pass
            self.again()
        sys.exit("no answer to the mass status request")


buyer = Trader(9202)
resting = {}  # ClOrdID -> order id: the buyer's acknowledged resting orders
acknowledged_at = {}  # order id -> when, and in which of the buyer's sessions
bought = 0  # what the buyer was told it bought
number = 0
began = None
while began is None or time.monotonic() - began < seconds:
    if time.monotonic() > DEADLINE:
        sys.exit(f"gave up: {len(resting)} resting, {bought} bought")
    number += 1
    lost = False
    answer = buyer.order([(11, f"rest-{number}"), (55, "TESTA"), (54, 1), (38, 1), (40, 2),
                          (44, "50.00"), (59, 1)])
    if answer is None:
        lost = True
    elif answer[0].get(150) == "0":
        resting[f"rest-{number}"] = answer[0][37]
        acknowledged_at[answer[0][37]] = (time.strftime("%X"), buyer.sessions, shown(answer[0]))
    elif answer[0].get(58) != "exchange busy":
        sys.exit(f"a resting order was refused: {answer[0]}")
    answer = None if lost else buyer.order(
        [(11, f"take-{number}"), (55, "TESTA"), (54, 1), (38, 1), (40, 1), (59, 3)])
    if answer is None:
        lost = True
    else:
        bought += sum(int(report.get(32, "0")) for report in answer if report.get(150) in ("1", "2", "F"))
    if lost:
        say(f"session lost at {time.strftime('%X')}, with order {number} of each kind")
        buyer.again()
        say("logged on again")
    if began is None and bought >= 5:
        began = time.monotonic()
        say("trading")
    # An account may have 500 orders open, and has $100,000.
    time.sleep(max(0.4, seconds / 300))

# The record is a moment behind what was acknowledged.
for attempt in range(40):
    there = buyer.open_orders()
    missing = set(resting.values()) - set(there)
    if not missing:
        break
    time.sleep(0.5)
for order_id in sorted(missing)[:5]:
    client_id = next(name for name, known in resting.items() if known == order_id)
    say(f"missing: {client_id}, acknowledged {acknowledged_at[order_id]}")
if missing:
    sys.exit(f"{len(missing)} of {len(resting)} acknowledged orders are not in the record: {sorted(missing)[:5]}")
# Everything it was told it bought, sold: refused if the record has fewer shares.
answer = None
while answer is None:
    answer = buyer.order([(11, "sell-all"), (55, "TESTA"), (54, 2), (38, bought), (40, 2),
                          (44, "1.00"), (59, 1)])
    if answer is None:
        buyer.again()
    elif answer[0].get(58) == "exchange busy":
        answer = None
        time.sleep(1)
if answer[0].get(150) == "8":
    sys.exit(f"the {bought} shares it was told it bought cannot be sold: {answer[0].get(58)}")
say(f"ok: {len(resting)} resting orders and {bought} shares bought across {buyer.sessions} sessions,"
    " all in the record")

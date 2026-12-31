"""The clients of `topology-test.sh`: people with a tab or two each, on whichever gateways a load
balancer sends them to, who trade while gateways are killed, stopped and added under them.

    balanced_scenario.py <balancer host> [<port>]

It prints `trading` when everybody is and more than one gateway has them, and goes on until the
file /tmp/enough is there. Then everybody's open orders are cancelled, and each account is held
against what its owner was told: the exchange's record has every fill that was told, and the cash
is what those fills make it. Nobody may have been turned out for being on two gateways, and
everybody must have traded after each time their connection went. Exit status 0 when all of that
is so.
"""

import collections
import http.client
import json
import os
import random
import sys
import threading
import time
from decimal import Decimal

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from wsclient import WebSocket  # noqa: E402

HOST = sys.argv[1]
PORT = int(sys.argv[2]) if len(sys.argv) > 2 else 8080
ORIGIN = f"http://{HOST}:{PORT}"
ENOUGH = os.environ.get("ENOUGH", "/tmp/enough")
PEOPLE = 8
# How long someone may be without their account: a gateway that dies has its leases for 15 s.
LONGEST = 40
LAST = time.monotonic() + 420

problems = []


def say(text):
    print(text, flush=True)


def ask(method, path, cookie=None):
    """An HTTP request that is made again for as long as no gateway takes it."""
    while time.monotonic() < LAST:
        try:
            connection = http.client.HTTPConnection(HOST, PORT, timeout=10)
            headers = {"Origin": ORIGIN, "Content-Type": "application/json"}
            if cookie:
                headers["Cookie"] = cookie
            connection.request(method, path, body="{}" if method == "POST" else None, headers=headers)
            answer = connection.getresponse()
            body = answer.read()
            connection.close()
            if answer.status not in (429, 502, 503, 504):
                return answer, json.loads(body)
        except (OSError, http.client.HTTPException):
            pass
        time.sleep(0.3)
    sys.exit(f"no gateway answered {method} {path}")


SYMBOLS = {one["symbol"]: one["market"] for one in ask("GET", "/api/v1/instruments")[1]["instruments"]}
# One symbol of each market: each is another engine's.
CHOSEN = [next(symbol for symbol, market in SYMBOLS.items() if market == name) for name in sorted(set(SYMBOLS.values()))]


class Person(threading.Thread):
    def __init__(self, number):
        super().__init__(daemon=True)
        self.random = random.Random(number)
        answer, body = ask("POST", "/api/v1/auth/guest")
        self.cookie = answer.headers["Set-Cookie"].split(";")[0]
        self.start_cash = Decimal(body["cash"])
        self.number = number
        self.tabs = [None] * (1 + number % 2)
        self.fills = {}
        self.references = {}
        self.sent = 0
        self.away_since = None
        self.longest_away = 0
        self.accepted = 0
        self.told = collections.deque(maxlen=200)

    def open_tab(self):
        web = WebSocket(PORT, {"Cookie": self.cookie, "Origin": ORIGIN}, host=HOST)
        if web.status != 101:
            raise ConnectionError(web.status)
        channels = ["account"] + [f"stats:{symbol}" for symbol in CHOSEN]
        web.send({"type": "subscribe", "v": 1, "id": "s", "channels": channels})
        return web

    def heard(self, message):
        kind = message["type"]
        self.told.append(" ".join(str(message[key]) for key in ("type", "exec_type", "reason", "error") if key in message))
        if kind == "kick" and message["reason"] != "reconnect":
            problems.append(f"person {self.number} was turned out: {message}")
        elif kind == "stats":
            self.references[message["symbol"]] = message.get("last") or message.get("previous_close")
        elif kind == "exec" and message["exec_type"] == "accepted":
            self.accepted += 1
            if self.away_since is not None:
                self.longest_away = max(self.longest_away, time.monotonic() - self.away_since)
                self.away_since = None
        elif kind == "exec" and message["exec_type"] == "trade":
            told = (message["symbol"], message["side"], Decimal(message["last_price"]), message["last_quantity"])
            if self.fills.setdefault((message["trade_id"], message["order_id"]), told) != told:
                problems.append(f"a fill told twice and differently: {message}")

    def standing(self):
        open_tabs = sum(tab is not None for tab in self.tabs)
        last = collections.Counter(self.told).most_common(6)
        return f"{self.number}: {self.accepted} of {self.sent} accepted, {open_tabs} tabs, {len(self.references)} prices, {last}"

    def order(self, tab):
        symbol = self.random.choice(CHOSEN)
        reference = self.references.get(symbol)
        if reference is None:
            return
        self.sent += 1
        price = Decimal(reference) * Decimal(1 + self.random.uniform(-0.01, 0.01))
        tab.send(
            {
                "type": "order.new", "v": 1, "id": f"o{self.sent}", "client_id": f"c{self.sent}", "symbol": symbol,
                "side": self.random.choice(["buy", "buy", "sell"]), "order_type": "limit",
                "price": str(price.quantize(Decimal("0.01"))), "quantity": self.random.choice([1, 10, 50, 100]),
                "time_in_force": self.random.choice(["day", "ioc"]),
            }
        )

    def run(self):
        turn = 0
        while not os.path.exists(ENOUGH) and time.monotonic() < LAST:
            turn += 1
            at = turn % len(self.tabs)
            try:
                if self.tabs[at] is None:
                    self.tabs[at] = self.open_tab()
                self.order(self.tabs[at])
                until = time.monotonic() + 0.15
                while time.monotonic() < until:
                    message = self.tabs[at].receive(timeout=0.05)
                    if message is not None:
                        self.heard(message)
                    elif self.tabs[at].closed:
                        raise ConnectionError("closed")
            except OSError:
                if self.tabs[at] is not None:
                    self.tabs[at].close()
                self.tabs[at] = None
                self.away_since = self.away_since or time.monotonic()
                time.sleep(0.2)

    def settle(self):
        """Cancels what is open, and holds the account against what was told."""
        web = self.open_tab()
        cancels = turned_away = 0
        while left := ask("GET", "/api/v1/orders", self.cookie)[1]["orders"]:
            if time.monotonic() > LAST:
                problems.append(f"person {self.number} has orders that do not end")
                return
            try:
                cancels += 1
                web.send({"type": "order.mass_cancel", "v": 1, "id": "m"})
                until = time.monotonic() + 5
                while time.monotonic() < until and not web.closed:
                    message = web.receive(timeout=0.5)
                    if message is not None:
                        self.heard(message)
                        if message.get("exec_type") == "mass_cancel_done":
                            break
                if web.closed:
                    raise ConnectionError("closed")
            except OSError as error:
                # A gateway that is told to let go of an account ends its connections, and whoever
                # had one comes back, as a browser does. Not again and again.
                turned_away += 1
                say(f"person {self.number} comes back after {cancels} cancels with {len(left)} orders left ({error}): {self.standing()}")
                if turned_away > 5:
                    problems.append(f"person {self.number} is not let stay: {self.standing()}")
                    return
                web.close()
                time.sleep(1)
                web = self.open_tab()
            time.sleep(0.2)  # the record is a moment behind, and a client that asks too often is closed
        fills, before = {}, ""
        while before is not None:
            page = ask("GET", f"/api/v1/executions{'?before=' + before if before else ''}", self.cookie)[1]
            for one in page["executions"]:
                if one["exec_type"] == "trade":
                    fills[(one["trade_id"], one["order_id"])] = (
                        one["symbol"], one["side"], Decimal(one["last_price"]), one["last_quantity"],
                    )
            before = page.get("next")
        lost = {key: told for key, told in self.fills.items() if fills.get(key) != told}
        if lost:
            problems.append(f"person {self.number} was told of fills the record does not have: {lost}")
        cash, shares = self.start_cash, collections.Counter()
        for symbol, side, price, quantity in fills.values():
            cash += -price * quantity if side == "buy" else price * quantity
            shares[symbol] += quantity if side == "buy" else -quantity
        account = ask("GET", "/api/v1/account", self.cookie)[1]
        have = {one["symbol"]: one["quantity"] for one in account["positions"]}
        if Decimal(account["cash"]) != cash or have != {symbol: held for symbol, held in shares.items() if held}:
            problems.append(f"person {self.number} has {account['cash']} and {have}, not {cash} and {dict(shares)}")
        if self.away_since is not None and time.monotonic() - self.away_since > LONGEST or self.longest_away > LONGEST:
            still = time.monotonic() - self.away_since if self.away_since is not None else 0
            problems.append(f"could not trade for {max(still, self.longest_away):.0f} s, person {self.standing()}")
        web.close()


def gateways():
    """The names of the gateways that have somebody's connection, as any of them tells it. (Not
    who answers a request: the balancer sends each to whoever has the fewest connections.)"""
    nodes = ask("GET", "/api/v1/topology")[1]["nodes"]
    return {node["name"] for node in nodes if node["kind"] == "gateway" and node["web_connections"] > 0}


people = [Person(number) for number in range(PEOPLE)]
for person in people:
    person.start()
waiting_since = time.monotonic()
while time.monotonic() < LAST and ((seen := len(gateways())) < 2 or not all(person.accepted > 3 for person in people)):
    if time.monotonic() - waiting_since > 20:
        # What a test that gives up here has to go by.
        waiting_since = time.monotonic()
        say(f"not yet: {seen} gateways have them; " + "; ".join(person.standing() for person in people))
    time.sleep(0.5)
say("trading")
for person in people:
    person.join()
time.sleep(1)
for person in people:
    person.settle()
fills = sum(len(person.fills) for person in people)
if fills < 20:
    problems.append(f"only {fills} fills")
waits = ", ".join(f"{person.longest_away:.1f}" for person in people)
say(f"{PEOPLE} people were told of {fills} fills; the longest each could not trade: {waits} s")
if problems:
    sys.exit("\n".join(problems[:20]))

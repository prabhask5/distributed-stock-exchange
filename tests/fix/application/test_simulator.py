"""§ Simulator, against the real exchange: a gateway with `DSE_SIM=on` makes a market in every
symbol with bots of their own accounts, a person can trade with them, and they are not on the
leaderboard."""

import json
import sqlite3
import time
import urllib.error
import urllib.request

import pytest

from conftest import ORIGIN, Exchange
from wsclient import WebSocket

FIRMS = ["auctions", "contrarian", "maker-1", "maker-2", "maker-3", "momentum", "noise", "pairs", "steady", "taker"] + [
    f"fund-{name}"
    for name in ("activist", "blocks", "cautious", "giant", "growth", "index", "leveraged", "machine", "macro", "news",
                 "short", "speed", "takeovers", "value")
]
BOTS = sorted(FIRMS + [f"small-{number:03}" for number in range(1, 121)])


@pytest.fixture(scope="module")
def exchange():
    made = Exchange(gateway_settings={"DSE_SIM": "on", "DSE_SIM_SEED": "7"})
    yield made
    made.stop()


def get(exchange, path, cookie=None):
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}{path}", headers={"Cookie": cookie} if cookie else {}
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        return json.loads(answer.read())


def book(exchange, symbol, seconds=30):
    """The book of `symbol` once both sides have something, as a client sees it."""
    web = WebSocket(exchange.http_ports[0], {"Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "b", "channels": [f"book:{symbol}"]})
    sides = {"bids": {}, "asks": {}}
    deadline = time.monotonic() + seconds
    try:
        while time.monotonic() < deadline:
            message = web.receive(timeout=2)
            if message is None or message.get("type") not in ("book.snapshot", "book.update"):
                continue
            for side in ("bids", "asks"):
                if message["type"] == "book.snapshot":
                    sides[side] = {}
                for level in message[side]:
                    if level["quantity"] == 0:
                        sides[side].pop(level["price"], None)
                    else:
                        sides[side][level["price"]] = level["quantity"]
            if sides["bids"] and sides["asks"]:
                return sides
        return sides
    finally:
        web.close()


def test_every_symbol_is_two_sided_and_the_bots_trade(exchange):
    for symbol in ("TESTA", "TESTB"):
        sides = book(exchange, symbol)
        assert sides["bids"] and sides["asks"], (symbol, sides)
        best_bid = max(float(price) for price in sides["bids"])
        best_ask = min(float(price) for price in sides["asks"])
        assert best_bid < best_ask, (symbol, best_bid, best_ask)
        # Near where the symbol was listed: the bots start from the reference price.
        reference = {"TESTA": 100.0, "TESTB": 20.0}[symbol]
        assert abs((best_bid + best_ask) / 2 / reference - 1) < 0.1, (symbol, best_bid, best_ask)
    # The noise traders cross the spread: there are prints.
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline and not get(exchange, "/api/v1/trades?symbol=TESTA")["trades"]:
        time.sleep(0.5)
    assert get(exchange, "/api/v1/trades?symbol=TESTA")["trades"]


def test_the_bots_are_accounts_of_their_own_kind(exchange):
    book(exchange, "TESTA")
    with sqlite3.connect(f"file:{exchange.directory / 'data' / 'dse.db'}?mode=ro", uri=True) as database:
        bots = database.execute("SELECT display_name FROM accounts WHERE kind = 'bot' ORDER BY display_name").fetchall()
    assert [name for (name,) in bots] == BOTS


def test_a_person_trades_with_them_and_they_are_not_on_the_leaderboard(exchange):
    sides = book(exchange, "TESTB")
    best_ask = min(sides["asks"], key=float)
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        cookie = answer.headers["Set-Cookie"].split(";")[0]
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    # A buy a little above the best offer, now: a bot sells.
    price = f"{float(best_ask) + 0.05:.2f}"
    web.send(
        {
            "type": "order.new",
            "v": 1,
            "id": "o1",
            "symbol": "TESTB",
            "side": "buy",
            "order_type": "limit",
            "time_in_force": "ioc",
            "quantity": 100,
            "price": price,
        }
    )
    trade = web.until(lambda message: message["type"] == "exec" and message["exec_type"] == "trade", timeout=10)
    assert trade is not None and trade["last_quantity"] > 0, trade
    web.close()

    # The leaderboard has the person and no bot, though the bots trade all the time.
    deadline = time.monotonic() + 30
    board = get(exchange, "/api/v1/leaderboard?period=all", cookie)
    while "own" not in board and time.monotonic() < deadline:
        time.sleep(1)
        board = get(exchange, "/api/v1/leaderboard?period=all", cookie)
    assert "own" in board, board
    assert all(row["kind"] != "bot" for row in board["rows"])
    assert all(row["name"] not in BOTS for row in board["rows"])


def test_the_firms_are_told_with_what_they_did_and_a_person_against_them(exchange):
    book(exchange, "TESTA")
    deadline = time.monotonic() + 60
    firms = {"firms": [], "trades": 0}
    while time.monotonic() < deadline and not (firms["firms"] and firms["trades"]):
        time.sleep(1)
        try:
            firms = get(exchange, "/api/v1/firms")
        except urllib.error.HTTPError as refused:
            assert refused.code == 503, refused  # it has yet to be told of them
    assert len(firms["firms"]) == len(FIRMS), firms
    assert firms["trades"] > 0 and "spread_percent" in firms, firms
    makers = [firm for firm in firms["firms"] if firm["kind"] == "market_maker"]
    assert sum(maker["trades"] for maker in makers) > 0 and all(maker["open_orders"] > 0 for maker in makers), makers
    # What they bought and sold is told when the day is over, and this one goes on.
    assert all(firm["last_day"] == [] and firm["last_day_largest"] == [] for firm in firms["firms"]), firms

    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        cookie = answer.headers["Set-Cookie"].split(";")[0]
    assert get(exchange, "/api/v1/firms/results", cookie)["own"] == {"firms": []}
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    order = {"type": "order.new", "v": 1, "id": "o1", "symbol": "TESTA", "side": "buy", "order_type": "market"}
    web.send({**order, "time_in_force": "ioc", "quantity": 100})
    assert web.until(lambda message: message["type"] == "exec" and message["exec_type"] == "trade", timeout=10)
    deadline = time.monotonic() + 40
    results = get(exchange, "/api/v1/firms/results", cookie)
    while time.monotonic() < deadline and "standing" not in results["own"]:
        time.sleep(1)
        results = get(exchange, "/api/v1/firms/results", cookie)
    assert sum(firm["trades"] for firm in results["own"]["firms"]) >= 1, results
    assert results["people"] >= 1, results

    # And the floor, live: a second at a time, each once.
    web.send({"type": "subscribe", "v": 1, "id": "f", "channels": ["floor", "floor:*"]})
    snapshot = web.until(lambda message: message["type"] == "floor.snapshot", timeout=10)
    # Each firm, the small traders together, and people.
    assert len(snapshot["sides"]) == len(FIRMS) + 2, snapshot
    assert sum(sum(side["trades"]) for side in snapshot["sides"]) > 0, snapshot
    seconds = [web.until(lambda message: message["type"] == "floor.update", timeout=5)["time"] for _ in range(3)]
    assert len(set(seconds)) == 3 and seconds == sorted(seconds), seconds
    web.close()


def test_the_world_goes_on_by_the_second_and_who_moved_a_price_is_told(exchange):
    book(exchange, "TESTA")
    web = WebSocket(exchange.http_ports[0], {"Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "w", "channels": ["world", "world:trades"]})
    snapshot = web.until(lambda message: message["type"] == "world.snapshot", timeout=10)
    assert float(snapshot["index"]["value"]) > 0, snapshot
    seconds = [web.until(lambda message: message["type"] == "world.update", timeout=5) for _ in range(5)]
    assert [each["time"] for each in seconds] == sorted({each["time"] for each in seconds}), seconds
    assert sum(each["trades"] for each in seconds) > 0, seconds
    moves = web.until(lambda message: message["type"] == "world.trades" and message["moves"], timeout=10)
    assert all(move["trades"] > 0 for move in moves["moves"]), moves
    web.close()

    movers = get(exchange, "/api/v1/movers?symbol=TESTA&seconds=60")
    assert movers["buyers"] and movers["sellers"], movers
    traders = {trader["id"]: trader for trader in get(exchange, "/api/v1/traders")["traders"]}
    assert len(traders) == len(BOTS), len(traders)
    assert sum(trader["small"] for trader in traders.values()) == 120
    page = get(exchange, "/api/v1/traders/one?id=halden-pryce")
    assert page["trader"]["name"] == "Halden Pryce" and page["last_day"] == [], page
    # What it has made over time begins once it has been worked out: within a minute.
    deadline = time.monotonic() + 75
    while time.monotonic() < deadline and not page["history"]:
        time.sleep(2)
        page = get(exchange, "/api/v1/traders/one?id=halden-pryce")
    assert page["history"], page
    deadline = time.monotonic() + 75
    while time.monotonic() < deadline and not get(exchange, "/api/v1/exchange/history")["days"]:
        time.sleep(2)
    assert get(exchange, "/api/v1/exchange/history")["days"]

"""§ Simulator, against the real exchange: a gateway with `DSE_SIM=on` makes a market in every
symbol with bots of their own accounts, a person can trade with them, and they are not on the
leaderboard."""

import json
import sqlite3
import time
import urllib.request

import pytest

from conftest import ORIGIN, Exchange
from wsclient import WebSocket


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
    assert [name for (name,) in bots] == ["maker-1", "maker-2", "maker-3", "momentum", "noise", "taker"]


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
    assert all(row["name"] not in ("maker-1", "maker-2", "maker-3", "noise", "taker", "momentum") for row in board["rows"])

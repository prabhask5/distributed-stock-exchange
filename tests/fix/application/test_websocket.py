"""§ Web API: the WebSocket's public market data, against the real exchange: what FIX clients
do to a book is what a WebSocket client that subscribed is told."""

import json
import time
import urllib.request

import pytest

from conftest import Exchange
from fixclient import has, short_day
from wsclient import WebSocket


@pytest.fixture(scope="module")
def exchange():
    """An exchange of this module's own: what it says of a book is said of a book nothing
    else has traded in."""
    made = Exchange()
    yield made
    made.stop()


def order(client_id, side, price, quantity=10):
    return [(11, client_id), (55, "TESTB"), (54, side), (38, quantity), (40, 2), (44, price), (59, 1)]


def test_a_ping_is_answered_and_a_message_that_is_none_is_said_to_be(exchange):
    web = WebSocket(exchange.http_ports[0])
    assert web.status == 101
    web.send({"type": "ping", "v": 1, "id": "p1"})
    # It names the gateway, by the name the topology has for the one that answers.
    with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/topology", timeout=10) as answer:
        nodes = json.loads(answer.read())["nodes"]
    own = next(node["name"] for node in nodes if node.get("self"))
    assert web.receive() == {"type": "pong", "v": 1, "id": "p1", "gateway": own}
    web.send("not json")
    refused = web.receive()
    assert (refused["type"], refused["code"]) == ("error", "bad_message")
    web.send({"type": "order.cancel", "v": 1, "id": "c1", "client_id": "x"})
    assert web.receive() == {"type": "error", "v": 1, "id": "c1", "code": "not_signed_in", "text": "not signed in"}
    web.close()


def test_a_book_subscription_is_a_snapshot_and_then_every_change_in_order(exchange):
    web = WebSocket(exchange.http_ports[0])
    web.send(
        {
            "type": "subscribe",
            "v": 1,
            "id": "s1",
            "channels": ["book:TESTB:5", "trades:TESTB", "stats:TESTB", "candles:TESTB:3600"],
        }
    )
    assert web.receive() == {"type": "ack", "v": 1, "id": "s1"}
    snapshot = web.until(lambda message: message["type"] == "book.snapshot")
    assert snapshot["symbol"] == "TESTB"
    seq = snapshot["seq"]
    stats = web.until(lambda message: message["type"] == "stats")
    assert stats["previous_close"] == "20.00" and "last" not in stats

    buyer = exchange.session(exchange.trader())
    seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
    buyer.send("D", order("ws-b1", 1, "19.90"))
    has(buyer.told(), {35: "8", 150: "0"})
    update = web.until(lambda message: message["type"] == "book.update")
    assert update == {
        "type": "book.update",
        "v": 1,
        "symbol": "TESTB",
        "seq": seq + 1,
        "bids": [{"price": "19.90", "quantity": 10, "orders": 1}],
        "asks": [],
    }

    # A sale into it: the level goes, and the print and the day's figures are told.
    seller.send("D", order("ws-s1", 2, "19.90"))
    has(seller.told(), {35: "8", 150: "0"})
    seen = []
    while not {"book.update", "trade", "stats", "candle"} <= {message["type"] for message in seen}:
        message = web.receive()
        assert message is not None, seen
        seen.append(message)
    by_type = {message["type"]: message for message in seen}
    assert by_type["book.update"]["seq"] == seq + 2
    assert by_type["book.update"]["bids"] == [{"price": "19.90", "quantity": 0, "orders": 0}]
    trade = by_type["trade"]
    assert (trade["price"], trade["quantity"], trade["aggressor"], trade["condition"]) == ("19.90", 10, "sell", "regular")
    assert trade["time"].endswith("Z") and len(trade["time"]) == 27
    assert by_type["stats"]["last"] == "19.90" and by_type["stats"]["volume"] == 10
    # The hour's candle begins with the print, at the hour.
    candle = by_type["candle"]
    assert (candle["symbol"], candle["interval"], candle["volume"]) == ("TESTB", 3600, 10)
    assert candle["open"] == candle["high"] == candle["low"] == candle["close"] == "19.90"
    assert candle["time"].endswith(":00:00.000000Z") and candle["time"][:13] == trade["time"][:13]

    # A second client, now: the book as it is, at the number the first has reached.
    late = WebSocket(exchange.http_ports[0])
    late.send({"type": "subscribe", "v": 1, "id": "s2", "channels": ["book:TESTB"]})
    assert late.receive()["type"] == "ack"
    now = late.receive()
    assert (now["type"], now["seq"], now["bids"]) == ("book.snapshot", seq + 2, [])
    for client in (web, late, buyer, seller):
        client.close()


def test_a_channel_there_is_not_is_refused(exchange):
    web = WebSocket(exchange.http_ports[0])
    web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["book:NOSUCH"]})
    assert web.receive() == {
        "type": "error",
        "v": 1,
        "id": "s1",
        "code": "unknown_channel",
        "text": "there is no channel book:NOSUCH",
    }
    web.close()


def phases(web):
    """The next word of a phase."""
    return web.until(lambda message: message["type"] == "phase", timeout=120)


def test_a_phase_is_told_at_once_and_a_symbol_that_is_paused_and_the_market_when_it_goes_on():
    """A day of two to four minutes: a limit state is a tenth of a second and a pause two."""

    def listed(path):
        with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/{path}", timeout=10) as answer:
            return json.loads(answer.read())[path]

    def follow():
        web = WebSocket(exchange.http_ports[0])
        web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["market:main"]})
        assert web.receive()["type"] == "ack"
        return web

    exchange = Exchange(continuous=short_day(120))
    try:
        # The gateway came in the middle of the phase: nobody told it when that ends but the schedule.
        web = follow()
        now = phases(web)
        until = now.pop("until")
        assert now == {"type": "phase", "v": 1, "market": "main", "phase": "continuous"}
        # An offer at the lower band, and nobody who buys: the symbol is paused by itself.
        # (What is listed is known at once, its bands when its engine has been heard.)
        deadline = time.monotonic() + 10
        band = None
        while band is None and time.monotonic() < deadline:
            time.sleep(0.1)
            band = {one["symbol"]: one.get("lower_band") for one in listed("instruments")}["TESTB"]
        seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
        seller.send("D", order("ws-band", 2, band))
        paused = phases(web)
        assert (paused["symbol"], paused["phase"]) == ("TESTB", "paused") and paused["until"] < until
        # Its order goes with it: nothing holds the symbol when it opens again.
        seller.close()
        late = follow()
        assert phases(late) == {"type": "phase", "v": 1, "market": "main", "phase": "continuous", "until": until}
        held_back = phases(late)
        assert held_back == paused or held_back["phase"] != "paused"  # when it came after the pause
        late.close()
        again = phases(web)
        assert (again["symbol"], again["phase"], again["until"]) == ("TESTB", "continuous", until)
        # The list is made anew twice a second.
        deadline = time.monotonic() + 5
        while any(one["phase"] != "continuous" for one in listed("instruments")):
            assert time.monotonic() < deadline
            time.sleep(0.1)
        # The market goes on in its day, all of it.
        last = phases(web)
        assert "symbol" not in last and last["phase"] == "closing_call" and last["until"] > until
        web.close()
    finally:
        exchange.stop()

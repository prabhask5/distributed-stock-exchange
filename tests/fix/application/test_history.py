"""§ Web API: the history endpoints, against the real data service: what was traded is in the
candles and the prints, an account reads its own orders and executions, and the leaderboard
is there for anyone."""

import json
import time
import urllib.error
import urllib.request

import pytest

from conftest import ORIGIN, Exchange
from fixclient import has
from wsclient import WebSocket


@pytest.fixture(scope="module")
def exchange():
    """An exchange of this module's own: its history is what this module traded."""
    made = Exchange()
    yield made
    made.stop()


def get(exchange, path, cookie=None):
    headers = {"Cookie": cookie} if cookie else {}
    request = urllib.request.Request(f"http://127.0.0.1:{exchange.http_ports[0]}{path}", headers=headers)
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def eventually(question, wanted, seconds=15):
    """What `question` answers once `wanted` holds of it: the data service writes in batches."""
    deadline = time.monotonic() + seconds
    while True:
        answer = question()
        if wanted(answer) or time.monotonic() > deadline:
            return answer
        time.sleep(0.1)


@pytest.fixture(scope="module")
def traded(exchange):
    """A guest that bought 10 TESTB at 20.00 and then 5 at 20.10 from a FIX trader, and has a
    buy of 7 at 18.00 open; its session cookie."""
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        cookie = answer.headers["Set-Cookie"].split(";")[0]
    seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
    seller.send("D", [(11, "h1"), (55, "TESTB"), (54, 2), (38, 10), (40, 2), (44, "20.00"), (59, 0)])
    has(seller.told(), {35: "8", 150: "0"})
    seller.send("D", [(11, "h2"), (55, "TESTB"), (54, 2), (38, 5), (40, 2), (44, "20.10"), (59, 0)])
    has(seller.told(), {35: "8", 150: "0"})
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    for number, (quantity, price) in enumerate([(10, "20.00"), (5, "20.10"), (7, "18.00")]):
        web.send(
            {
                "type": "order.new",
                "v": 1,
                "id": f"o{number}",
                "symbol": "TESTB",
                "side": "buy",
                "order_type": "limit",
                "time_in_force": "day",
                "quantity": quantity,
                "price": price,
            }
        )
        kind = "accepted" if price == "18.00" else "trade"
        assert web.until(lambda message: message["type"] == "exec" and message["exec_type"] == kind) is not None
    yield cookie
    web.close()
    seller.close()


def test_what_traded_is_in_the_prints_and_the_candles(exchange, traded):
    status, body = eventually(
        lambda: get(exchange, "/api/v1/trades?symbol=TESTB"), lambda answer: len(answer[1].get("trades", [])) == 2
    )
    assert status == 200
    newest, oldest = body["trades"]
    assert (newest["price"], newest["quantity"]) == ("20.10", 5)
    assert (oldest["price"], oldest["quantity"], oldest["aggressor"], oldest["condition"]) == (
        "20.00",
        10,
        "buy",
        "regular",
    )
    assert int(newest["trade_id"]) > int(oldest["trade_id"]) and "next" not in body

    # An hour's candle has both prints, whichever second each fell in.
    status, body = get(exchange, "/api/v1/candles?symbol=TESTB&interval=3600")
    assert status == 200 and (body["symbol"], body["interval"]) == ("TESTB", 3600)
    volume = sum(candle["volume"] for candle in body["candles"])
    assert volume == 15
    assert body["candles"][0]["close"] == "20.10" and body["candles"][-1]["open"] == "20.00"
    assert body["candles"][0]["time"].endswith("Z")
    # So has the trading day's.
    status, body = get(exchange, "/api/v1/candles?symbol=TESTB&interval=86400")
    assert status == 200 and sum(day["volume"] for day in body["candles"]) == 15, body
    assert body["candles"][0]["close"] == "20.10" and body["candles"][-1]["open"] == "20.00"
    # A window that ended before any of it has none; another symbol has none either.
    assert get(exchange, "/api/v1/candles?symbol=TESTB&to=2020-01-01T00:00:00Z")[1]["candles"] == []
    assert get(exchange, "/api/v1/trades?symbol=TESTA")[1]["trades"] == []
    assert get(exchange, "/api/v1/candles?symbol=TESTB&interval=7")[0] == 400
    assert get(exchange, "/api/v1/candles")[0] == 400


def test_an_account_reads_its_own_orders_and_executions(exchange, traded):
    assert get(exchange, "/api/v1/orders")[0] == 401
    assert get(exchange, "/api/v1/executions")[0] == 401
    status, body = eventually(
        lambda: get(exchange, "/api/v1/executions", traded), lambda answer: len(answer[1].get("executions", [])) == 5
    )
    assert status == 200
    kinds = [report["exec_type"] for report in body["executions"]]
    assert sorted(kinds) == ["accepted", "accepted", "accepted", "trade", "trade"]
    assert kinds[0] == "accepted" and body["executions"][0]["price"] == "18.00", "newest first"
    trade = next(report for report in body["executions"] if report["exec_type"] == "trade")
    assert trade["exec_id"].startswith("E1-") and int(trade["trade_id"]) > 0
    assert "client_id" not in trade

    status, body = eventually(
        lambda: get(exchange, "/api/v1/orders", traded), lambda answer: len(answer[1].get("orders", [])) == 1
    )
    assert status == 200
    (resting,) = body["orders"]
    assert (resting["status"], resting["price"], resting["leaves"], resting["symbol"]) == ("open", "18.00", 7, "TESTB")
    everything = get(exchange, "/api/v1/orders?status=all", traded)[1]["orders"]
    assert sorted(order["status"] for order in everything) == ["filled", "filled", "open"]
    assert get(exchange, "/api/v1/orders?status=all&symbol=TESTA", traded)[1]["orders"] == []


def test_what_the_shares_cost_is_the_same_from_the_data_service_and_from_the_gateway(exchange, traded):
    # 10 at 20.00 and 5 at 20.10: 300.50 for 15, which is 20.0333 a share.
    status, account = eventually(
        lambda: get(exchange, "/api/v1/account", traded),
        lambda answer: answer[1].get("positions") and answer[1]["positions"][0]["quantity"] == 15,
    )
    assert status == 200
    assert account["positions"] == [{"symbol": "TESTB", "quantity": 15, "reserved": 0, "average_cost": "20.0333"}]
    # The gateway that holds the account says the same on the WebSocket, from the fills it saw.
    web = WebSocket(exchange.http_ports[0], {"Cookie": traded, "Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
    assert web.receive()["type"] == "ack"
    assert web.receive()["positions"] == [{"symbol": "TESTB", "quantity": 15, "reserved": 0, "average_cost": "20.0333"}]
    web.close()


def test_the_leaderboard_is_anyones_and_tells_a_guest_its_own_place(exchange, traded):
    # Worked out every ten seconds: the guest is on it once it has been since the trades.
    status, body = eventually(
        lambda: get(exchange, "/api/v1/leaderboard?period=all", traded),
        lambda answer: "own" in answer[1],
        seconds=30,
    )
    assert status == 200 and body["period"] == "all"
    own = body["own"]
    assert own["kind"] == "guest" and own["rank"] >= 1 and own in body["rows"]
    assert body["accounts"] >= 1 and body["computed_at"].endswith("Z")
    assert "." in own["return_percent"] and "." in own["equity"]
    # Without a session: the same board, and nobody's own row.
    status, body = get(exchange, "/api/v1/leaderboard")
    assert status == 200 and body["period"] == "day" and "own" not in body

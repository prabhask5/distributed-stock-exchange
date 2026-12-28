"""§ Topology: any number of gateways, engines and markets, found over DDS, in
whatever order they start. Each test here starts an exchange of its own."""

import itertools
import json
import sqlite3
import time
import urllib.error
import urllib.request

import pytest

from conftest import ORIGIN, PASSWORD, Exchange
from fixclient import has
from wsclient import WebSocket

MARKETS = {
    "main": {"MAINA": "100.00"},
    "growth": {"GROWA": "50.00"},
    "micro": {"MICRA": "5.00"},
}


def test_two_gateways_and_three_engines_each_with_a_market_trade_every_market():
    exchange = Exchange(markets=MARKETS, engines=("main", "growth", "micro"), gateways=3)
    try:
        shares = {symbol: 1000 for symbols in MARKETS.values() for symbol in symbols}
        first_seller = exchange.session(exchange.trader(shares), gateway=0)
        second_seller = exchange.session(exchange.trader(shares), gateway=1)
        first_buyer = exchange.session(exchange.trader(), gateway=0)
        second_buyer = exchange.session(exchange.trader(), gateway=1)
        number = 0
        for market, symbols in enumerate(MARKETS.values(), start=1):
            for symbol, price in symbols.items():
                # In every market: a seller at each gateway, bought from at the other gateway
                # and at its own.
                for seller, buyer in (
                    (first_seller, second_buyer),
                    (second_seller, first_buyer),
                    (first_seller, first_buyer),
                ):
                    number += 1
                    seller.send(
                        "D", [(11, f"sell-{number}"), (55, symbol), (54, 2), (38, 10), (40, 2), (44, price)]
                    )
                    has(seller.told(), {150: "0", 55: symbol, 11: f"sell-{number}"})
                    buyer.send(
                        "D", [(11, f"buy-{number}"), (55, symbol), (54, 1), (38, 10), (40, 2), (44, price), (59, 3)]
                    )
                    has(buyer.told(), {150: "0", 55: symbol})
                    bought = buyer.told()
                    has(bought, {150: "F", 39: "2", 55: symbol, 32: "10", 31: price, 11: f"buy-{number}"})
                    sold = seller.told()
                    has(sold, {150: "F", 39: "2", 55: symbol, 32: "10", 31: price, 11: f"sell-{number}"})
                    assert sold[880] == bought[880]
                    # The market's own engine made it: executions are numbered by market.
                    assert sold[17].startswith(f"E{market}-") and bought[17].startswith(f"E{market}-")
        # The three engines' acknowledgements are timed, and every gateway says the same of them, the
        # third too, which has sent no order (§ Web API, the topology): behind a load balancer the
        # terminal asks another one each time.
        def engine_times(port):
            with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/v1/topology", timeout=10) as answer:
                nodes = json.loads(answer.read())["nodes"]
            return [
                (node["name"], node.get("ack_p50_us"), node.get("ack_p99_us"))
                for node in nodes
                if node["kind"] == "engine"
            ]

        deadline = time.monotonic() + 15
        while True:
            said = [engine_times(port) for port in exchange.http_ports]
            if len(said[0]) == 3 and said[0] == said[1] == said[2] and all(p99 for _, _, p99 in said[0]):
                break
            assert time.monotonic() < deadline, said
            time.sleep(0.3)
        assert all(0 < p50 <= p99 < 5_000_000 for _, p50, p99 in said[0]), said[0]
        # A mass cancel of everything goes to every market the account has orders in, and is
        # answered once, with what the three engines cancelled between them.
        for number, symbols in enumerate(MARKETS.values(), start=1):
            for symbol, price in symbols.items():
                first_seller.send(
                    "D", [(11, f"rest-{number}"), (55, symbol), (54, 2), (38, 5), (40, 2), (44, price)]
                )
                has(first_seller.told(), {150: "0", 11: f"rest-{number}"})
        first_seller.send("q", [(11, "everything"), (530, 7)])
        told = [first_seller.told() for _ in range(4)]
        assert sorted(m[11] for m in told if m[35] == "8") == ["rest-1", "rest-2", "rest-3"], told
        reports = [m for m in told if m[35] == "r"]
        assert len(reports) == 1, told
        has(reports[0], {11: "everything", 530: "7", 531: "7", 533: "3"})
        first_seller.send("1", [(112, "no-second-report")])
        has(first_seller.receive(), {35: "0", 112: "no-second-report"})
        for client in (first_seller, second_seller, first_buyer, second_buyer):
            client.close()
    finally:
        exchange.stop()


def guest(exchange):
    """A new guest account's session cookie, which every gateway takes."""
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        return answer.headers["Set-Cookie"].split(";")[0]


def trading(exchange, cookie, gateway):
    """A connection of the cookie's account at one of the gateways, once it trades."""
    web = WebSocket(exchange.http_ports[gateway], {"Cookie": cookie, "Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
    account = web.until(lambda message: message["type"] == "account", timeout=40)
    assert account is not None
    return web, account


def test_an_account_goes_on_when_the_gateway_that_has_it_is_gone():
    exchange = Exchange(gateways=2)
    try:
        cookie = guest(exchange)
        first, _ = trading(exchange, cookie, gateway=0)
        second, _ = trading(exchange, cookie, gateway=1)
        second.send(
            {"type": "order.new", "v": 1, "id": "o1", "symbol": "TESTB", "side": "buy", "order_type": "limit",
             "time_in_force": "day", "quantity": 10, "price": "17.00"}
        )
        order = second.until(lambda message: message.get("exec_type") == "accepted")["order_id"]
        process = exchange.started["gateway-0"][0]
        process.kill()
        process.wait(timeout=10)
        exchange.processes.remove(process)
        # The other finds out by its silence, and says so to the client it served through it.
        kicked = second.until(lambda message: message["type"] == "kick", timeout=20)
        assert kicked == {"type": "kick", "v": 1, "reason": "reconnect"}
        # Which comes back, and has its account once the dead gateway's lease has run out.
        again, account = trading(exchange, cookie, gateway=1)
        assert account["buying_power"] == "99830.00"
        again.send({"type": "order.cancel", "v": 1, "id": "o2", "order_id": order})
        canceled = again.until(lambda message: message.get("exec_type") == "canceled")
        assert canceled["order_id"] == order
        assert again.until(lambda message: message["type"] == "account")["buying_power"] == "100000.00"
        again.close()
    finally:
        exchange.stop()


def test_a_gateway_that_is_stopped_gives_its_accounts_to_the_others_at_once():
    exchange = Exchange(gateways=2)
    try:
        cookie = guest(exchange)
        first, _ = trading(exchange, cookie, gateway=0)
        second, _ = trading(exchange, cookie, gateway=1)
        process = exchange.started["gateway-0"][0]
        process.terminate()
        assert second.until(lambda message: message["type"] == "kick", timeout=20)["reason"] == "reconnect"
        assert first.until(lambda message: message["type"] == "kick", timeout=20)["reason"] == "reconnect"
        began = time.monotonic()
        again, _ = trading(exchange, cookie, gateway=1)
        assert time.monotonic() - began < 5, "its lease was given back, not left to run out"
        again.close()
        process.wait(timeout=20)
        exchange.processes.remove(process)
    finally:
        exchange.stop()


def test_a_fix_credential_has_one_session_over_all_gateways():
    exchange = Exchange(gateways=2)
    try:
        sender = exchange.trader({"TESTA": 100})
        first = exchange.session(sender, gateway=0)
        twice = exchange.connect(sender, gateway=1)
        twice.logon(PASSWORD, 30)
        has(twice.receive(), {35: "5", 58: "already logged on"})
        twice.close()
        first.close()
        deadline = time.monotonic() + 10
        while True:  # the first gateway sees it go
            again = exchange.connect(sender, gateway=1)
            again.logon(PASSWORD, 30)
            answer = again.receive()
            if answer is not None and answer[35] == "A":
                break
            again.close()
            assert time.monotonic() < deadline, answer
            time.sleep(0.2)
        again.send("D", [(11, "s-1"), (55, "TESTA"), (54, 2), (38, 10), (40, 2), (44, "100")])
        has(again.told(), {150: "0"})
        again.close()
    finally:
        exchange.stop()


def bids(exchange, gateway, seconds):
    """How often the best levels of TESTA changed, as a client of that gateway sees it."""
    web = WebSocket(exchange.http_ports[gateway], {"Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "b", "channels": ["book:TESTA"]})
    deadline = time.monotonic() + seconds
    updates = 0
    while time.monotonic() < deadline:
        message = web.receive(timeout=1)
        updates += message is not None and message["type"] == "book.update"
    web.close()
    return updates


def test_the_market_makers_run_on_one_gateway_and_move_to_another_when_it_is_gone():
    """`DSE_SIM=on` on every gateway: one of them runs the bots, and which is nobody's to choose."""
    exchange = Exchange(gateways=2, gateway_settings={"DSE_SIM": "on", "DSE_SIM_SEED": "7"})
    try:
        deadline = time.monotonic() + 40
        while not bids(exchange, 0, 2):
            assert time.monotonic() < deadline, exchange.logs()
        # The second gateway trades nothing of its own: the six bots' accounts are on the first or
        # on the second, all of them.
        with sqlite3.connect(f"file:{exchange.directory / 'data' / 'dse.db'}?mode=ro", uri=True) as database:
            holders = database.execute(
                "SELECT gateway_id, count(*) FROM leases JOIN accounts USING (account_id)"
                " WHERE kind = 'bot' GROUP BY gateway_id"
            ).fetchall()
        assert [count for _, count in holders] == [6], holders
        # Whichever has them is killed: the other makes the market from then on.
        for number in (0, 1):
            process = exchange.started[f"gateway-{number}"][0]
            process.kill()
            process.wait(timeout=10)
            exchange.processes.remove(process)
            other = 1 - number
            deadline = time.monotonic() + 40
            while not bids(exchange, other, 2):
                assert time.monotonic() < deadline, exchange.logs()
            if number == 0:
                exchange.start(*[exchange.started["gateway-0"][1], "gateway-0"], **exchange.started["gateway-0"][2])
                deadline = time.monotonic() + 30
                while not exchange.is_ready():
                    assert time.monotonic() < deadline, exchange.logs()
                    time.sleep(0.2)
    finally:
        exchange.stop()


@pytest.mark.parametrize(
    "order", list(itertools.permutations(("data", "engine", "gateway"))), ids="-".join
)
def test_the_components_start_in_any_order_and_an_order_trades(order):
    exchange = Exchange(order=order)
    try:
        seller = exchange.session(exchange.trader({"TESTA": 100}))
        buyer = exchange.session(exchange.trader())
        seller.send("D", [(11, "s-1"), (55, "TESTA"), (54, 2), (38, 10), (40, 2), (44, "100")])
        has(seller.told(), {150: "0"})
        buyer.send("D", [(11, "b-1"), (55, "TESTA"), (54, 1), (38, 10), (40, 2), (44, "100"), (59, 3)])
        has(buyer.told(), {150: "0"})
        has(buyer.told(), {150: "F", 39: "2", 32: "10"})
        has(seller.told(), {150: "F", 39: "2", 32: "10"})
        seller.close()
        buyer.close()
    finally:
        exchange.stop()


def test_a_gateway_lists_nothing_before_it_knows_all_that_is_listed():
    exchange = Exchange(markets=MARKETS)

    def ask(path):
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}{path}", timeout=5) as answer:
                return answer.status, answer.read()
        except urllib.error.HTTPError as refused:
            return refused.code, refused.read()
        except OSError:
            return 0, b""

    try:
        exchange.end("data-service")
        exchange.end("gateway-0")
        _, binary, settings, _ = exchange.started["gateway-0"]
        exchange.start(binary, "gateway-0", **settings)
        # Alone it is not ready, and says so instead of showing a market with nothing in it.
        deadline = time.monotonic() + 10
        while ask("/api/v1/status")[0] == 0:
            assert time.monotonic() < deadline
            time.sleep(0.05)
        for _ in range(20):
            assert ask("/api/v1/status")[0] == 503
            for path in ("/api/v1/instruments", "/api/v1/markets"):
                status, body = ask(path)
                assert (status, json.loads(body)["error"]) == (503, "starting")
            time.sleep(0.1)
        # The first list it gives is the whole one, and it is there when the gateway is ready.
        _, binary, settings, _ = exchange.started["data-service"]
        exchange.start(binary, "data-service", **settings)
        deadline = time.monotonic() + 60
        while ask("/api/v1/status")[0] != 200:
            assert time.monotonic() < deadline
            status, body = ask("/api/v1/instruments")
            assert status == 503 or len(json.loads(body)["instruments"]) == 3
            time.sleep(0.01)
        assert len(json.loads(ask("/api/v1/instruments")[1])["instruments"]) == 3
        assert len(json.loads(ask("/api/v1/markets")[1])["markets"]) == 3
    finally:
        exchange.stop()

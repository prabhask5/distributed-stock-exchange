"""Spec 02: any number of gateways, engines and markets, found over DDS, in
whatever order they start. Each test here starts an exchange of its own."""

import itertools
import json
import time
import urllib.request

import pytest

from conftest import Exchange
from fixclient import has

MARKETS = {
    "main": {"MAINA": "100.00"},
    "growth": {"GROWA": "50.00"},
    "micro": {"MICRA": "5.00"},
}


def test_two_gateways_and_three_engines_each_with_a_market_trade_every_market():
    exchange = Exchange(markets=MARKETS, engines=("main", "growth", "micro"), gateways=2)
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
        # Each gateway has timed the three engines' acknowledgements (spec 08, the topology).
        for port in exchange.http_ports:
            deadline = time.monotonic() + 10
            while True:
                with urllib.request.urlopen(f"http://127.0.0.1:{port}/api/v1/topology", timeout=10) as answer:
                    engines = [node for node in json.loads(answer.read())["nodes"] if node["kind"] == "engine"]
                if len(engines) == 3 and all("ack_p99_us" in engine for engine in engines):
                    break
                assert time.monotonic() < deadline, engines
                time.sleep(0.3)
            assert all(0 < engine["ack_p50_us"] <= engine["ack_p99_us"] < 5_000_000 for engine in engines), engines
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

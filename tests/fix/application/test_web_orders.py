"""§ Web API: a web client trades over the WebSocket, against the real exchange: a guest's
connection is a session of its account, its orders go where a FIX session's go, and what
becomes of them is told as `exec` and in `account`."""

import json
import urllib.request

import pytest

from conftest import ORIGIN, Exchange
from fixclient import has
from wsclient import WebSocket


@pytest.fixture(scope="module")
def exchange():
    """An exchange of this module's own, with two gateways."""
    made = Exchange(gateways=2)
    yield made
    made.stop()


def guest(exchange):
    """A new guest account: its session cookie and its id."""
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        return answer.headers["Set-Cookie"].split(";")[0], json.loads(answer.read())["account"]["id"]


def signed_in(exchange, cookie, gateway=0):
    """A connection of the cookie's account that follows the account; what it has now."""
    web = WebSocket(exchange.http_ports[gateway], {"Cookie": cookie, "Origin": ORIGIN})
    assert web.status == 101
    web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
    assert web.receive() == {"type": "ack", "v": 1, "id": "s1"}
    account = web.receive()
    assert account["type"] == "account", account
    return web, account


def limit(request, side, quantity, price, **more):
    return {
        "type": "order.new",
        "v": 1,
        "id": request,
        "symbol": "TESTB",
        "side": side,
        "order_type": "limit",
        "time_in_force": "day",
        "quantity": quantity,
        "price": price,
        **more,
    }


def exec_of(web, kind):
    """The next `exec` of that kind; the account's messages before it are passed over."""
    report = web.until(lambda message: message["type"] == "exec")
    assert report is not None and report["exec_type"] == kind, report
    return report


def test_a_guest_buys_from_a_fix_trader_and_is_told_of_it(exchange):
    cookie, _ = guest(exchange)
    web, account = signed_in(exchange, cookie)
    assert account == {
        "type": "account",
        "v": 1,
        "cash": "100000.00",
        "buying_power": "100000.00",
        "borrowing_power": "200000.00",
        "positions": [],
    }

    seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
    seller.send("D", [(11, "s1"), (55, "TESTB"), (54, 2), (38, 10), (40, 2), (44, "20.00"), (59, 0)])
    has(seller.told(), {35: "8", 150: "0"})

    web.send(limit("o1", "buy", 10, "20.00"))
    assert web.receive() == {"type": "ack", "v": 1, "id": "o1"}
    accepted = exec_of(web, "accepted")
    assert (accepted["client_id"], accepted["status"], accepted["leaves"]) == ("o1", "open", 10)
    assert accepted["exec_id"].startswith("E1-") and int(accepted["order_id"]) > 0
    trade = exec_of(web, "trade")
    assert trade["order_id"] == accepted["order_id"]
    assert (trade["status"], trade["filled"], trade["leaves"]) == ("filled", 10, 0)
    assert (trade["last_price"], trade["last_quantity"], trade["average_price"]) == ("20.00", 10, "20.00")
    assert int(trade["trade_id"]) > 0 and trade["time"].endswith("Z")
    # The FIX side of the same trade.
    has(seller.told(), {35: "8", 150: "F", 32: "10"})
    # And the account: $200 for ten shares.
    after = web.until(lambda message: message["type"] == "account" and message["positions"])
    assert after == {
        "type": "account",
        "v": 1,
        "cash": "99800.00",
        "buying_power": "99800.00",
        # Twice the $100,000 it is worth, less the $200 it has in shares.
        "borrowing_power": "199800.00",
        "positions": [{"symbol": "TESTB", "quantity": 10, "reserved": 0, "average_cost": "20.00"}],
    }
    seller.close()
    web.close()


def test_an_order_is_replaced_and_cancelled_and_one_the_exchange_refuses_says_why(exchange):
    cookie, _ = guest(exchange)
    web, _ = signed_in(exchange, cookie)
    web.send(limit("r1", "buy", 10, "18.00", client_id="mine"))
    assert web.receive()["type"] == "ack"
    accepted = exec_of(web, "accepted")
    assert web.until(lambda message: message["type"] == "account")["buying_power"] == "99820.00"

    web.send({"type": "order.replace", "v": 1, "id": "r2", "client_id": "mine", "new_client_id": "mine2",
              "quantity": 20, "price": "18.50"})
    assert web.receive() == {"type": "ack", "v": 1, "id": "r2"}
    replaced = exec_of(web, "replaced")
    assert (replaced["client_id"], replaced["original_client_id"]) == ("mine2", "mine")
    assert (replaced["quantity"], replaced["price"], replaced["order_id"]) == (20, "18.50", accepted["order_id"])
    assert web.until(lambda message: message["type"] == "account")["buying_power"] == "99630.00"

    web.send({"type": "order.cancel", "v": 1, "id": "r3", "client_id": "mine2"})
    assert web.receive() == {"type": "ack", "v": 1, "id": "r3"}
    canceled = exec_of(web, "canceled")
    assert (canceled["client_id"], canceled["status"]) == ("mine2", "canceled")
    assert web.until(lambda message: message["type"] == "account")["buying_power"] == "100000.00"

    # Shares it does not have: the gateway's own refusal. A price off the tick: the engine's.
    web.send(limit("r4", "sell", 10, "21.00"))
    assert web.receive()["type"] == "ack"
    refused = exec_of(web, "rejected")
    assert (refused["reason"], refused["text"]) == ("insufficient_shares", "insufficient shares")
    assert "order_id" not in refused and refused["exec_id"].startswith("G")
    web.send(limit("r5", "buy", 10, "18.005"))
    assert web.receive()["type"] == "ack"
    refused = exec_of(web, "rejected")
    assert refused["reason"] == "invalid_price_increment"
    assert refused["exec_id"].startswith("E")
    web.close()


def test_a_later_connection_is_told_of_the_accounts_orders_and_cancels_them_by_the_exchanges_id(exchange):
    cookie, _ = guest(exchange)
    first, _ = signed_in(exchange, cookie)
    first.send(limit("o1", "buy", 10, "17.00"))
    assert first.receive()["type"] == "ack"
    order_id = exec_of(first, "accepted")["order_id"]
    first.close()

    # The page loaded again: with the session's token this time, as a program would.
    token = cookie.split("=", 1)[1].split(".")[0]
    later = WebSocket(exchange.http_ports[0], {"Authorization": f"Bearer {token}"})
    later.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
    assert later.receive()["type"] == "ack"
    assert later.receive()["buying_power"] == "99830.00"
    later.send({"type": "order.replace", "v": 1, "id": "x1", "order_id": order_id, "quantity": 5, "price": "17.00"})
    assert later.receive() == {"type": "ack", "v": 1, "id": "x1"}
    replaced = exec_of(later, "replaced")
    assert (replaced["order_id"], replaced["client_id"], replaced["quantity"]) == (order_id, "x1", 5)
    assert "original_client_id" not in replaced
    later.send({"type": "order.cancel", "v": 1, "id": "x2", "order_id": order_id})
    assert later.until(lambda message: message["type"] != "account") == {"type": "ack", "v": 1, "id": "x2"}
    assert exec_of(later, "canceled")["order_id"] == order_id
    later.send({"type": "order.mass_cancel", "v": 1, "id": "x3"})
    assert later.until(lambda message: message["type"] != "account") == {"type": "ack", "v": 1, "id": "x3"}
    done = exec_of(later, "mass_cancel_done")
    assert done["affected"] == 0
    later.close()


def test_an_account_trades_at_two_gateways_at_once(exchange):
    """A load balancer sends a person's second tab to another gateway: both trade the account."""
    cookie, _ = guest(exchange)
    here, _ = signed_in(exchange, cookie, gateway=0)
    there, account = signed_in(exchange, cookie, gateway=1)
    assert account["cash"] == "100000.00"
    there.send(limit("t1", "buy", 10, "17.00"))
    assert there.receive() == {"type": "ack", "v": 1, "id": "t1"}
    accepted = exec_of(there, "accepted")
    assert accepted["client_id"] == "t1"
    # The other tab is told of it, as of an order it did not place, and what it leaves to spend.
    seen = exec_of(here, "accepted")
    assert seen["order_id"] == accepted["order_id"] and seen.get("client_id") != "t1"
    assert here.until(lambda message: message["type"] == "account")["buying_power"] == "99830.00"
    assert there.until(lambda message: message["type"] == "account")["buying_power"] == "99830.00"
    # And cancels it.
    here.send({"type": "order.cancel", "v": 1, "id": "h1", "order_id": accepted["order_id"]})
    assert exec_of(there, "canceled")["order_id"] == accepted["order_id"]
    assert exec_of(here, "canceled")["order_id"] == accepted["order_id"]
    # What neither has is refused on either: the money is counted once.
    here.send(limit("h2", "buy", 3000, "20.00"))
    assert exec_of(here, "accepted")["status"] == "open"
    exec_of(there, "accepted")
    there.send(limit("t2", "buy", 3000, "20.00"))
    refused = exec_of(there, "rejected")
    assert refused["reason"] == "insufficient_buying_power"
    here.close()
    # The gateway that had the account goes on with it for the other, or lets it go to that one.
    there.send({"type": "order.mass_cancel", "v": 1, "id": "t3"})
    # When it lets it go, what the account has is told anew, and may come before the word that all is
    # cancelled.
    done, money = False, None
    while not done or money != "100000.00":
        message = there.receive()
        assert message is not None, (done, money)
        done = done or message.get("exec_type") == "mass_cancel_done"
        money = message["buying_power"] if message["type"] == "account" else money
    there.close()


def test_a_cookie_from_another_origin_or_one_that_was_made_up_is_nobodys(exchange):
    cookie, _ = guest(exchange)
    for headers in (
        {"Cookie": cookie, "Origin": "https://evil.example.com"},
        {"Cookie": cookie},
        {"Cookie": cookie[:-4] + "AAAA", "Origin": ORIGIN},
        {"Authorization": "Bearer dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK"},
    ):
        web = WebSocket(exchange.http_ports[0], headers)
        web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
        assert web.receive() == {
            "type": "error",
            "v": 1,
            "id": "s1",
            "code": "not_signed_in",
            "text": "not signed in",
        }, headers
        web.close()


def test_an_order_that_shows_a_piece_of_itself_and_what_each_side_pays(exchange):
    seller = exchange.session(exchange.trader(shares={"TESTB": 1010}))
    seller.send(
        "D", [(11, "ice"), (55, "TESTB"), (54, 2), (38, 1000), (40, 2), (44, "19.50"), (59, 0), (111, 100)]
    )
    has(seller.told(), {35: "8", 150: "0", 111: "100"})

    cookie, _ = guest(exchange)
    web, _ = signed_in(exchange, cookie)
    web.send({"type": "subscribe", "v": 1, "id": "b1", "channels": ["book:TESTB"]})
    book = web.until(lambda message: message["type"] == "book.snapshot")
    assert book["asks"][0] == {"price": "19.50", "quantity": 100, "orders": 1}, book

    # It takes more than is shown; the pieces behind come one after the other.
    web.send(limit("i1", "buy", 250, "19.50"))
    paid = 0.0
    filled = 0
    while filled < 250:
        report = web.until(lambda message: message["type"] == "exec")
        if report["exec_type"] == "trade":
            filled = report["filled"]
            paid += float(report["fee"])
            assert float(report["fee"]) == pytest.approx(0.003 * report["last_quantity"])
    assert paid == pytest.approx(0.75)
    given = 0.0
    while given > -0.4999:
        told = seller.told()
        has(told, {150: "F", 13: "3", 851: "1"})
        assert float(told[12]) < 0
        given += float(told[12])
    assert given == pytest.approx(-0.5)

    # One that nobody sees, in the middle of the spread.
    web.send(limit("i2", "buy", 10, "19.00"))
    exec_of(web, "accepted")
    web.send(limit("i3", "buy", 10, "19.50", display="midpoint"))
    middle = exec_of(web, "accepted")
    assert middle["display"] == "midpoint"
    seller.send("D", [(11, "mid"), (55, "TESTB"), (54, 2), (38, 10), (40, 2), (44, "19.10"), (59, 0), (18, "M")])
    has(seller.told(), {150: "0", 18: "M"})
    trade = exec_of(web, "trade")
    assert (trade["client_id"], trade["last_price"], trade["filled"]) == ("i3", "19.25", 10)
    seller.close()
    web.close()

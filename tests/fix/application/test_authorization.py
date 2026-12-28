"""§ Web API and § Security: a session cannot act on another account. Two guests on the real
exchange, each with an order, a FIX credential and a token of its own; everything one of
them can ask, over HTTP and over the WebSocket, is answered with its own things only, and
nothing it sends changes the other's."""

import json
import time
import urllib.error
import urllib.request

import pytest

from conftest import ORIGIN, Exchange
from wsclient import WebSocket


@pytest.fixture(scope="module")
def exchange():
    made = Exchange()
    yield made
    made.stop()


def call(exchange, method, path, cookie=None, token=None, body=None, origin=ORIGIN, kind="application/json"):
    headers = {}
    if cookie:
        headers["Cookie"] = cookie
    if method != "GET":
        headers["Content-Type"] = kind
        if origin:
            headers["Origin"] = origin
    if token:
        headers["Authorization"] = f"Bearer {token}"
    data = None if method == "GET" else json.dumps(body if body is not None else {}).encode()
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}{path}", data=data, headers=headers, method=method
    )
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def eventually(question, wanted, seconds=15):
    deadline = time.monotonic() + seconds
    while True:
        answer = question()
        if wanted(answer) or time.monotonic() > deadline:
            return answer
        time.sleep(0.1)


class Person:
    """A guest with a resting buy of TESTB at its own price, a FIX credential and a token."""

    def __init__(self, exchange, price):
        request = urllib.request.Request(
            f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
            data=b"{}",
            headers={"Origin": ORIGIN, "Content-Type": "application/json"},
            method="POST",
        )
        with urllib.request.urlopen(request, timeout=10) as answer:
            self.cookie = answer.headers["Set-Cookie"].split(";")[0]
            self.id = json.loads(answer.read())["account"]["id"]
        self.price = price
        self.web = WebSocket(exchange.http_ports[0], {"Cookie": self.cookie, "Origin": ORIGIN})
        self.web.send(
            {
                "type": "order.new",
                "v": 1,
                "id": "mine",
                "symbol": "TESTB",
                "side": "buy",
                "order_type": "limit",
                "time_in_force": "day",
                "quantity": 10,
                "price": price,
            }
        )
        accepted = self.web.until(lambda message: message["type"] == "exec")
        assert accepted["exec_type"] == "accepted", accepted
        self.order_id = accepted["order_id"]
        status, made = call(exchange, "POST", "/api/v1/credentials/fix", self.cookie, body={"label": price})
        assert status == 201
        self.fix_credential = made["credential"]["id"]
        status, made = call(exchange, "POST", "/api/v1/credentials/tokens", self.cookie, body={"label": price})
        assert status == 201
        self.token_credential, self.token = made["credential"]["id"], made["secret"]

    def orders(self, exchange):
        return call(exchange, "GET", "/api/v1/orders", self.cookie)[1]["orders"]


@pytest.fixture(scope="module")
def people(exchange):
    alice, bob = Person(exchange, "17.00"), Person(exchange, "16.00")
    # The data service has both orders before anything is asked of it.
    for person in (alice, bob):
        assert len(eventually(lambda: person.orders(exchange), lambda orders: len(orders) == 1)) == 1
    yield alice, bob
    alice.web.close()
    bob.web.close()


def test_what_an_account_reads_is_its_own(exchange, people):
    alice, bob = people
    assert alice.id != bob.id
    for person, other in ((alice, bob), (bob, alice)):
        status, account = call(exchange, "GET", "/api/v1/account", person.cookie)
        assert status == 200 and account["account"]["id"] == person.id
        assert [order["price"] for order in person.orders(exchange)] == [person.price]
        everything = call(exchange, "GET", "/api/v1/orders?status=all", person.cookie)[1]["orders"]
        assert [order["order_id"] for order in everything] == [person.order_id]
        reports = call(exchange, "GET", "/api/v1/executions", person.cookie)[1]["executions"]
        assert reports and all(report["order_id"] == person.order_id for report in reports)
        assert other.order_id not in json.dumps(reports)
        for kind, own in (("fix", person.fix_credential), ("tokens", person.token_credential)):
            listed = call(exchange, "GET", f"/api/v1/credentials/{kind}", person.cookie)[1]["credentials"]
            assert [row["id"] for row in listed] == [own]
    # Naming the other account in the query makes no difference: there is no such member.
    asked = call(exchange, "GET", f"/api/v1/orders?account={bob.id}&account_id={bob.id}", alice.cookie)[1]["orders"]
    assert [order["order_id"] for order in asked] == [alice.order_id]
    asked = call(exchange, "GET", f"/api/v1/executions?account={bob.id}&account_id={bob.id}", alice.cookie)
    assert all(report["order_id"] == alice.order_id for report in asked[1]["executions"])


def test_what_an_account_changes_is_its_own(exchange, people):
    alice, bob = people
    # The other's credentials are not there to revoke, of either kind, by cookie or by token.
    for kind, theirs in (("fix", bob.fix_credential), ("tokens", bob.token_credential)):
        for how in ({"cookie": alice.cookie}, {"token": alice.token}):
            assert call(exchange, "DELETE", f"/api/v1/credentials/{kind}?id={theirs}", **how)[0] == 404
    # A credential of the other kind is not found under this one's path either.
    assert call(exchange, "DELETE", f"/api/v1/credentials/fix?id={alice.token_credential}", alice.cookie)[0] == 404
    assert call(exchange, "GET", "/api/v1/account", token=bob.token)[1]["account"]["id"] == bob.id

    # A setting and a reset of one leave the other as it was: its order rests, its setting stands.
    status, body = call(exchange, "PATCH", "/api/v1/account/settings", alice.cookie, body={"self_trade": "cancel_both"})
    assert status == 200 and body["self_trade"] == "cancel_both"
    assert call(exchange, "POST", "/api/v1/account/reset", alice.cookie)[0] == 200
    assert eventually(lambda: alice.orders(exchange), lambda orders: orders == []) == []
    assert call(exchange, "GET", "/api/v1/account", bob.cookie)[1]["self_trade"] == "cancel_newest"
    assert [order["order_id"] for order in bob.orders(exchange)] == [bob.order_id]
    assert [order["status"] for order in bob.orders(exchange)] == ["open"]


def test_an_order_of_another_account_cannot_be_cancelled_or_replaced_by_its_id(exchange, people):
    alice, bob = people
    for number, request in enumerate(
        (
            {"type": "order.cancel", "order_id": bob.order_id},
            {"type": "order.replace", "order_id": bob.order_id, "quantity": 1, "price": "1.00"},
        )
    ):
        alice.web.send({"v": 1, "id": f"theirs{number}", **request})
        assert alice.web.until(lambda message: message.get("id") == f"theirs{number}")["type"] == "ack"
        # Refused by the gateway itself (`G…`), as an order there is not: the engine is not asked.
        refused = alice.web.until(lambda message: message["type"] == "exec")
        assert refused is not None, "no answer"
        assert (refused["exec_type"], refused["reason"]) == ("cancel_rejected", "unknown_order"), refused
        assert refused["exec_id"].startswith("G") and "order_id" not in refused
    # A mass cancel is of the account's own orders.
    alice.web.send({"type": "order.mass_cancel", "v": 1, "id": "all"})
    assert alice.web.until(lambda message: message.get("id") == "all" or message.get("client_id") == "all") is not None
    time.sleep(0.5)
    (resting,) = bob.orders(exchange)
    assert (resting["order_id"], resting["status"], resting["leaves"], resting["price"]) == (bob.order_id, "open", 10, "16.00")
    # And bob was told nothing of any of it.
    bob.web.send({"type": "ping", "v": 1, "id": "p"})
    pong = bob.web.receive()
    assert (pong["type"], pong["id"]) == ("pong", "p"), pong


def test_a_token_is_whose_it_is_whatever_cookie_comes_with_it(exchange, people):
    alice, bob = people
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/account",
        headers={"Cookie": alice.cookie, "Authorization": f"Bearer {bob.token}"},
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        assert json.loads(answer.read())["account"]["id"] == bob.id
    # A token that is nobody's is nobody, and the cookie beside it does not stand in.
    request.headers["Authorization"] = "Bearer dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKE"
    try:
        urllib.request.urlopen(request, timeout=10)
        raise AssertionError("taken")
    except urllib.error.HTTPError as error:
        assert error.code == 401


def test_every_endpoint_of_an_account_needs_the_account(exchange, people):
    alice, _ = people
    for method, path in (
        ("GET", "/api/v1/account"),
        ("GET", "/api/v1/orders"),
        ("GET", "/api/v1/executions"),
        ("GET", "/api/v1/credentials/fix"),
        ("GET", "/api/v1/credentials/tokens"),
        ("POST", "/api/v1/account/reset"),
        ("PATCH", "/api/v1/account/settings"),
        ("POST", "/api/v1/credentials/fix"),
        ("POST", "/api/v1/credentials/tokens"),
        ("DELETE", f"/api/v1/credentials/fix?id={alice.fix_credential}"),
        ("DELETE", f"/api/v1/credentials/tokens?id={alice.token_credential}"),
        ("POST", "/api/v1/auth/merge"),
    ):
        body = {"self_trade": "cancel_oldest"} if method == "PATCH" else {"keep": "both"}
        assert call(exchange, method, path, body=body)[0] == 401, (method, path)
        assert call(exchange, method, path, cookie="dse_session=dse_FAKEFAKEFAKE", body=body)[0] == 401, (method, path)
        if method == "GET":
            continue
        # With the session: not from another site's page, and not as a form.
        assert call(exchange, method, path, alice.cookie, body=body, origin="https://evil.example.com")[0] == 403, path
        assert call(exchange, method, path, alice.cookie, body=body, origin=None)[0] == 403, path
        assert call(exchange, method, path, alice.cookie, body=body, kind="text/plain")[0] == 415, path
    # Nothing of that took: the credentials are there and the setting is what it was.
    assert len(call(exchange, "GET", "/api/v1/credentials/fix", alice.cookie)[1]["credentials"]) == 1
    assert len(call(exchange, "GET", "/api/v1/credentials/tokens", alice.cookie)[1]["credentials"]) == 1


def test_a_connection_without_an_account_or_of_another_version_is_told_so(exchange, people):
    alice, _ = people
    # A cookie with no Origin at all is not a page of the exchange's: nobody.
    for headers in ({"Cookie": alice.cookie}, {"Cookie": alice.cookie, "Origin": "https://evil.example.com"}, {}):
        web = WebSocket(exchange.http_ports[0], headers)
        for number, request in enumerate(
            (
                {"type": "subscribe", "channels": ["account"]},
                {"type": "order.cancel", "order_id": alice.order_id},
                {"type": "order.mass_cancel"},
            )
        ):
            web.send({"v": 1, "id": f"n{number}", **request})
            answer = web.receive()
            assert (answer["type"], answer["code"], answer["id"]) == ("error", "not_signed_in", f"n{number}"), answer
        web.send({"type": "ping", "v": 2, "id": "p2"})
        answer = web.receive()
        assert (answer["type"], answer["code"], answer["id"]) == ("error", "unsupported_version", "p2"), answer
        web.close()

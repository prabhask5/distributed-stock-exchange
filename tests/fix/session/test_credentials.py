"""Spec 08: the Developers page's credentials and the account's reset, against the real
exchange: a FIX credential made over the web API logs on over FIX, a token is who it says,
and neither is good for anything once revoked."""

import json
import time
import urllib.error
import urllib.request

from conftest import ORIGIN
from wsclient import WebSocket


def call(exchange, method, path, cookie=None, token=None, body=None):
    headers = {}
    if cookie:
        headers.update({"Cookie": cookie, "Origin": ORIGIN, "Content-Type": "application/json"})
    if token:
        headers["Authorization"] = f"Bearer {token}"
    data = json.dumps(body).encode() if body is not None else (b"{}" if method == "POST" else None)
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}{path}", data=data, headers=headers, method=method
    )
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def guest(exchange):
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        return answer.headers["Set-Cookie"].split(";")[0]


def test_a_fix_credential_made_over_the_web_logs_on_until_it_is_revoked(exchange):
    cookie = guest(exchange)
    status, made = call(exchange, "POST", "/api/v1/credentials/fix", cookie, body={"label": "my bot"})
    assert status == 201, made
    credential, password = made["credential"], made["secret"]
    assert credential["name"].startswith("DSE-") and credential["label"] == "my bot"
    assert credential["cancel_on_disconnect"] is True and "scope" not in credential
    assert len(password) == 43

    client = exchange.connect(credential["name"])
    client.logon(password, 30)
    answer = client.receive()
    assert answer is not None and answer[35] == "A", answer
    client.close()

    status, listed = call(exchange, "GET", "/api/v1/credentials/fix", cookie)
    assert status == 200
    assert [row["id"] for row in listed["credentials"]] == [credential["id"]]
    assert "secret" not in json.dumps(listed)
    # The session's own token is not among the tokens.
    assert call(exchange, "GET", "/api/v1/credentials/tokens", cookie)[1]["credentials"] == []

    status, _ = call(exchange, "DELETE", f"/api/v1/credentials/fix?id={credential['id']}", cookie)
    assert status == 200
    assert call(exchange, "GET", "/api/v1/credentials/fix", cookie)[1]["credentials"] == []
    client = exchange.connect(credential["name"])
    client.logon(password, 30)
    refused = client.receive()
    assert refused is not None and refused[35] == "5" and refused[58] == "invalid credentials", refused
    client.close()
    # Another account's credential is not this one's to revoke.
    other = guest(exchange)
    theirs = call(exchange, "POST", "/api/v1/credentials/fix", other)[1]["credential"]["id"]
    assert call(exchange, "DELETE", f"/api/v1/credentials/fix?id={theirs}", cookie)[0] == 404
    assert [row["id"] for row in call(exchange, "GET", "/api/v1/credentials/fix", other)[1]["credentials"]] == [theirs]


def test_a_token_is_its_account_and_one_that_reads_may_not_change_it(exchange):
    cookie = guest(exchange)
    status, reader = call(exchange, "POST", "/api/v1/credentials/tokens", cookie, body={"scope": "read"})
    assert status == 201 and reader["credential"]["scope"] == "read"
    assert reader["secret"].startswith("dse_") and reader["secret"].startswith(reader["credential"]["name"])
    status, trader = call(exchange, "POST", "/api/v1/credentials/tokens", cookie, body={"label": "notebook"})
    assert status == 201 and trader["credential"]["scope"] == "trade"

    mine = call(exchange, "GET", "/api/v1/account", cookie)[1]
    assert call(exchange, "GET", "/api/v1/account", token=reader["secret"]) == (200, mine)
    assert call(exchange, "GET", "/api/v1/orders", token=reader["secret"])[0] == 200
    # It reads; it does not reset, make or revoke, nor trade over the WebSocket.
    for method, path in (
        ("POST", "/api/v1/account/reset"),
        ("POST", "/api/v1/credentials/tokens"),
        ("DELETE", f"/api/v1/credentials/tokens?id={trader['credential']['id']}"),
    ):
        status, body = call(exchange, method, path, token=reader["secret"])
        assert (status, body["error"]) == (403, "the token may read, not trade"), path
    web = WebSocket(exchange.http_ports[0], {"Authorization": f"Bearer {reader['secret']}"})
    web.send({"type": "order.mass_cancel", "v": 1, "id": "m1"})
    assert web.receive() == {
        "type": "error",
        "v": 1,
        "id": "m1",
        "code": "read_only",
        "text": "the token may read, not trade",
    }
    web.close()

    # The one that trades does, without a cookie or an origin.
    status, body = call(exchange, "POST", "/api/v1/account/reset", token=trader["secret"])
    assert status == 200 and body["cash"] == "100000.00" and body["account"] == mine["account"]
    listed = call(exchange, "GET", "/api/v1/credentials/tokens", token=trader["secret"])[1]["credentials"]
    assert [row["label"] for row in listed] == ["", "notebook"]
    status, _ = call(exchange, "DELETE", f"/api/v1/credentials/tokens?id={reader['credential']['id']}", cookie)
    assert status == 200
    assert call(exchange, "GET", "/api/v1/account", token=reader["secret"])[0] == 401


def test_changing_an_account_from_another_sites_page_is_refused(exchange):
    cookie = guest(exchange)
    for method, path in (("POST", "/api/v1/account/reset"), ("POST", "/api/v1/credentials/fix")):
        request = urllib.request.Request(
            f"http://127.0.0.1:{exchange.http_ports[0]}{path}",
            data=b"{}",
            headers={"Cookie": cookie, "Origin": "https://evil.example.com", "Content-Type": "application/json"},
            method=method,
        )
        try:
            urllib.request.urlopen(request, timeout=10)
            raise AssertionError("taken")
        except urllib.error.HTTPError as error:
            assert error.code == 403
    assert call(exchange, "GET", "/api/v1/credentials/fix", cookie)[1]["credentials"] == []


def test_a_reset_cancels_the_accounts_open_orders_first_and_a_setting_is_kept(exchange):
    cookie = guest(exchange)
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
    assert web.receive()["type"] == "ack"
    assert web.receive()["buying_power"] == "100000.00"
    web.send(
        {
            "type": "order.new",
            "v": 1,
            "id": "o1",
            "symbol": "TESTA",
            "side": "buy",
            "order_type": "limit",
            "time_in_force": "day",
            "quantity": 10,
            "price": "90.00",
        }
    )
    assert web.until(lambda message: message["type"] == "exec")["exec_type"] == "accepted"
    assert web.until(lambda message: message["type"] == "account")["buying_power"] == "99100.00"

    status, body = call(exchange, "POST", "/api/v1/account/reset", cookie)
    assert status == 200 and body["cash"] == "100000.00"
    # The order is gone, and the connection was told so by the exchange itself.
    canceled = web.until(lambda message: message["type"] == "exec", timeout=10)
    assert canceled is not None and canceled["exec_type"] == "canceled", canceled
    # The data service writes what it is told in batches: a moment later it says so too.
    deadline = time.monotonic() + 10
    while call(exchange, "GET", "/api/v1/orders", cookie)[1]["orders"] and time.monotonic() < deadline:
        time.sleep(0.1)
    assert call(exchange, "GET", "/api/v1/orders", cookie)[1]["orders"] == []
    assert web.until(lambda message: message["type"] == "account", timeout=10)["buying_power"] == "100000.00"
    web.close()

    # What its orders do when they meet its own: the owner's to choose, and kept.
    assert body["self_trade"] == "cancel_newest"
    status, body = call(exchange, "PATCH", "/api/v1/account/settings", cookie, body={"self_trade": "cancel_oldest"})
    assert status == 200 and body["self_trade"] == "cancel_oldest"
    assert call(exchange, "GET", "/api/v1/account", cookie)[1]["self_trade"] == "cancel_oldest"
    assert call(exchange, "PATCH", "/api/v1/account/settings", cookie, body={"self_trade": "account"})[0] == 400

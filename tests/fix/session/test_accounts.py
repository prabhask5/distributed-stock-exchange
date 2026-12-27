"""§ Web API: accounts over the web API, against the real data service: a guest is made and
given a session, the session says who it is, and a logout ends it."""

import json
import urllib.error
import urllib.request

from conftest import ORIGIN


def call(exchange, method, path, cookie=None, origin=ORIGIN, content_type="application/json", gateway=0):
    headers = {}
    if origin:
        headers["Origin"] = origin
    if content_type:
        headers["Content-Type"] = content_type
    if cookie:
        headers["Cookie"] = cookie
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[gateway]}{path}",
        data=b"{}" if method == "POST" else None,
        headers=headers,
        method=method,
    )
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, answer.headers, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, error.headers, json.loads(error.read())


def guest(exchange):
    status, headers, body = call(exchange, "POST", "/api/v1/auth/guest")
    assert status == 200, body
    cookie = headers["Set-Cookie"]
    assert cookie.startswith("dse_session=dse_")
    for attribute in ("Path=/", "HttpOnly", "Secure", "SameSite=Lax", "Max-Age=7776000"):
        assert attribute in cookie.split("; "), cookie
    return cookie.split(";")[0], body


def test_a_guest_is_made_with_play_money_and_its_session_says_who_it_is(exchange):
    cookie, made = guest(exchange)
    assert made["v"] == 1
    assert made["account"]["kind"] == "guest"
    assert int(made["account"]["id"]) >= 1_000_000
    assert made["account"]["name"].count("-") == 2  # swift-otter-4821
    assert made["cash"] == "100000.00"
    assert made["positions"] == []

    status, headers, mine = call(exchange, "GET", "/api/v1/account", cookie=cookie, origin=None, content_type=None)
    assert status == 200
    assert mine == made
    assert headers["Cache-Control"] == "no-store"

    # Another guest is another account.
    _, other = guest(exchange)
    assert other["account"]["id"] != made["account"]["id"]


def test_without_a_session_or_with_one_that_is_made_up_there_is_no_account(exchange):
    status, _, body = call(exchange, "GET", "/api/v1/account")
    assert (status, body) == (401, {"v": 1, "type": "error", "error": "not signed in"})
    cookie, _ = guest(exchange)
    token, signature = cookie.split("=", 1)[1].split(".")
    forged = "dse_session=" + token[:-1] + ("A" if token[-1] != "A" else "B") + "." + signature
    status, _, _ = call(exchange, "GET", "/api/v1/account", cookie=forged)
    assert status == 401


def test_a_logout_ends_the_session_for_good(exchange):
    cookie, _ = guest(exchange)
    status, headers, _ = call(exchange, "POST", "/api/v1/auth/logout", cookie=cookie)
    assert status == 200
    assert headers["Set-Cookie"].startswith("dse_session=; ") and "Max-Age=0" in headers["Set-Cookie"]
    # The cookie the browser was told to drop is worth nothing to whoever kept a copy.
    status, _, _ = call(exchange, "GET", "/api/v1/account", cookie=cookie)
    assert status == 401


def test_a_request_from_another_origin_or_as_a_form_changes_nothing(exchange):
    status, _, body = call(exchange, "POST", "/api/v1/auth/guest", origin="https://evil.example.com")
    assert (status, body["error"]) == (403, "origin not allowed")
    status, _, _ = call(exchange, "POST", "/api/v1/auth/guest", origin=None)
    assert status == 403
    status, _, _ = call(exchange, "POST", "/api/v1/auth/guest", content_type="application/x-www-form-urlencoded")
    assert status == 415
    cookie, _ = guest(exchange)
    status, _, _ = call(exchange, "POST", "/api/v1/auth/logout", cookie=cookie, origin="https://evil.example.com")
    assert status == 403
    status, _, _ = call(exchange, "GET", "/api/v1/account", cookie=cookie)
    assert status == 200, "the session it tried to end is still there"

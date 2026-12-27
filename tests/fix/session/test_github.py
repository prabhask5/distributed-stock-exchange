"""§ Web API: sign-in with GitHub, against the real gateway and data service and a stand-in for
GitHub that checks what GitHub checks: the state comes back, the code is exchanged with the
PKCE verifier, and a guest's account goes where the person says."""

import http.client
import json
import pathlib
import sys
import time
import urllib.parse

import pytest

from conftest import ORIGIN, Exchange
from fixclient import has
from wsclient import WebSocket

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "fakes" / "github"))
from fake_github import CLIENT_ID, CLIENT_SECRET, FakeGitHub  # noqa: E402


@pytest.fixture(scope="module")
def github():
    fake = FakeGitHub()
    yield fake
    fake.stop()


@pytest.fixture(scope="module")
def exchange(github):
    made = Exchange(
        gateway_settings={
            "DSE_GITHUB_CLIENT_ID": CLIENT_ID,
            "DSE_GITHUB_CLIENT_SECRET": CLIENT_SECRET,
            "DSE_GITHUB_URL": github.url,
            "DSE_GITHUB_API_URL": github.url,
        }
    )
    yield made
    made.stop()


class Browser:
    """One person's browser: it keeps cookies as a browser does (by path, until they are
    taken away) and follows no redirect by itself."""

    def __init__(self, exchange):
        self.port = exchange.http_ports[0]
        self.cookies = {}

    def request(self, method, path, body=None, port=None):
        headers = {}
        sent = {
            name: value
            for name, (value, cookie_path) in self.cookies.items()
            if port is None and path.startswith(cookie_path)
        }
        if sent:
            headers["Cookie"] = "; ".join(f"{name}={value}" for name, value in sent.items())
        if method != "GET":
            headers.update({"Origin": ORIGIN, "Content-Type": "application/json"})
        connection = http.client.HTTPConnection("127.0.0.1", port or self.port, timeout=10)
        connection.request(method, path, body=json.dumps(body) if body is not None else None, headers=headers)
        answer = connection.getresponse()
        text = answer.read()
        if port is None:
            for cookie in answer.headers.get_all("Set-Cookie") or []:
                parts = [part.strip() for part in cookie.split(";")]
                name, value = parts[0].split("=", 1)
                cookie_path = next((part[5:] for part in parts if part.startswith("Path=")), "/")
                if "Max-Age=0" in parts or not value:
                    self.cookies.pop(name, None)
                else:
                    self.cookies[name] = (value, cookie_path)
        connection.close()
        return answer.status, answer.headers, json.loads(text) if text else None

    def guest(self):
        status, _, body = self.request("POST", "/api/v1/auth/guest", {})
        assert status == 200
        return body["account"]

    def account(self):
        return self.request("GET", "/api/v1/account")

    def sign_in(self, github):
        """Goes through the whole of it as a person's browser does; returns where the
        gateway sends it at the end."""
        status, headers, _ = self.request("GET", "/api/v1/auth/github")
        assert status == 302
        to_github = urllib.parse.urlsplit(headers["Location"])
        assert f"{to_github.scheme}://{to_github.netloc}" == github.url
        status, headers, _ = self.request("GET", f"{to_github.path}?{to_github.query}", port=to_github.port)
        assert status == 302
        back = urllib.parse.urlsplit(headers["Location"])
        assert f"{back.scheme}://{back.netloc}" == ORIGIN and back.path == "/api/v1/auth/github/callback"
        status, headers, _ = self.request("GET", f"{back.path}?{back.query}")
        assert status == 302
        return headers["Location"], f"{back.path}?{back.query}"


def test_a_person_signs_in_and_has_an_account_under_their_login(exchange, github):
    github.user = {"id": 1001, "login": "octocat"}
    browser = Browser(exchange)
    where, _ = browser.sign_in(github)
    assert where == "/?auth=github"
    assert set(browser.cookies) == {"dse_session"}
    status, _, account = browser.account()
    assert status == 200
    assert (account["account"]["kind"], account["account"]["name"], account["cash"]) == ("github", "octocat", "100000.00")
    # The code went to GitHub with a verifier, and never with the secret in a URL.
    assert len(github.exchanges[-1]["code_verifier"]) == 43

    # On another device they are the same account.
    other = Browser(exchange)
    assert other.sign_in(github)[0] == "/?auth=github"
    assert other.account()[2]["account"] == account["account"]


def test_a_guest_that_signs_in_keeps_its_account_as_theirs(exchange, github):
    github.user = {"id": 1002, "login": "mona-lisa"}
    browser = Browser(exchange)
    guest = browser.guest()
    where, _ = browser.sign_in(github)
    assert where == "/?auth=github"
    account = browser.account()[2]["account"]
    assert account == {
        "id": guest["id"],
        "name": "mona-lisa",
        "kind": "github",
        "avatar": "https://avatars.githubusercontent.com/u/1002?v=4",
    }


def test_a_guest_that_signs_in_to_an_account_that_was_there_chooses_what_becomes_of_it(exchange, github):
    github.user = {"id": 1003, "login": "hubot"}
    first = Browser(exchange)
    first.sign_in(github)
    theirs = first.account()[2]["account"]

    # Another device, where they had been a guest: both accounts are there until they say.
    browser = Browser(exchange)
    guest = browser.guest()
    guest_session = dict(browser.cookies)
    where, _ = browser.sign_in(github)
    assert where == "/?auth=merge"
    assert set(browser.cookies) == {"dse_session", "dse_guest"}
    assert browser.account()[2]["account"] == theirs and theirs["id"] != guest["id"]
    status, _, merged = browser.request("POST", "/api/v1/auth/merge", {"keep": "both"})
    assert status == 200, merged
    assert merged["account"] == theirs and merged["cash"] == "200000.00"
    assert set(browser.cookies) == {"dse_session"}
    # The guest is no more: its session is nobody's, and there is nothing to merge twice.
    old = Browser(exchange)
    old.cookies = guest_session
    assert old.account()[0] == 401
    assert browser.request("POST", "/api/v1/auth/merge", {"keep": "both"})[0] == 409

    # And one that discards the guest.
    again = Browser(exchange)
    again.guest()
    assert again.sign_in(github)[0] == "/?auth=merge"
    status, _, kept = again.request("POST", "/api/v1/auth/merge", {"keep": "github"})
    assert status == 200 and kept["cash"] == "200000.00"


def test_a_callback_that_is_not_this_browsers_or_is_used_twice_signs_nobody_in(exchange, github):
    github.user = {"id": 1004, "login": "fake-visitor"}
    browser = Browser(exchange)
    where, callback = browser.sign_in(github)
    assert where == "/?auth=github"
    # The same callback again: its cookie is gone, and GitHub would not take the code twice.
    status, headers, _ = browser.request("GET", callback)
    assert (status, headers["Location"]) == (302, "/?auth=failed")

    # A callback made for one browser, opened in another that is in the middle of its own
    # sign-in (how a login is forced on someone): the state is not that browser's.
    victim = Browser(exchange)
    victim.request("GET", "/api/v1/auth/github")
    attacker = Browser(exchange)
    status, headers, _ = attacker.request("GET", "/api/v1/auth/github")
    to_github = urllib.parse.urlsplit(headers["Location"])
    _, headers, _ = attacker.request("GET", f"{to_github.path}?{to_github.query}", port=to_github.port)
    back = urllib.parse.urlsplit(headers["Location"])
    exchanges = len(github.exchanges)
    status, headers, _ = victim.request("GET", f"{back.path}?{back.query}")
    assert (status, headers["Location"]) == (302, "/?auth=failed")
    assert "dse_session" not in victim.cookies
    assert len(github.exchanges) == exchanges, "the code was not even sent to GitHub"


def test_a_code_is_no_use_without_the_verifier_of_the_browser_that_asked(exchange, github):
    """PKCE: someone who sees the callback's address (a log, a referrer) has the code and
    not the verifier, which never left the gateway."""
    github.user = {"id": 1005, "login": "pkce-holder"}
    browser = Browser(exchange)
    _, headers, _ = browser.request("GET", "/api/v1/auth/github")
    to_github = urllib.parse.urlsplit(headers["Location"])
    challenge = dict(urllib.parse.parse_qsl(to_github.query))["code_challenge"]
    assert len(challenge) == 43
    _, headers, _ = browser.request("GET", f"{to_github.path}?{to_github.query}", port=to_github.port)
    back = urllib.parse.urlsplit(headers["Location"])
    code = dict(urllib.parse.parse_qsl(back.query))["code"]
    # The thief, with everything but the verifier (the challenge is not it).
    for verifier in ("", challenge, "A" * 43):
        form = urllib.parse.urlencode(
            {
                "client_id": CLIENT_ID,
                "client_secret": CLIENT_SECRET,
                "code": code,
                "redirect_uri": f"{ORIGIN}/api/v1/auth/github/callback",
                "code_verifier": verifier,
            }
        )
        connection = http.client.HTTPConnection("127.0.0.1", to_github.port, timeout=10)
        connection.request("POST", "/login/oauth/access_token", body=form)
        assert json.loads(connection.getresponse().read()) == {"error": "bad_verification_code"}
        connection.close()
    assert github.tokens == {} or all(user["login"] != "pkce-holder" for user in github.tokens.values())


def test_a_guest_that_keeps_the_guest_account_and_a_logout_of_a_person(exchange, github):
    github.user = {"id": 1006, "login": "keeper"}
    first = Browser(exchange)
    first.sign_in(github)
    theirs = first.account()[2]["account"]

    browser = Browser(exchange)
    guest = browser.guest()
    assert browser.sign_in(github)[0] == "/?auth=merge"
    status, _, kept = browser.request("POST", "/api/v1/auth/merge", {"keep": "guest"})
    assert status == 200, kept
    # The person's account, with what the guest had and not what it had itself.
    assert kept["account"]["id"] == theirs["id"] and kept["account"]["name"] == "keeper"
    assert kept["cash"] == "100000.00"
    assert guest["id"] != theirs["id"]
    assert set(browser.cookies) == {"dse_session"}

    # Logging out ends this device's session and not the other's.
    status, _, _ = browser.request("POST", "/api/v1/auth/logout", {})
    assert status == 200
    assert "dse_session" not in browser.cookies
    assert browser.account()[0] == 401
    assert first.account()[0] == 200


def eventually(question, wanted, seconds=15):
    """What `question` answers once `wanted` holds of it: the data service writes in batches."""
    deadline = time.monotonic() + seconds
    while True:
        answer = question()
        if wanted(answer) or time.monotonic() > deadline:
            return answer
        time.sleep(0.1)


def test_a_merge_keeps_the_guests_positions_cash_open_orders_and_history_exactly(exchange, github):
    """§ Product: what a guest did is the person's after they sign in and merge, to the share and
    the cent; and what the guest left open still trades for them."""
    github.user = {"id": 1007, "login": "fake-merger"}
    first = Browser(exchange)
    first.sign_in(github)
    before = first.account()[2]
    assert (before["cash"], before["positions"]) == ("100000.00", [])

    # The guest buys 10 TESTB at 20.00 from a FIX trader and leaves a bid of 7 at 19.50, inside
    # the band (§ Market rules: TESTB's reference is 20.00).
    browser = Browser(exchange)
    browser.guest()
    cookie = "dse_session=" + browser.cookies["dse_session"][0]
    seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
    seller.send("D", [(11, "m1"), (55, "TESTB"), (54, 2), (38, 10), (40, 2), (44, "20.00"), (59, 0)])
    has(seller.told(), {35: "8", 150: "0"})
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    for number, (quantity, price, kind) in enumerate([(10, "20.00", "trade"), (7, "19.50", "accepted")]):
        web.send(
            {
                "type": "order.new",
                "v": 1,
                "id": f"g{number}",
                "symbol": "TESTB",
                "side": "buy",
                "order_type": "limit",
                "time_in_force": "day",
                "quantity": quantity,
                "price": price,
            }
        )
        assert web.until(lambda message: message["type"] == "exec" and message["exec_type"] == kind) is not None
    web.close()
    guest = eventually(lambda: browser.account()[2], lambda body: body["positions"] != [])
    assert guest["cash"] == "99800.00"
    assert guest["positions"] == [{"symbol": "TESTB", "quantity": 10, "reserved": 0, "average_cost": "20.0000"}] or (
        guest["positions"][0]["quantity"] == 10
    )
    executions = eventually(
        lambda: browser.request("GET", "/api/v1/executions")[2]["executions"], lambda rows: len(rows) == 3
    )
    assert sorted(row["exec_type"] for row in executions) == ["accepted", "accepted", "trade"]

    # Signed in, and both kept.
    assert browser.sign_in(github)[0] == "/?auth=merge"
    status, _, merged = browser.request("POST", "/api/v1/auth/merge", {"keep": "both"})
    assert status == 200, merged
    assert merged["account"]["name"] == "fake-merger"
    assert merged["cash"] == "199800.00"
    assert [(row["symbol"], row["quantity"]) for row in merged["positions"]] == [("TESTB", 10)]
    # The history is the guest's and the account's, read together; the open bid is there.
    after = eventually(
        lambda: browser.request("GET", "/api/v1/executions")[2]["executions"], lambda rows: len(rows) >= 3
    )
    assert sorted(row["exec_id"] for row in after) == sorted(row["exec_id"] for row in executions)
    open_orders = eventually(
        lambda: browser.request("GET", "/api/v1/orders")[2]["orders"], lambda rows: len(rows) == 1
    )
    assert [(row["price"], row["leaves"]) for row in open_orders] == [("19.50", 7)]
    # And the bid the guest left still trades, for the person: 7 more shares, 136.50 less cash.
    seller.send("D", [(11, "m2"), (55, "TESTB"), (54, 2), (38, 7), (40, 2), (44, "19.50"), (59, 0)])
    final = eventually(
        lambda: first.account()[2],
        lambda body: body["positions"] and body["positions"][0]["quantity"] == 17 and body["cash"] == "199663.50",
        seconds=20,
    )
    assert final["cash"] == "199663.50"
    assert [(row["symbol"], row["quantity"]) for row in final["positions"]] == [("TESTB", 17)]
    seller.close()

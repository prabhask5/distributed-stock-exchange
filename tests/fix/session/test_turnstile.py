"""Spec 13: guest accounts behind Cloudflare Turnstile, against the real gateway and a
stand-in for Cloudflare: a guest is made for a token Cloudflare says is good, and the
terminal is told which widget to show."""

import json
import pathlib
import sys
import urllib.error
import urllib.request

import pytest

from conftest import ORIGIN, Exchange

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[2] / "fakes" / "turnstile"))
from fake_turnstile import SECRET, SITE_KEY, FakeTurnstile  # noqa: E402


@pytest.fixture(scope="module")
def cloudflare():
    fake = FakeTurnstile()
    yield fake
    fake.stop()


@pytest.fixture(scope="module")
def exchange(cloudflare):
    made = Exchange(
        gateway_settings={
            "DSE_TURNSTILE_SECRET": SECRET,
            "DSE_TURNSTILE_SITE_KEY": SITE_KEY,
            "DSE_TURNSTILE_URL": cloudflare.url,
        }
    )
    yield made
    made.stop()


def guest(exchange, body):
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=json.dumps(body).encode(),
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    try:
        with urllib.request.urlopen(request, timeout=10) as answer:
            return answer.status, json.loads(answer.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def test_the_terminal_is_told_which_widget_to_show_and_its_pages_let_it_in(exchange):
    with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/config", timeout=10) as answer:
        assert json.loads(answer.read()) == {
            "v": 1,
            "github": False,
            "turnstile_site_key": SITE_KEY,
            "fix_comp_id": "DSE",
            "fix_tls": False,
        }


def test_a_guest_is_made_for_a_token_cloudflare_says_is_good_and_for_no_other(exchange, cloudflare):
    assert guest(exchange, {}) == (403, {"v": 1, "type": "error", "error": "verification needed"})
    assert cloudflare.asked == []
    assert guest(exchange, {"turnstile": "made-up"}) == (403, {"v": 1, "type": "error", "error": "verification failed"})

    cloudflare.good.add("FAKE-TOKEN-1")
    status, body = guest(exchange, {"turnstile": "FAKE-TOKEN-1"})
    assert status == 200 and body["account"]["kind"] == "guest"
    assert cloudflare.asked[-1]["secret"] == SECRET and cloudflare.asked[-1]["remoteip"] == "127.0.0.1"
    # The same token again: Cloudflare takes one once.
    assert guest(exchange, {"turnstile": "FAKE-TOKEN-1"})[0] == 403

"""§ Web API: the gateway's HTTP listener: the public status, the published documents, the
security headers, and no terminal where none is installed."""

import json
import time
import urllib.error
import urllib.request


def get(exchange, path):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}{path}", timeout=5) as answer:
            return answer.status, dict(answer.headers), answer.read().decode()
    except urllib.error.HTTPError as error:
        return error.code, dict(error.headers), error.read().decode()


def test_the_status_says_the_gateway_is_ready(exchange):
    status, headers, body = get(exchange, "/api/v1/status")
    assert (status, body) == (200, "ok\n")
    assert headers["X-Content-Type-Options"] == "nosniff"
    assert headers["Cache-Control"] == "no-store"


def test_what_the_api_does_not_have_is_not_found_and_there_is_no_terminal_here(exchange):
    status, headers, body = get(exchange, "/api/v1/accounts")
    assert status == 404
    assert headers["Content-Type"] == "application/json"
    assert body == '{"v":1,"type":"error","error":"not found"}'
    status, _, _ = get(exchange, "/")
    assert status == 404


def test_the_markets_and_instruments_are_listed_with_their_phase_and_bands(exchange):
    import json
    import time

    # The bands come with the first statistics of each symbol, a moment after the start.
    deadline = time.monotonic() + 30
    while True:
        status, headers, body = get(exchange, "/api/v1/instruments")
        assert status == 200, body
        listed = json.loads(body)
        if all("upper_band" in each for each in listed["instruments"]) or time.monotonic() > deadline:
            break
        time.sleep(0.2)
    assert headers["Content-Type"] == "application/json"
    assert listed["v"] == 1
    assert [each["symbol"] for each in listed["instruments"]] == ["TESTA", "TESTB"]
    first = listed["instruments"][0]
    assert first["name"] == "Example A"
    assert first["market"] == "main"
    assert first["phase"] == "continuous"
    assert first["reference_price"] == "100.00"
    assert float(first["lower_band"]) < 100 < float(first["upper_band"])
    assert first["round_lot"] >= 1 and first["ticks"]

    status, _, body = get(exchange, "/api/v1/markets")
    assert status == 200
    assert json.loads(body) == {"v": 1, "markets": [{"name": "main", "phase": "continuous", "instruments": 2}]}


def test_the_topology_says_who_is_running_and_which_gateway_answers(exchange):
    """§ Web API: `GET /api/v1/topology`, from what the engine, the data service and the gateway
    say of themselves on DDS."""
    deadline = time.monotonic() + 20
    while True:
        with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/topology", timeout=10) as answer:
            body = json.loads(answer.read())
        kinds = [node["kind"] for node in body["nodes"]]
        if kinds == ["engine", "gateway", "data-service"] and all(node["health"] == "ready" for node in body["nodes"]):
            break
        assert time.monotonic() < deadline, body
        time.sleep(0.3)
    engine, gateway, data = body["nodes"]
    assert engine["markets"] == ["main"]
    assert gateway["self"] is True and gateway["fix_sessions"] >= 0 and gateway["web_connections"] >= 0
    assert data["leads"] is True and "leads" not in gateway
    assert "markets" not in gateway and "self" not in data and "fix_sessions" not in engine
    assert all(isinstance(node["messages_per_second"], int) and node["name"] for node in body["nodes"])


def test_a_page_of_the_terminal_and_every_answer_carry_the_security_headers(tmp_path):
    """§ Security, through the gateway as it runs: a terminal's page has the content security
    policy, and it and the API's answers the headers every response has."""
    from conftest import Exchange

    (tmp_path / "assets").mkdir()
    (tmp_path / "index.html").write_text("<!doctype html><title>FAKE terminal</title>")
    (tmp_path / "assets" / "app-FAKE1234.js").write_text("export {};")
    exchange = Exchange(gateway_settings={"DSE_WEB_DIR": str(tmp_path)})
    try:
        everywhere = {
            "X-Content-Type-Options": "nosniff",
            "Referrer-Policy": "no-referrer",
            "Strict-Transport-Security": "max-age=31536000; includeSubDomains",
        }
        policy = (
            "default-src 'self'; script-src 'self'; style-src 'self'; "
            "img-src 'self' data: https://avatars.githubusercontent.com; connect-src 'self'; "
            "base-uri 'none'; form-action 'self'; frame-ancestors 'none'"
        )
        for path, status, cache in (
            ("/", 200, "no-cache"),
            ("/markets/QUILO", 200, "no-cache"),
            ("/assets/app-FAKE1234.js", 200, "public, max-age=31536000, immutable"),
            ("/api/v1/status", 200, "no-store"),
            ("/api/v1/markets", 200, None),
            ("/api/v1/account", 401, None),
            ("/api/v1/nothing", 404, None),
        ):
            got, headers, body = get(exchange, path)
            assert got == status, path
            for name, value in everywhere.items():
                assert headers.get(name) == value, (path, name)
            if not path.startswith("/api/"):
                assert headers["Content-Security-Policy"] == policy, path
                assert "unsafe" not in headers["Content-Security-Policy"]
            if cache:
                assert headers["Cache-Control"] == cache, path
        # A page of the terminal is the terminal, whatever its path.
        assert "FAKE terminal" in get(exchange, "/markets/QUILO")[2]
    finally:
        exchange.stop()


def test_an_exchange_told_of_no_origin_is_used_from_its_own_pages_and_no_other_sites():
    """§ Web API: with no `DSE_ALLOWED_ORIGINS` the gateway's own address is the origin that
    is its pages': what `docker run` gives can be used at once, and still not from elsewhere."""
    from conftest import Exchange
    from wsclient import WebSocket

    exchange = Exchange(gateway_settings={"DSE_ALLOWED_ORIGINS": ""})
    try:
        port = exchange.http_ports[0]
        own = f"http://127.0.0.1:{port}"

        def guest(origin):
            request = urllib.request.Request(
                f"{own}/api/v1/auth/guest",
                data=b"{}",
                headers={"Content-Type": "application/json", **({"Origin": origin} if origin else {})},
                method="POST",
            )
            try:
                with urllib.request.urlopen(request, timeout=10) as answer:
                    return answer.status, answer.headers["Set-Cookie"].split(";")[0]
            except urllib.error.HTTPError as error:
                return error.code, None

        for origin in ("https://evil.example.com", f"http://localhost:{port}", f"http://127.0.0.1:{port + 1}", None):
            assert guest(origin)[0] == 403, origin
        status, cookie = guest(own)
        assert status == 200
        for origin, expected in ((own, "ack"), ("https://evil.example.com", "error")):
            web = WebSocket(port, {"Cookie": cookie, "Origin": origin})
            web.send({"type": "subscribe", "v": 1, "id": "s1", "channels": ["account"]})
            assert web.receive()["type"] == expected, origin
            web.close()
    finally:
        exchange.stop()


def test_behind_a_tunnel_and_a_proxy_each_visitor_has_limits_of_their_own():
    """§ Security, the public instance's way in: a tunnel's container and then the proxy's, neither with
    an address that lasts. The visitor is in the tunnel's own header, which only they can write."""
    from conftest import ORIGIN, Exchange

    def guest(exchange, visitor):
        request = urllib.request.Request(
            f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
            data=b"{}",
            headers={
                "Content-Type": "application/json",
                "Origin": ORIGIN,
                "CF-Connecting-IP": visitor,
                "X-Forwarded-For": "127.0.0.9",  # the tunnel, which is whom the proxy saw
            },
            method="POST",
        )
        try:
            with urllib.request.urlopen(request, timeout=10) as answer:
                return answer.status
        except urllib.error.HTTPError as error:
            return error.code

    limit = {"DSE_GUESTS_PER_HOUR": "1", "DSE_TRUSTED_PROXIES": "10.0.0.0/8,127.0.0.0/8"}
    exchange = Exchange(gateway_settings={**limit, "DSE_CLIENT_ADDRESS_HEADER": "CF-Connecting-IP"})
    try:
        assert [guest(exchange, visitor) for visitor in ("203.0.113.7", "198.51.100.4", "2001:db8::1")] == [200] * 3
        assert guest(exchange, "203.0.113.7") == 429
        assert "DSE_CLIENT_ADDRESS_HEADER" not in (exchange.directory / "gateway-0.log").read_text()
    finally:
        exchange.stop()
    # Without the header's name the proxy's word for everyone is the tunnel: the log says what to set.
    exchange = Exchange(gateway_settings=limit)
    try:
        assert guest(exchange, "203.0.113.7") == 200
        assert guest(exchange, "198.51.100.4") == 429
        # The log is written by a thread of its own, a moment later.
        log = exchange.directory / "gateway-0.log"
        deadline = time.monotonic() + 10
        while "set DSE_CLIENT_ADDRESS_HEADER" not in log.read_text() and time.monotonic() < deadline:
            time.sleep(0.1)
        assert "set DSE_CLIENT_ADDRESS_HEADER" in log.read_text()
    finally:
        exchange.stop()

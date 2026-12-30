"""§ Web API: docs/openapi.json, which clients are generated from, says what the exchange does. It
has every route the gateway has and no other, and what a running exchange answers, to a visitor, a
guest and a token, is an answer it describes."""

import json
import pathlib
import re
import time
import urllib.error
import urllib.request

from conftest import ORIGIN
from fixclient import has
from wsclient import WebSocket

ROOT = pathlib.Path(__file__).parents[3]
API = json.loads((ROOT / "docs" / "openapi.json").read_text())
OPERATIONS = {(method, path): said for path, item in API["paths"].items() for method, said in item.items()}


def resolve(node):
    while "$ref" in node:
        at = API
        for part in node["$ref"].removeprefix("#/").split("/"):
            at = at[part]
        node = at
    return node


def wrong(value, schema, where="the body"):
    """What is wrong with a value by its schema: as much of JSON Schema as the description uses. A
    member it does not name is wrong too: the description is of everything there is."""
    schema = resolve(schema)
    kinds = {"object": dict, "array": list, "string": str, "integer": int, "boolean": bool, "number": (int, float)}
    kind = schema["type"]
    if not isinstance(value, kinds[kind]) or (kind == "integer" and isinstance(value, bool)):
        return [f"{where} is no {kind}: {value!r}"]
    found = []
    if "enum" in schema and value not in schema["enum"]:
        found.append(f"{where} is {value!r}, none of {schema['enum']}")
    if "const" in schema and value != schema["const"]:
        found.append(f"{where} is {value!r}, not {schema['const']!r}")
    if kind == "integer" and value < schema.get("minimum", value):
        found.append(f"{where} is {value}, less than {schema['minimum']}")
    if kind == "object":
        found += [f"{where} lacks {name}" for name in schema.get("required", []) if name not in value]
        for name, member in value.items():
            known = schema["properties"].get(name)
            found += wrong(member, known, f"{where}.{name}") if known else [f"{where} has {name}, which is not described"]
    if kind == "array":
        for index, item in enumerate(value):
            found += wrong(item, schema["items"], f"{where}[{index}]")
    return found


class NoRedirect(urllib.request.HTTPRedirectHandler):
    def redirect_request(self, *_):
        return None


def ask(exchange, method, path, query="", body=None, **headers):
    """Calls an endpoint and holds the answer to the description; its status and body."""
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1{path}{query}",
        data=None if body is None else json.dumps(body).encode(),
        headers={name.replace("_", "-"): value for name, value in headers.items()},
        method=method.upper(),
    )
    try:
        with urllib.request.build_opener(NoRedirect).open(request, timeout=15) as answer:
            status, kind, text = answer.status, answer.headers["Content-Type"], answer.read().decode()
    except urllib.error.HTTPError as error:
        status, kind, text = error.code, error.headers["Content-Type"], error.read().decode()
    said = OPERATIONS[method, path]["responses"].get(str(status))
    assert said is not None, f"{method} {path}{query} answered {status}, which is not described: {text}"
    content = resolve(said).get("content", {})
    if "application/json" in content:
        assert kind == "application/json"
        parsed = json.loads(text)
        assert wrong(parsed, content["application/json"]["schema"]) == [], f"{method} {path}{query}: {text}"
        return status, parsed
    return status, text


def test_it_describes_every_route_of_the_gateway_and_no_other():
    routes = set()
    web = (ROOT / "fix-gateway/src/api/web.cpp").read_text()
    for path, method in re.findall(r'Route\{\.path = "([^"]+)", \.method = "([A-Z]+)"', web):
        routes.add((method.lower(), path))
    assert len(routes) > 15
    process = (ROOT / "fix-gateway/src/process.cpp").read_text()
    routes |= {("get", path) for path in re.findall(r'k\w+Path = "/api/v1(/[^"]+)"', process)}
    listener = (ROOT / "fix-gateway/src/http/http.cpp").read_text()
    routes |= {("get", path) for path in re.findall(r'app\.(?:get|ws<\w+>)\("/api/v1(/[^"]+)"', listener)}
    assert set(OPERATIONS) == routes


def test_every_name_it_uses_is_there_and_every_operation_has_its_own():
    for reference in re.findall(r'"\$ref": "([^"]+)"', json.dumps(API)):
        assert resolve({"$ref": reference})
    names = [said["operationId"] for said in OPERATIONS.values()]
    assert len(set(names)) == len(names)


def test_its_examples_are_what_it_says():
    checked = 0
    for said in OPERATIONS.values():
        for answer in said["responses"].values():
            for content in resolve(answer).get("content", {}).values():
                if "example" in content:
                    assert wrong(content["example"], content["schema"]) == []
                    checked += 1
    assert checked >= 15


def test_what_anyone_may_ask_is_answered_as_described(exchange):
    for path in ("/status", "/config", "/markets", "/instruments", "/topology", "/leaderboard"):
        assert ask(exchange, "get", path)[0] == 200, path
    for period in ("day", "week", "month", "all"):
        assert ask(exchange, "get", "/leaderboard", f"?period={period}")[0] == 200, period
    assert ask(exchange, "get", "/leaderboard", "?period=year")[0] == 400
    for path in ("/news", "/traders", "/exchange/history"):
        # Told by the data service, and until then not there to be asked for.
        deadline = time.monotonic() + 30
        while ask(exchange, "get", path)[0] == 503 and time.monotonic() < deadline:
            time.sleep(0.5)
        assert ask(exchange, "get", path)[0] == 200, path
    assert ask(exchange, "get", "/movers", "?symbol=TESTA&seconds=300")[0] == 200
    assert ask(exchange, "get", "/movers", "?symbol=TESTA&seconds=301")[0] == 400
    assert ask(exchange, "get", "/traders/one", "?id=nobody")[0] == 404
    # What only the owner may do is not there for anyone else.
    assert ask(exchange, "get", "/stories")[0] == 404
    interval = next(each for each in OPERATIONS["get", "/candles"]["parameters"] if each["name"] == "interval")
    for seconds in interval["schema"]["enum"]:
        assert ask(exchange, "get", "/candles", f"?symbol=TESTA&interval={seconds}")[0] == 200, seconds
    times = "&from=2026-12-01T00:00:00Z&to=2026-12-02T00:00:00.000000Z"
    assert ask(exchange, "get", "/candles", f"?symbol=TESTA{times}")[0] == 200
    assert ask(exchange, "get", "/candles", "?symbol=TESTA&interval=7")[0] == 400
    assert ask(exchange, "get", "/candles")[0] == 400
    assert ask(exchange, "get", "/trades", "?symbol=TESTA")[0] == 200
    assert ask(exchange, "get", "/trades", "?symbol=TESTA&before=x")[0] == 400
    # No sign-in with GitHub is set up here.
    assert ask(exchange, "get", "/auth/github")[0] == 404
    assert ask(exchange, "get", "/auth/github/callback")[0] == 404
    for (method, path), said in OPERATIONS.items():
        if "401" in said["responses"] and method == "get":
            assert ask(exchange, method, path)[0] == 401, path


def guest(exchange):
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[0]}/api/v1/auth/guest",
        data=b"{}",
        headers={"Origin": ORIGIN, "Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(request, timeout=10) as answer:
        assert wrong(json.loads(answer.read()), {"$ref": "#/components/schemas/AccountView"}) == []
        return answer.headers["Set-Cookie"].split(";")[0]


def test_who_is_not_signed_in_or_not_on_a_page_of_the_exchange_is_refused_as_described(exchange):
    json_text = {"Content_Type": "application/json"}
    for (method, path), said in OPERATIONS.items():
        if method == "get":
            continue
        body = {"keep": "both", "self_trade": "cancel_both"}
        query = "?id=1" if method == "delete" else ""
        assert ask(exchange, method, path, query, body, Origin=ORIGIN, Content_Type="text/plain")[0] == 415, path
        assert ask(exchange, method, path, query, body, Origin="https://example.org", **json_text)[0] == 403, path
        if "401" in said["responses"]:
            assert ask(exchange, method, path, query, body, Origin=ORIGIN, **json_text)[0] == 401, path


def test_what_an_account_asks_and_changes_is_answered_as_described(exchange):
    cookie = guest(exchange)
    page = {"Cookie": cookie, "Origin": ORIGIN, "Content_Type": "application/json"}

    status, made = ask(exchange, "post", "/credentials/tokens", body={"label": "to trade"}, **page)
    assert status == 201
    token = {"Authorization": f"Bearer {made['secret']}"}
    status, made = ask(exchange, "post", "/credentials/tokens", body={"scope": "read"}, **page)
    assert status == 201
    reader = {"Authorization": f"Bearer {made['secret']}"}
    status, credential = ask(exchange, "post", "/credentials/fix", body={"cancel_on_disconnect": False}, **page)
    assert status == 201

    # Something on every page of the account: a trade, and an order that is open.
    seller = exchange.session(exchange.trader(shares={"TESTB": 100}))
    seller.send("D", [(11, "openapi"), (55, "TESTB"), (54, 2), (38, 10), (40, 2), (44, "20.00"), (59, 0)])
    has(seller.told(), {35: "8", 150: "0"})
    web = WebSocket(exchange.http_ports[0], {"Cookie": cookie, "Origin": ORIGIN})
    order = {"type": "order.new", "v": 1, "symbol": "TESTB", "side": "buy", "order_type": "limit"}
    for name, price, kind in (("o1", "20.00", "trade"), ("o2", "18.00", "accepted")):
        web.send({**order, "id": name, "time_in_force": "day", "quantity": 10, "price": price})
        assert web.until(lambda message, kind=kind: message["type"] == "exec" and message["exec_type"] == kind)
    deadline = time.monotonic() + 15
    while not ask(exchange, "get", "/executions", **token)[1]["executions"]:
        assert time.monotonic() < deadline
        time.sleep(0.1)

    for who in (token, reader, page):
        assert ask(exchange, "get", "/account", **who)[1]["positions"]
        for query in ("", "?status=all", "?status=all&symbol=TESTB"):
            assert ask(exchange, "get", "/orders", query, **who)[1]["orders"]
        assert ask(exchange, "get", "/leaderboard", **who)[0] == 200
        assert ask(exchange, "get", "/account/history", **who)[0] == 200
        assert ask(exchange, "get", "/stories", **who)[0] == 404
        assert ask(exchange, "get", "/credentials/tokens", **who)[1]["credentials"]
        assert ask(exchange, "get", "/credentials/fix", **who)[1]["credentials"]
    assert ask(exchange, "get", "/orders", "?status=closed", **token)[0] == 400
    assert ask(exchange, "get", "/executions", "?before=0", **token)[0] == 400
    assert ask(exchange, "get", "/trades", "?symbol=TESTB")[1]["trades"]

    changes = OPERATIONS["patch", "/account/settings"]["requestBody"]["content"]["application/json"]["schema"]
    for mode in resolve(changes)["properties"]["self_trade"]["enum"]:
        status, account = ask(exchange, "patch", "/account/settings", body={"self_trade": mode}, **page)
        assert (status, account["self_trade"]) == (200, mode)
    assert ask(exchange, "patch", "/account/settings", body={"self_trade": "account"}, **page)[0] == 400
    assert ask(exchange, "patch", "/account/settings", body={"self_trade": "cancel_both"}, **reader)[0] == 403
    assert ask(exchange, "post", "/credentials/tokens", body={"scope": "all"}, **page)[0] == 400
    assert ask(exchange, "post", "/auth/merge", body={"keep": "neither"}, **page)[0] == 400
    assert ask(exchange, "post", "/auth/merge", body={"keep": "both"}, **page)[0] == 409

    assert ask(exchange, "delete", "/credentials/fix", "?id=x", **page)[0] == 400
    assert ask(exchange, "delete", "/credentials/tokens", f"?id={credential['credential']['id']}", **page)[0] == 404
    assert ask(exchange, "delete", "/credentials/fix", f"?id={credential['credential']['id']}", **page)[0] == 200
    assert ask(exchange, "post", "/account/reset", body={}, **token)[1]["positions"] == []
    assert ask(exchange, "post", "/auth/logout", body={}, **page)[0] == 200
    assert ask(exchange, "get", "/account", **page)[0] == 401
    web.close()
    seller.close()

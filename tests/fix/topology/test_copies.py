"""§ Data service, "Copies": several data services are one. One leads and records, the others follow it
live and answer what is only read, and one of them leads when it is gone."""

import json
import shutil
import signal
import sqlite3
import subprocess
import time
import urllib.error
import urllib.request

from conftest import BUILD, ORIGIN, Exchange, free_port
from test_topology import guest, trading


def ask(exchange, path, cookie, gateway=0):
    request = urllib.request.Request(
        f"http://127.0.0.1:{exchange.http_ports[gateway]}{path}", headers={"Cookie": cookie, "Origin": ORIGIN}
    )
    with urllib.request.urlopen(request, timeout=20) as answer:
        return json.loads(answer.read())


def data_services(exchange):
    return [name for name in exchange.started if name.startswith("data-service")]


def leader(exchange, within=20):
    """The data service that leads, once there is exactly one and everybody else follows it."""
    deadline = time.monotonic() + within
    while time.monotonic() < deadline:
        leads = {name: exchange.metric(name, "dse_data_leads") for name in data_services(exchange)}
        if sorted(leads.values(), key=lambda value: value or 0)[-1] == 1 and list(leads.values()).count(1) == 1:
            return next(name for name, value in leads.items() if value == 1)
        time.sleep(0.05)
    raise AssertionError(exchange.logs())


def in_step(exchange, copies, within=20):
    """Waits until so many copies have everything that the one that leads has."""
    deadline = time.monotonic() + within
    while exchange.metric(leader(exchange), "dse_data_copies_in_step") != copies:
        assert time.monotonic() < deadline, exchange.logs()
        time.sleep(0.05)


class Trader:
    """A guest who buys what a FIX client sells, and knows what it was told of."""

    def __init__(self, exchange):
        self.exchange = exchange
        self.cookie = guest(exchange)
        self.web, _ = trading(exchange, self.cookie, gateway=0)
        self.seller = exchange.session(exchange.trader({"TESTA": 100_000}))
        self.orders = 0
        self.told = set()

    def trade(self):
        self.orders += 1
        self.seller.send(
            "D", [(11, f"s-{self.orders}"), (55, "TESTA"), (54, 2), (38, 1), (40, 2), (44, "100"), (59, 1)]
        )
        self.web.send(
            {"type": "order.new", "v": 1, "id": f"o{self.orders}", "symbol": "TESTA", "side": "buy",
             "order_type": "limit", "time_in_force": "day", "quantity": 1, "price": "100.00"}
        )
        fill = self.web.until(lambda message: message.get("exec_type") == "trade", timeout=20)
        assert fill is not None, self.exchange.logs()
        self.told.add(fill["trade_id"])

    def check(self, within=20):
        """The record has every fill that was told, and the cash that they make."""
        deadline = time.monotonic() + within
        while True:
            found, before = set(), ""
            while before is not None:
                page = ask(self.exchange, f"/api/v1/executions{'?before=' + before if before else ''}", self.cookie)
                found |= {one["trade_id"] for one in page["executions"] if one["exec_type"] == "trade"}
                before = page.get("next")
            if found == self.told:
                break
            assert time.monotonic() < deadline, (sorted(found ^ self.told), self.exchange.logs())
            time.sleep(0.1)
        account = ask(self.exchange, "/api/v1/account", self.cookie)
        assert account["cash"] == f"{100_000 - 100 * len(self.told)}.00"

    def close(self):
        self.web.close()
        self.seller.close()


def test_copies_answer_what_is_only_read_and_the_one_that_leads_answers_when_they_are_gone():
    exchange = Exchange(data_services=3)
    try:
        in_step(exchange, 2)
        trader = Trader(exchange)
        for _ in range(5):
            trader.trade()
        trader.check()
        first = leader(exchange)
        others = [name for name in data_services(exchange) if name != first]
        before = {name: exchange.metric(name, "dse_data_answered") for name in others}
        for _ in range(20):
            assert ask(exchange, "/api/v1/executions", trader.cookie)["executions"]
        after = {name: exchange.metric(name, "dse_data_answered") for name in others}
        # Each in turn, and none of it at the one that has the orders to record.
        for name in others:
            assert after[name] - before[name] >= 10, (before, after)
        # A copy that dies with a question costs a second, and no answer.
        for name in others:
            exchange.end(name, kill=True)
            for _ in range(4):
                assert ask(exchange, "/api/v1/executions", trader.cookie)["executions"]
        trader.trade()
        trader.check()
        trader.close()
    finally:
        exchange.stop()


def test_another_copy_leads_when_the_one_that_led_is_killed_and_nothing_is_lost():
    exchange = Exchange(data_services=2)
    try:
        in_step(exchange, 1)
        trader = Trader(exchange)
        for turn in range(3):
            for _ in range(5):
                trader.trade()
            gone = leader(exchange)
            exchange.end(gone, kill=True)
            # Orders do not wait for it: the engines and the gateway go on by themselves.
            began = time.monotonic()
            for _ in range(5):
                trader.trade()
            assert time.monotonic() - began < 1.5, exchange.logs()
            # The other has it all, takes new accounts, and the people who had one are known.
            newcomer = Trader(exchange)
            assert leader(exchange) != gone
            newcomer.trade()
            trader.check()
            newcomer.check()
            newcomer.close()
            if turn == 1:
                # This time its disk is lost with it: it comes back with nothing, and is given all.
                shutil.rmtree(exchange.started[gone][2]["DSE_DATA_DIR"])
            exchange.again(gone)
            in_step(exchange, 1)
        trader.check()
        trader.close()
    finally:
        exchange.stop()


def test_one_that_stood_still_does_not_lead_beside_the_other():
    exchange = Exchange(data_services=2)

    def stand_still(name, seconds):
        process = exchange.started[name][0]
        process.send_signal(signal.SIGSTOP)
        time.sleep(seconds)
        process.send_signal(signal.SIGCONT)

    def both_lead_for(seconds):
        # How long more than one of them says that it leads, from now on.
        both, last = 0.0, time.monotonic()
        until = last + seconds
        while last < until:
            time.sleep(0.02)
            leads = [exchange.metric(name, "dse_data_leads") for name in data_services(exchange)]
            now = time.monotonic()
            both += now - last if leads.count(1) > 1 else 0
            last = now
        return both

    try:
        in_step(exchange, 1)
        trader = Trader(exchange)
        trader.trade()
        first = leader(exchange)
        second = next(name for name in data_services(exchange) if name != first)
        # The one that follows: when it goes on, the other has let go of it, and still leads.
        stand_still(second, 7)
        assert both_lead_for(6) < 0.5, exchange.logs()
        in_step(exchange, 1)
        assert leader(exchange) == first, exchange.logs()
        trader.trade()
        trader.check()
        # The one that leads: the other does since, and it follows as soon as it goes on.
        stand_still(first, 7)
        assert both_lead_for(6) < 1.5, exchange.logs()
        in_step(exchange, 1)
        assert leader(exchange) == second, exchange.logs()
        trader.trade()
        trader.check()
        trader.close()
    finally:
        exchange.stop()


def test_one_that_is_stopped_hands_over_at_once():
    exchange = Exchange(data_services=2)
    try:
        in_step(exchange, 1)
        trader = Trader(exchange)
        trader.trade()
        first = leader(exchange)
        exchange.end(first)
        ended = time.monotonic()
        second = leader(exchange)
        assert second != first
        assert time.monotonic() - ended < 1.0, exchange.logs()
        trader.trade()
        trader.check()
        # And alone: what is committed by one of two that may never come back is still there for it.
        exchange.end(second)
        exchange.again(second)
        trader.trade()
        trader.check()
        exchange.again(first)
        in_step(exchange, 1)
        trader.check()
        trader.close()
    finally:
        exchange.stop()


def test_what_is_rebuilt_in_one_while_all_are_stopped_reaches_the_others():
    exchange = Exchange(data_services=2)
    try:
        in_step(exchange, 1)
        trader = Trader(exchange)
        trader.trade()
        trader.check()
        names = data_services(exchange)
        for name in names:
            exchange.end(name)
        files = {name: exchange.started[name][2]["DSE_DATA_DIR"] + "/dse.db" for name in names}
        for file in files.values():
            with sqlite3.connect(file) as database:
                database.execute("UPDATE balances SET cash = cash + 1")
        rebuilt = subprocess.run(
            [BUILD / "data-service/dse-data-service", "rebuild"],
            env={**exchange.environment, **exchange.started[names[1]][2]},
            capture_output=True, text=True, timeout=60, check=True,
        )
        assert "were rebuilt" in rebuilt.stdout
        # The one that was not rebuilt is there first, and is given the other's all the same.
        for name in names:
            exchange.start(exchange.started[name][1], name, **exchange.started[name][2])
        in_step(exchange, 1, within=40)
        assert leader(exchange) == names[1]
        held = []
        for file in files.values():
            with sqlite3.connect(f"file:{file}?mode=ro", uri=True) as database:
                held.append(database.execute("SELECT account_id, cash FROM balances ORDER BY 1").fetchall())
        assert held[0] == held[1]
        trader.check()
        trader.close()
    finally:
        exchange.stop()


def test_a_copy_that_the_data_service_was_not_told_of_waits_and_two_by_themselves_say_so():
    """The settings are changed one app after the other: until all have them, one still leads."""
    exchange = Exchange()
    try:
        trader = Trader(exchange)
        trader.trade()
        _, binary, settings, _ = exchange.started["data-service"]
        ports = [settings["DSE_DISCOVERY_SERVER"], f"127.0.0.1:{free_port()}"]
        second = {**settings, "DSE_DATA_DIR": str(exchange.directory / "data-2"), "DSE_NODE_NAME": "data-service-2",
                  "DSE_DISCOVERY": ",".join(ports), "DSE_DISCOVERY_SERVER": ports[1]}
        exchange.start(binary, "data-service-2", **second)
        time.sleep(25)  # longer than it waits for one that is only late
        assert exchange.metric("data-service-2", "dse_data_leads") == 0
        assert "another data service leads, which was not told of this one" in health(exchange, "data-service-2")
        trader.trade()
        # Now the first is told: the two are copies, and the one that has the record leads.
        exchange.end("data-service")
        exchange.started["data-service"] = (*exchange.started["data-service"][:2], {**settings, "DSE_DISCOVERY": ",".join(ports)}, 0)
        exchange.start(binary, "data-service", **exchange.started["data-service"][2])
        in_step(exchange, 1, within=40)
        assert leader(exchange) == "data-service"
        trader.trade()
        trader.check()
        # And two that each believe to be alone say that something is wrong.
        exchange.end("data-service-2")
        exchange.start(binary, "data-service-2", **{**second, "DSE_DISCOVERY": ports[0], "DSE_DATA_DIR": str(exchange.directory / "data-3")})
        deadline = time.monotonic() + 30
        while "another data service leads this exchange too" not in health(exchange, "data-service-2"):
            assert time.monotonic() < deadline, exchange.logs()
            time.sleep(0.2)
        trader.close()
    finally:
        exchange.stop()


def health(exchange, name):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{exchange.started[name][3]}/health", timeout=5) as answer:
            return answer.read().decode()
    except urllib.error.HTTPError as answer:
        return answer.read().decode()
    except OSError:
        return ""  # it is only starting


def test_who_is_there_stays_known_after_every_data_service_was_restarted_and_who_dies_does_not():
    """Each data service is also a discovery server (§ Messaging). With every one of them new, nobody is
    left who met the others first, and that must not cost anybody a peer who is there, nor keep one
    who is gone."""
    exchange = Exchange(gateways=2, data_services=2)
    try:
        everybody = ["engine-0", "gateway-0", "gateway-1", *data_services(exchange)]

        def peers(of):
            return {name: exchange.metric(name, "dse_dds_participants") for name in of}

        def settle(expected, within=20):
            deadline = time.monotonic() + within
            while (now := peers(expected)) != expected:
                assert time.monotonic() < deadline, f"{now} and not {expected}\n{exchange.logs()}"
                time.sleep(0.2)

        # Discovery servers are not counted: of the three others each sees two, a data service three.
        all_there = {name: 3 if name.startswith("data") else 2 for name in everybody}
        settle(all_there)
        for name in data_services(exchange):
            exchange.end(name, kill=True)
            exchange.again(name)
            settle(all_there)

        # Longer than anything takes to be let go of.
        until = time.monotonic() + 45
        while time.monotonic() < until:
            now = peers(everybody)
            assert now == all_there, f"{until - time.monotonic():.0f} s early: {now}\n{exchange.logs()}"
            time.sleep(1)

        # One after the other, as whom a server forgot to tell was a matter of who came to it when.
        for gone, name in enumerate(("gateway-1", "engine-0"), start=1):
            exchange.end(name, kill=True)
            del all_there[name]
            settle({left: seen - gone for left, seen in all_there.items()})
    finally:
        exchange.stop()

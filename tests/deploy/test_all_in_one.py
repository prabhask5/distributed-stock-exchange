"""§ Deployment: `dse-all-in-one` runs the three services as one exchange of its own, and is gone
when any of them is."""

import json
import os
import pathlib
import random
import signal
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

import pytest

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[1] / "fix"))
from fixclient import Client, has, open_day  # noqa: E402

BUILD = pathlib.Path(os.environ.get("DSE_BUILD_DIR", "build/dev")).resolve()
PASSWORD = "FAKEPASSWORD-all-in-one"
SEED = f"""
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = {open_day()}
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
"""


def free_port():
    """A port nothing listens on, from below the range the kernel gives out by itself: the
    services of the exchange under test take ports of that range for their health listeners
    a moment later, and one of them once took the port this had just found for the gateway."""
    while True:
        port = random.randrange(20000, 30000)
        with socket.socket() as probe:
            try:
                probe.bind(("127.0.0.1", port))
            except OSError:
                continue
            return port


class AllInOne:
    def __init__(self, mode=None, settings=None):
        self.directory = pathlib.Path(tempfile.mkdtemp(prefix="dse-aio-"))
        (self.directory / "seed").mkdir()
        (self.directory / "seed" / "exchange.toml").write_text(SEED)
        self.health = free_port()
        self.fix = free_port()
        self.http = free_port()
        self.environment = {
            "PATH": os.environ.get("PATH", ""),
            "DSE_DATA_DIR": str(self.directory / "state"),
            "DSE_SEED_DIR": str(self.directory / "seed"),
            "DSE_HEALTH_ADDR": f"127.0.0.1:{self.health}",
            "DSE_FIX_ADDR": f"127.0.0.1:{self.fix}",
            "DSE_HTTP_ADDR": f"127.0.0.1:{self.http}",
            "DSE_JOURNAL_SYNC": "none",
            "DSE_MAX_ORDERS": "10000",
            "DSE_JOURNAL_SEGMENT_RECORDS": "4096",
        }
        if mode is not None:
            self.environment["DSE_MODE"] = mode
        self.environment.update(settings or {})
        self.log = open(self.directory / "log", "w")
        self.process = subprocess.Popen(
            [
                BUILD / "deploy/all-in-one/dse-all-in-one",
                BUILD / "data-service/dse-data-service",
                BUILD / "matching-engine/dse-matching-engine",
                BUILD / "fix-gateway/dse-fix-gateway",
            ],
            env=self.environment,
            stdout=self.log,
            stderr=subprocess.STDOUT,
        )

    def output(self):
        return (self.directory / "log").read_text()

    def ready(self, seconds=90):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline and self.process.poll() is None:
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{self.health}/health", timeout=2) as answer:
                    if answer.status == 200:
                        return True
            except OSError:
                pass
            time.sleep(0.2)
        return False

    def children(self):
        """The process ids of the three services."""
        listed = subprocess.run(
            ["ps", "-o", "pid=,comm=", "--ppid", str(self.process.pid)], capture_output=True, text=True
        ).stdout.split("\n")
        return {line.split()[1]: int(line.split()[0]) for line in listed if line.strip()}

    def stop(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        self.log.close()


@pytest.fixture()
def exchange():
    made = AllInOne()
    yield made
    made.stop()


def test_one_process_is_a_whole_exchange_and_stops_as_one(exchange):
    assert exchange.ready(), exchange.output()
    assert set(exchange.children()) == {"dse-data-servic", "dse-matching-en", "dse-fix-gateway"}

    made = subprocess.run(
        [BUILD / "tests/dse-test-desk", "trader", "7001", PASSWORD],
        env={**exchange.environment, **exchange_discovery(exchange)},
        capture_output=True,
        text=True,
        timeout=60,
        check=True,
    )
    sender = made.stdout.split()[1]
    client = Client(exchange.fix, sender)
    client.logon(PASSWORD)
    assert client.receive()[35] == "A"
    # The gateway is ready when it knows the markets; its orders reach the engine a moment
    # later, and until then it says the exchange is busy.
    for attempt in range(100):
        client.send("D", [(11, f"aio-{attempt}"), (55, "TESTA"), (54, 1), (38, 10), (40, 2), (44, "95.00"), (59, 1)])
        report = client.told()
        if report[150] == "0":
            break
        has(report, {35: "8", 150: "8", 58: "exchange busy"})
        time.sleep(0.1)
    has(report, {35: "8", 150: "0", 39: "0"})

    # The public status of the gateway inside says the exchange is up.
    with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http}/api/v1/status", timeout=5) as answer:
        assert (answer.status, answer.read()) == (200, b"ok\n")

    exchange.process.send_signal(signal.SIGTERM)
    has(client.told(), {35: "5", 58: "gateway restarting"})
    client.close()
    assert exchange.process.wait(timeout=30) == 0, exchange.output()
    assert exchange.children() == {}
    # Each service kept its state in a directory of its own.
    assert (exchange.directory / "state" / "data-service" / "dse.db").exists()
    assert (exchange.directory / "state" / "matching-engine" / "journal").is_dir()


def exchange_discovery(exchange):
    """Where the exchange inside is, as its own log says: a domain and an address it chose."""
    for line in exchange.output().splitlines():
        if "dse-all-in-one: domain " in line:
            words = line.split()
            return {"DSE_DOMAIN_ID": words[words.index("domain") + 1].rstrip(","), "DSE_DISCOVERY": words[-1]}
    raise AssertionError(exchange.output())


def test_when_one_service_dies_the_others_are_stopped_and_the_status_says_so(exchange):
    assert exchange.ready(), exchange.output()
    children = exchange.children()
    os.kill(children["dse-matching-en"], signal.SIGKILL)
    assert exchange.process.wait(timeout=30) != 0
    assert "dse-matching-engine ended (signal 9)" in exchange.output()
    for pid in children.values():
        with pytest.raises(ProcessLookupError):
            os.kill(pid, 0)


def prints(exchange):
    with urllib.request.urlopen(f"http://127.0.0.1:{exchange.http}/api/v1/trades?symbol=TESTA", timeout=5) as answer:
        return json.loads(answer.read())["trades"]


def test_its_market_is_made_unless_it_is_told_not_to():
    """§ Simulator: what `docker run` gives has the simulator's bots trading; `DSE_SIM=off` has none."""
    made = AllInOne()
    try:
        assert made.ready(), made.output()
        deadline = time.monotonic() + 60
        while not prints(made) and time.monotonic() < deadline:
            time.sleep(0.5)
        assert prints(made), made.output()
        assert "simulator on" in made.output()
    finally:
        made.stop()
    quiet = AllInOne(settings={"DSE_SIM": "off"})
    try:
        assert quiet.ready(), quiet.output()
        time.sleep(5)
        assert prints(quiet) == []
        assert "simulator on" not in quiet.output()
    finally:
        quiet.stop()


def test_two_of_them_on_one_host_are_two_exchanges():
    one, two = AllInOne(), AllInOne()
    try:
        assert one.ready() and two.ready(), one.output() + two.output()
        assert exchange_discovery(one) != exchange_discovery(two)
        # Each has heard of its own engine and data service, and of nobody else's.
        for each in (one, two):
            with urllib.request.urlopen(f"http://127.0.0.1:{each.health}/metrics", timeout=2) as answer:
                metrics = answer.read().decode()
            seen = {line.split()[0]: int(line.split()[1]) for line in metrics.splitlines() if line.startswith("dse_dds_")}
            assert seen["dse_dds_discovery_servers"] == 1, metrics
            assert seen["dse_dds_participants"] <= 2, metrics
    finally:
        one.stop()
        two.stop()


def test_as_a_gateway_it_is_the_gateway_and_nothing_else():
    alone = AllInOne(mode="gateway")
    try:
        time.sleep(2)
        assert alone.process.poll() is None
        assert alone.children() == {}
        assert not alone.ready(seconds=3), "a gateway by itself has no market to be ready for"
        alone.process.send_signal(signal.SIGTERM)
        assert alone.process.wait(timeout=30) == 0
    finally:
        alone.stop()


def test_a_mode_it_does_not_know_is_an_error():
    odd = AllInOne(mode="everything")
    try:
        assert odd.process.wait(timeout=10) == 2
        assert "DSE_MODE: 'everything' is not one of all-in-one, gateway" in odd.output()
    finally:
        odd.stop()

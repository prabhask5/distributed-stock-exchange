"""The exchange the FIX suites run against: the three built services on a DDS
domain of their own, one market that trades all day, and FIX credentials made
as the web API will make them (§ Gateway, § Testing)."""

import fcntl
import os
import pathlib
import random
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import time
import urllib.request

import pytest

from fixclient import Client, open_day

BUILD = pathlib.Path(os.environ.get("DSE_BUILD_DIR", "build/dev")).resolve()
PASSWORD = "FAKEPASSWORD-fix-suite"
ORIGIN = "https://exchange.example.com"

# One market that trades all day, with two symbols.
ONE_MARKET = {"main": {"TESTA": "100.00", "TESTB": "20.00"}}


def seed(markets, continuous):
    """The seed file of `markets` (name to {symbol: reference price}), each with so many seconds of
    continuous trading in its day."""
    text = ""
    for number, (name, symbols) in enumerate(markets.items(), start=1):
        text += f"""
[[market]]
id = {number}
name = "{name}"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = {continuous}
closing_call_seconds = 1
closing_cutoff_seconds = 0
"""
        for symbol, price in symbols.items():
            text += f"""
[[instrument]]
symbol = "{symbol}"
market = {number}
name = "Example {symbol[-1]}"
sector = "Technology"
reference_price = "{price}"
volatility = 2000
"""
    return text


PORTS = set()  # those that were given out: free again for the system, and perhaps not used yet


def free_port():
    while True:
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        if port not in PORTS:
            PORTS.add(port)
            return port


DOMAINS = {}  # those this process has, each with the file that says so


def own_domain():
    """A DDS domain no other test on this machine has while this process lives, as the C++ tests take
    theirs, from the same files (tests/fakes/dds_loopback.cpp says why)."""
    for number in random.sample(range(1, 50), 49):
        if number in DOMAINS:
            continue
        held = open(os.path.join(tempfile.gettempdir(), f"dse-test-domain-{number}"), "a")
        try:
            fcntl.flock(held, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError:
            held.close()
            continue
        DOMAINS[number] = held
        return number
    return random.choice(list(DOMAINS))


def healthy(port):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=2) as answer:
            return answer.status == 200
    except OSError:
        return False


class Exchange:
    """The services of an exchange as processes.

    `engines` is what each engine owns (`DSE_MARKETS`), `gateways` how many
    gateways there are, `data_services` how many copies there are of the data
    service, and `order` the order the components are started in (`data`,
    `engine`, `gateway`), each a moment after the one before."""

    def __init__(
        self,
        markets=None,
        engines=("all",),
        gateways=1,
        order=("data", "engine", "gateway"),
        gateway_settings=None,
        data_services=1,
        continuous=None,
    ):
        self.directory = pathlib.Path(tempfile.mkdtemp(prefix="dse-fix-"))
        (self.directory / "seed").mkdir()
        (self.directory / "seed" / "exchange.toml").write_text(seed(markets or ONE_MARKET, continuous or open_day()))
        # Each data service hosts a discovery server, and everybody knows them all.
        discovery = [free_port() for _ in range(data_services)]
        self.fix_ports = [free_port() for _ in range(gateways)]
        self.http_ports = [free_port() for _ in range(gateways)]
        self.fix_port = self.fix_ports[0]
        self.keys = 1000
        self.environment = {
            "PATH": os.environ.get("PATH", ""),
            "DSE_DISCOVERY": ",".join(f"127.0.0.1:{port}" for port in discovery),
            # With a domain of its own, the ports of its participants are its own too.
            "DSE_DOMAIN_ID": str(own_domain()),
        }
        self.processes = []
        self.health = []
        self.started = {}
        for component in order:
            if component == "data":
                for number, port in enumerate(discovery):
                    again = f"-{number + 1}" if number else ""
                    self.start(
                        "data-service/dse-data-service",
                        "data-service" + again,
                        DSE_NODE_NAME="data-service" + again,
                        DSE_DATA_DIR=str(self.directory / ("data" + again)),
                        DSE_SEED_DIR=str(self.directory / "seed"),
                        DSE_DISCOVERY_SERVER=f"127.0.0.1:{port}",
                    )
            elif component == "engine":
                for number, owned in enumerate(engines):
                    self.start(
                        "matching-engine/dse-matching-engine",
                        f"engine-{number}",
                        DSE_DATA_DIR=str(self.directory / f"engine-{number}"),
                        DSE_MARKETS=owned,
                        DSE_MAX_ORDERS="20000",
                        DSE_JOURNAL_SEGMENT_RECORDS="4096",
                    )
            else:
                for number, port in enumerate(self.fix_ports):
                    settings = {
                        "DSE_FIX_ADDR": f"127.0.0.1:{port}",
                        "DSE_HTTP_ADDR": f"127.0.0.1:{self.http_ports[number]}",
                        "DSE_SESSION_SECRET": "FAKE-session-secret-of-the-fix-suite-0123",
                        "DSE_ALLOWED_ORIGINS": ORIGIN,
                        # Every test asks from the same address.
                        "DSE_GUESTS_PER_HOUR": "100000",
                        "DSE_API_REQUESTS_PER_SECOND": "100000",
                        # Every test logs on from the same address.
                        "DSE_FIX_LOGONS_PER_MINUTE": "100000",
                        # What a test sets is what holds.
                        **(gateway_settings or {}),
                    }
                    self.start("fix-gateway/dse-fix-gateway", f"gateway-{number}", **settings)
            if len(order) > 1 and component != order[-1]:
                # Long enough for the one before to be up, and waiting for the others.
                time.sleep(1.5)
        deadline = time.monotonic() + 90
        while not all(healthy(port) for port in self.health):
            if time.monotonic() > deadline:
                logs = self.logs()
                self.stop()
                raise RuntimeError("the exchange did not become ready\n" + logs)
            time.sleep(0.2)

    def is_ready(self):
        """Whether every component that was started last under its name is ready."""
        return all(healthy(port) for _, _, _, port in self.started.values())

    def metric(self, component, name):
        """What one component counts, or None when it does not answer."""
        port = self.started[component][3]
        try:
            with urllib.request.urlopen(f"http://127.0.0.1:{port}/metrics", timeout=5) as answer:
                lines = answer.read().decode().splitlines()
        except OSError:
            return None
        return next((float(line.split()[-1]) for line in lines if line.split()[0] == name), None)

    def end(self, component, kill=False):
        """Stops a component, or kills it, for good or until it is started again (`again`)."""
        process = self.started[component][0]
        process.kill() if kill else process.terminate()
        process.wait(timeout=20)
        self.processes.remove(process)
        self.health.remove(self.started[component][3])

    def again(self, component):
        """Starts a component that was ended, as it was configured; waits until it is ready."""
        _, binary, settings, _ = self.started[component]
        self.start(binary, component, **settings)
        deadline = time.monotonic() + 60
        while not healthy(self.health[-1]):
            if time.monotonic() > deadline:
                raise RuntimeError(component + " did not become ready again\n" + self.logs())
            time.sleep(0.2)

    def logs(self):
        return "\n".join(
            f"--- {path.name}\n{path.read_text()[-2000:]}" for path in sorted(self.directory.glob("*.log"))
        )

    def start(self, binary, name, **settings):
        port = free_port()
        self.health.append(port)
        log = open(self.directory / (name + ".log"), "a")
        process = subprocess.Popen(
            [BUILD / binary],
            env={**self.environment, **settings, "DSE_HEALTH_ADDR": f"127.0.0.1:{port}"},
            stdout=log,
            stderr=subprocess.STDOUT,
        )
        self.processes.append(process)
        self.started[name] = (process, binary, settings, port)

    def restart(self, name):
        """Stops a component and starts it again, as it was configured; waits until it is ready."""
        self.end(name)
        self.again(name)

    def stop(self):
        for process in reversed(self.processes):
            process.terminate()
        for process in self.processes:
            try:
                process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                process.kill()
        shutil.rmtree(self.directory, ignore_errors=True)

    def trader(self, shares=None, keep_orders=False):
        """A new account with a FIX credential; returns its SenderCompID.

        With `keep_orders` its orders are not cancelled when its session ends.

        `shares` (symbol to quantity) are written beside the running data
        services, into each one's database, which read them when the account
        is first loaded."""
        self.keys += 10
        made = subprocess.run(
            [BUILD / "tests/dse-test-desk", "trader", str(self.keys), PASSWORD]
            + (["keep"] if keep_orders else []),
            env=self.environment,
            capture_output=True,
            text=True,
            timeout=60,
            check=True,
        )
        account, sender = made.stdout.split()
        for file in self.directory.glob("data*/dse.db") if shares else ():
            with sqlite3.connect(file, timeout=30) as database:
                for symbol, quantity in shares.items():
                    database.execute(
                        "INSERT INTO adjustments (account_id, time, reason, symbol, quantity)"
                        " VALUES (?, 1, 'credit', ?, ?)",
                        (int(account), symbol, quantity),
                    )
                    database.execute(
                        "INSERT INTO positions (account_id, symbol, quantity) VALUES (?, ?, ?)",
                        (int(account), symbol, quantity),
                    )
        return sender

    def connect(self, sender, target="DSE", gateway=0, tls=None):
        return Client(self.fix_ports[gateway], sender, target, tls)

    def session(self, sender, heartbeat=30, gateway=0, tls=None):
        """A client that has logged on as `sender`, at one of the gateways."""
        client = self.connect(sender, gateway=gateway, tls=tls)
        client.logon(PASSWORD, heartbeat)
        answer = client.receive()
        assert answer is not None and answer[35] == "A", answer
        return client


@pytest.fixture(scope="session")
def exchange():
    made = Exchange()
    yield made
    made.stop()


@pytest.fixture(scope="module")
def sender(exchange):
    """A trader of the module's own, with shares of both symbols."""
    return exchange.trader({"TESTA": 1000, "TESTB": 1000})


@pytest.fixture
def session(exchange, sender):
    """The module's trader, logged on for one test. Its orders are cancelled
    when the test is over: the credential says so."""
    client = exchange.session(sender)
    yield client
    client.close()
    # The gateway has let the credential go when the next test logs on.
    time.sleep(0.2)

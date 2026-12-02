"""The exchange the FIX suites run against: the three built services on a DDS
domain of their own, one market that trades all day, and FIX credentials made
as the web API will make them (spec 07, spec 14)."""

import os
import pathlib
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import time
import urllib.request

import pytest

from fixclient import Client

BUILD = pathlib.Path(os.environ.get("DSE_BUILD_DIR", "build/dev")).resolve()
PASSWORD = "FAKEPASSWORD-fix-suite"

SEED = """
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = 86400
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000

[[instrument]]
symbol = "TESTB"
market = 1
name = "Example B"
sector = "Energy"
reference_price = "20.00"
volatility = 2000
"""


def free_port():
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        return probe.getsockname()[1]


def healthy(port):
    try:
        with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=2) as answer:
            return answer.status == 200
    except OSError:
        return False


class Exchange:
    def __init__(self):
        self.directory = pathlib.Path(tempfile.mkdtemp(prefix="dse-fix-"))
        (self.directory / "seed").mkdir()
        (self.directory / "seed" / "exchange.toml").write_text(SEED)
        discovery = free_port()
        self.fix_port = free_port()
        self.keys = 1000
        self.environment = {
            "PATH": os.environ.get("PATH", ""),
            "DSE_DISCOVERY": f"127.0.0.1:{discovery}",
            # With a domain of its own, the ports of its participants are its own too.
            "DSE_DOMAIN_ID": str(1 + discovery % 200),
        }
        self.processes = []
        self.health = []
        self.start(
            "data-service/dse-data-service",
            DSE_DATA_DIR=str(self.directory / "data"),
            DSE_SEED_DIR=str(self.directory / "seed"),
            DSE_DISCOVERY_SERVER=f"127.0.0.1:{discovery}",
        )
        self.start(
            "matching-engine/dse-matching-engine",
            DSE_DATA_DIR=str(self.directory / "engine"),
            DSE_MAX_ORDERS="20000",
            DSE_JOURNAL_SEGMENT_RECORDS="4096",
        )
        self.start(
            "fix-gateway/dse-fix-gateway",
            DSE_FIX_ADDR=f"127.0.0.1:{self.fix_port}",
            # Every test logs on from the same address.
            DSE_FIX_LOGONS_PER_MINUTE="100000",
        )
        deadline = time.monotonic() + 60
        while not all(healthy(port) for port in self.health):
            if time.monotonic() > deadline:
                self.stop()
                raise RuntimeError("the exchange did not become ready")
            time.sleep(0.2)

    def start(self, binary, **settings):
        port = free_port()
        self.health.append(port)
        log = open(self.directory / (pathlib.Path(binary).name + ".log"), "w")
        self.processes.append(
            subprocess.Popen(
                [BUILD / binary],
                env={**self.environment, **settings, "DSE_HEALTH_ADDR": f"127.0.0.1:{port}"},
                stdout=log,
                stderr=subprocess.STDOUT,
            )
        )

    def stop(self):
        for process in reversed(self.processes):
            process.terminate()
        for process in self.processes:
            try:
                process.wait(timeout=20)
            except subprocess.TimeoutExpired:
                process.kill()
        shutil.rmtree(self.directory, ignore_errors=True)

    def trader(self, shares=None):
        """A new account with a FIX credential; returns its SenderCompID.

        `shares` (symbol to quantity) are written beside the running data
        service, which reads them when the account is first loaded."""
        self.keys += 10
        made = subprocess.run(
            [BUILD / "tests/dse-test-desk", "trader", str(self.keys), PASSWORD],
            env=self.environment,
            capture_output=True,
            text=True,
            timeout=60,
            check=True,
        )
        account, sender = made.stdout.split()
        if shares:
            with sqlite3.connect(self.directory / "data" / "dse.db", timeout=30) as database:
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

    def connect(self, sender, target="DSE"):
        return Client(self.fix_port, sender, target)

    def session(self, sender, heartbeat=30):
        """A client that has logged on as `sender`."""
        client = self.connect(sender)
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

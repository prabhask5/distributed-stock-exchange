"""§ Gateway: a client made with QuickFIX/J trades through the gateway. QuickFIX/J holds what the
gateway sends to its own FIX 4.4 dictionary, so this is also the check that our messages are
FIX 4.4 as others read it."""

import glob
import os
import pathlib
import subprocess

import pytest

from conftest import PASSWORD

JARS = os.environ.get("DSE_QUICKFIXJ_DIR", "/opt/quickfixj")


@pytest.fixture(scope="module")
def classes(tmp_path_factory):
    """The client, compiled."""
    if not glob.glob(JARS + "/quickfixj-core-*.jar"):
        pytest.skip("reason: QuickFIX/J is not installed here (it is in the toolchain image)")
    out = tmp_path_factory.mktemp("quickfixj")
    source = pathlib.Path(__file__).with_name("Client.java")
    subprocess.run(
        ["javac", "-Xlint:all", "-Werror", "-cp", JARS + "/*", "-d", str(out), str(source)],
        check=True,
        capture_output=True,
        text=True,
    )
    return out


def test_a_quickfixj_client_logs_on_trades_and_logs_out(exchange, classes):
    sender = exchange.trader()
    run = subprocess.run(
        ["java", "-cp", f"{classes}:{JARS}/*", "Client", "127.0.0.1", str(exchange.fix_ports[0]), sender, PASSWORD],
        capture_output=True,
        text=True,
        timeout=120,
    )
    steps = [line.removeprefix("step: ") for line in run.stdout.splitlines() if line.startswith("step: ")]
    assert steps == [
        "logged on",
        "securities 2",
        "accepted",
        "replaced",
        "status",
        "cancelled",
        "rejected",
        "logged out",
    ], run.stdout + run.stderr
    assert run.returncode == 0

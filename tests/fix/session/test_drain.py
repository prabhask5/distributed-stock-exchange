"""§ Deployment: a gateway that is told to stop logs its clients out with the reason, lets their
accounts go, and is gone within ten seconds."""

import signal
import socket
import time

import pytest

from conftest import PASSWORD, Exchange
from fixclient import has


@pytest.fixture()
def exchange():
    made = Exchange()
    yield made
    made.stop()


def stop_gateway(exchange):
    process = exchange.started["gateway-0"][0]
    process.send_signal(signal.SIGTERM)
    return process


def test_clients_are_logged_out_with_the_reason_and_can_log_on_to_the_next_gateway(exchange):
    sender = exchange.trader()
    client = exchange.session(sender)
    client.send("D", [(11, "drain-1"), (55, "TESTA"), (54, 1), (38, 10), (40, 2), (44, "95.00"), (59, 1)])
    has(client.told(), {35: "8", 150: "0", 11: "drain-1"})
    waiting = exchange.connect("NOBODY")  # connected, and has not said anything

    began = time.monotonic()
    process = stop_gateway(exchange)
    has(client.told(), {35: "5", 58: "gateway restarting"})
    assert waiting.receive() is None
    # Nobody new is taken while it goes.
    with pytest.raises(OSError):
        socket.create_connection(("127.0.0.1", exchange.fix_port), timeout=2).recv(1)
    client.send("5")
    assert client.receive() is None  # closed
    assert process.wait(timeout=10) == 0
    assert time.monotonic() - began < 5, "with every client answering, it does not wait"

    # The account was let go and its orders cancelled (the credential asks for that): the next
    # gateway has it at once, with nothing open, and not after the lease has run out.
    exchange.restart("gateway-0")
    began = time.monotonic()
    again = exchange.session(sender)
    assert time.monotonic() - began < 5
    again.send("AF", [(584, "st-1"), (585, 7)])
    has(again.told(), {35: "8", 150: "I", 912: "Y", 58: "unknown order"})
    again.close()


def test_a_client_that_does_not_answer_does_not_keep_the_gateway(exchange):
    client = exchange.session(exchange.trader())
    began = time.monotonic()
    process = stop_gateway(exchange)
    has(client.told(), {35: "5", 58: "gateway restarting"})
    # The client says nothing and keeps its connection open.
    status = process.wait(timeout=10)
    assert status == 0, exchange.logs()
    assert time.monotonic() - began < 10
    client.close()

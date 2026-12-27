"""§ Gateway, the session conformance suite: logon."""

import time

from conftest import PASSWORD
from fixclient import has


def test_a_logon_with_a_good_credential_is_answered_with_a_logon(exchange, sender):
    client = exchange.connect(sender)
    client.logon(PASSWORD, heartbeat=45)
    answer = client.receive()
    has(answer, {8: "FIX.4.4", 35: "A", 49: "DSE", 56: sender, 34: "1", 98: "0", 108: "45"})
    client.close()


def test_a_logon_that_resets_sequence_numbers_is_answered_in_kind(exchange, sender):
    time.sleep(0.2)
    client = exchange.connect(sender)
    client.logon(PASSWORD, extra=[(141, "Y")])
    has(client.receive(), {35: "A", 34: "1", 141: "Y"})
    client.close()


def test_a_wrong_password_is_told_invalid_credentials_and_disconnected(exchange, sender):
    time.sleep(0.2)
    client = exchange.connect(sender)
    client.logon("FAKEPASSWORD-not-this-one")
    has(client.receive(), {35: "5", 34: "1", 49: "DSE", 56: sender, 58: "invalid credentials"})
    assert client.ended()


def test_an_unknown_sender_is_told_the_same(exchange):
    client = exchange.connect("NOBODY")
    client.logon(PASSWORD)
    has(client.receive(), {35: "5", 58: "invalid credentials"})
    assert client.ended()


def test_a_logon_without_username_or_password_is_told_the_same(exchange, sender):
    for username, password in ((False, PASSWORD), (None, None)):
        client = exchange.connect(sender)
        client.logon(password, username=username)
        has(client.receive(), {35: "5", 58: "invalid credentials"})
        assert client.ended()


def test_the_username_must_be_the_sender(exchange, sender):
    client = exchange.connect("SOMEONE-ELSE")
    client.logon(PASSWORD, username=sender)
    has(client.receive(), {35: "5", 58: "invalid credentials"})
    assert client.ended()


def test_a_logon_to_another_comp_id_is_turned_away(exchange, sender):
    client = exchange.connect(sender, target="NYSE")
    client.logon(PASSWORD)
    has(client.receive(), {35: "5", 49: "DSE", 58: "unknown TargetCompID"})
    assert client.ended()


def test_a_heartbeat_interval_out_of_range_is_turned_away(exchange, sender):
    for interval in (0, 4, 301):
        client = exchange.connect(sender)
        client.logon(PASSWORD, heartbeat=interval)
        has(client.receive(), {35: "5", 58: "HeartBtInt not accepted"})
        assert client.ended()


def test_a_first_message_that_is_no_logon_closes_the_connection_without_a_word(exchange, sender):
    client = exchange.connect(sender)
    client.send("0")
    assert client.ended()


def test_another_version_of_fix_closes_the_connection_without_a_word(exchange, sender):
    client = exchange.connect(sender)
    client.send_raw(
        client.message("A", [(98, 0), (108, 30), (553, sender), (554, PASSWORD)], begin="FIX.4.2")
    )
    assert client.ended()


def test_a_credential_has_one_session_at_a_time(exchange, sender):
    first = exchange.session(sender)
    second = exchange.connect(sender)
    second.logon(PASSWORD)
    has(second.receive(), {35: "5", 58: "already logged on"})
    assert second.ended()
    # The first goes on.
    first.send("1", [(112, "still-mine")])
    has(first.receive(), {35: "0", 112: "still-mine"})
    first.close()

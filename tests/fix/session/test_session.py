"""§ Gateway, the session conformance suite: a session once it is logged on."""

import time

from conftest import PASSWORD
from fixclient import has


def test_a_test_request_is_answered_with_a_heartbeat_that_names_it(session):
    session.send("1", [(112, "ping-1")])
    has(session.receive(), {35: "0", 34: "2", 112: "ping-1"})


def test_a_heartbeat_is_sent_when_the_interval_passes_in_silence(exchange, sender):
    client = exchange.connect(sender)
    client.logon(PASSWORD, heartbeat=5)
    has(client.receive(), {35: "A", 108: "5"})
    began = time.monotonic()
    has(client.receive(timeout=8), {35: "0", 34: "2"})
    assert 3.5 < time.monotonic() - began < 7.5
    client.close()


def test_a_silent_client_is_sent_a_test_request_and_then_disconnected(exchange, sender):
    time.sleep(0.2)
    client = exchange.connect(sender)
    client.logon(PASSWORD, heartbeat=5)
    has(client.receive(), {35: "A"})
    seen = []
    while True:
        message = client.receive(timeout=30)
        if message is None:
            break
        seen.append(message[35])
    assert "1" in seen, seen
    assert set(seen) <= {"0", "1", "5"}, seen


def test_a_resend_request_is_answered_with_a_gap_fill_and_the_reports_again(session):
    session.send("D", [(11, "resend-1"), (55, "TESTA"), (54, 1), (38, 10), (40, 2), (44, "90")])
    first = session.told()
    has(first, {35: "8", 34: "2", 150: "0", 11: "resend-1"})
    session.send("2", [(7, 1), (16, 0)])
    # The logon is passed over with a gap fill; the report comes again, marked.
    has(session.receive(), {35: "4", 34: "1", 43: "Y", 123: "Y", 36: "2"})
    again = session.receive()
    has(again, {35: "8", 34: "2", 43: "Y", 150: "0", 11: "resend-1", 37: first[37], 17: first[17]})
    assert 122 in again


def test_a_sequence_number_lower_than_expected_ends_the_session(session):
    session.send("0")
    session.send("0", sequence=2)
    has(session.receive(), {35: "5", 58: "MsgSeqNum too low, expecting 3 but received 2"})
    assert session.ended()


def test_a_sequence_number_higher_than_expected_is_asked_for_again(session):
    session.send("0", sequence=5)
    has(session.receive(), {35: "2", 7: "2", 16: "0"})
    # The client fills the gap and the session goes on.
    session.send("4", [(123, "Y"), (36, 6)], sequence=2, extra_header=[(43, "Y"), (122, "20260101-00:00:00")])
    session.send("1", [(112, "after-the-gap")], sequence=6)
    has(session.receive(), {35: "0", 112: "after-the-gap"})


def test_a_logout_is_answered_and_the_connection_closed(session):
    session.send("5")
    has(session.receive(), {35: "5", 34: "2"})
    assert session.ended()


def test_a_garbled_message_is_passed_over(session):
    good = session.message("1", [(112, "garbled")])
    # A wrong checksum: the message does not count, and its number is used again.
    spoiled = good[:-4] + (b"000" if good[-4:-1] != b"000" else b"001") + b"\x01"
    session.send_raw(b"this is not FIX" + spoiled)
    session.send_raw(good)
    has(session.receive(), {35: "0", 112: "garbled"})


def test_a_message_of_more_than_four_kilobytes_closes_the_connection(session):
    session.send("1", [(112, "x" * 4200)])
    assert session.ended()


def test_a_message_the_dictionary_does_not_have_is_rejected(session):
    # NewOrderList: of FIX 4.4, not of this exchange.
    session.send("E", [(66, "list-1"), (394, 1), (68, 1)])
    has(session.receive(), {35: "3", 45: "2", 373: "11"})


def test_a_message_only_the_exchange_sends_is_a_business_reject(session):
    session.send("j", [(372, "D"), (380, 0)])
    has(session.receive(), {35: "j", 45: "2", 372: "j", 380: "3"})


def test_a_field_the_message_does_not_have_and_a_value_it_cannot_have_are_rejected(session):
    session.send("D", [(11, "bad-1"), (55, "TESTA"), (54, 1), (38, 10), (40, 1), (110, 5)])
    has(session.receive(), {35: "3", 45: "2", 371: "110", 372: "D"})
    session.send("D", [(11, "bad-2"), (55, "TESTA"), (54, 6), (38, 10), (40, 1)])
    has(session.receive(), {35: "3", 45: "3", 371: "54", 372: "D", 373: "5"})
    session.send("D", [(11, "bad-3"), (55, "TESTA"), (54, 1), (40, 1)])
    has(session.receive(), {35: "3", 45: "4", 371: "38", 372: "D", 373: "1"})

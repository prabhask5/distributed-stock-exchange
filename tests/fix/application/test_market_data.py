"""§ Gateway, the application suite: the security list and market data."""

import time

import pytest

from fixclient import has

TYPES = [(267, 3), (269, 0), (269, 1), (269, 2)]


def subscribe(client, request_id, symbol="TESTB", kind=1, depth=5, types=TYPES, update_type=1):
    client.send(
        "V",
        [(262, request_id), (263, kind), (264, depth), (265, update_type)]
        + list(types)
        + [(146, 1), (55, symbol)],
    )


def levels(message, first):
    """The book entries of a refresh as (action or None, type, price, size)."""
    return [
        (entry.get(279), entry[269], entry.get(270), entry.get(271))
        for entry in message.entries(first)
        if entry.get(269) in ("0", "1")
    ]


@pytest.fixture
def maker(exchange):
    """Another trader, whose orders make the book the session looks at."""
    client = exchange.session(exchange.trader({"TESTB": 1000}))
    yield client
    client.close()


def rest(client, client_id, side, quantity, price):
    client.send("D", [(11, client_id), (55, "TESTB"), (54, side), (38, quantity), (40, 2), (44, price)])
    has(client.told(), {150: "0", 11: client_id})


def test_the_security_list_has_every_security_or_the_one_asked_for(session):
    session.send("x", [(320, "list-1"), (559, 4)])
    listed = session.told()
    has(listed, {35: "y", 320: "list-1", 560: "0", 393: "2", 893: "Y", 146: "2"})
    assert [(entry[55], entry[107], entry[15], entry[561]) for entry in listed.entries(55)] == [
        ("TESTA", "Example A", "USD", "100"),
        ("TESTB", "Example B", "USD", "100"),
    ]
    session.send("x", [(320, "list-2"), (559, 0), (55, "TESTB")])
    one = session.told()
    has(one, {35: "y", 320: "list-2", 560: "0", 393: "1", 55: "TESTB"})
    session.send("x", [(320, "list-3"), (559, 0), (55, "NOSUCH")])
    has(session.told(), {35: "y", 320: "list-3", 560: "2", 393: "0", 893: "Y"})


def test_a_snapshot_is_the_book_down_to_the_depth_asked(session, maker):
    rest(maker, "mk-1", 1, 100, "19")
    rest(maker, "mk-2", 1, 50, "18.5")
    rest(maker, "mk-3", 1, 10, "18")
    rest(maker, "mk-4", 2, 70, "21")
    subscribe(session, "snap-1", kind=0, depth=2)
    snapshot = session.told()
    has(snapshot, {35: "W", 262: "snap-1", 55: "TESTB"})
    assert levels(snapshot, 269) == [
        (None, "0", "19.00", "100"),
        (None, "0", "18.50", "50"),
        (None, "1", "21.00", "70"),
    ]
    # A snapshot is all there is of it: a change to the book is not told.
    rest(maker, "mk-5", 2, 5, "20.5")
    session.send("1", [(112, "nothing-more")])
    has(session.receive(), {35: "0", 112: "nothing-more"})


def test_a_subscription_is_told_every_change_and_every_trade(session, maker):
    rest(maker, "mk-1", 2, 70, "21")
    subscribe(session, "md-1")
    first = session.told()
    has(first, {35: "W", 262: "md-1", 55: "TESTB"})
    assert levels(first, 269) == [(None, "1", "21.00", "70")]

    # A new level, a change to one, and one taken away.
    rest(maker, "mk-2", 1, 40, "19")
    update = session.told()
    has(update, {35: "X", 262: "md-1"})
    assert levels(update, 279) == [("0", "0", "19.00", "40")]
    maker.send("G", [(11, "mk-3"), (41, "mk-2"), (55, "TESTB"), (54, 1), (38, 25), (40, 2), (44, "19")])
    has(maker.told(), {150: "5"})
    assert levels(session.told(), 279) == [("1", "0", "19.00", "25")]
    maker.send("F", [(11, "mk-4"), (41, "mk-3"), (55, "TESTB"), (54, 1)])
    has(maker.told(), {150: "4"})
    assert levels(session.told(), 279) == [("2", "0", "19.00", None)]

    # The session itself buys 30 of the 70 offered: the offer shrinks, and the trade is told.
    session.send("D", [(11, "take-1"), (55, "TESTB"), (54, 1), (38, 30), (40, 2), (44, "21"), (59, 3)])
    seen = []
    trade = None
    while trade is None or ("1", "1", "21.00", "40") not in seen:
        message = session.told()
        assert message is not None, seen
        if message[35] != "X":
            continue
        seen += levels(message, 279)
        for entry in message.entries(279):
            if entry.get(269) == "2":
                trade = entry
    assert trade[270] == "21.00" and trade[271] == "30" and trade[279] == "0" and 278 in trade

    has(maker.told(), {150: "F", 11: "mk-1", 32: "30"})

    # No more of it once it is ended.
    session.send("V", [(262, "md-1"), (263, 2), (264, 0), (267, 1), (269, 0), (146, 1), (55, "TESTB")])
    rest(maker, "mk-5", 1, 5, "18")
    session.send("1", [(112, "quiet")])
    has(session.receive(), {35: "0", 112: "quiet"})


def test_statistics_come_with_the_book_when_asked(session, maker):
    rest(maker, "mk-1", 2, 20, "20")
    session.send("D", [(11, "take-1"), (55, "TESTB"), (54, 1), (38, 20), (40, 2), (44, "20"), (59, 3)])
    has(session.told(), {150: "0"})
    has(session.told(), {150: "F"})
    # A fill and the market's statistics are streams of their own (§ Messaging): the statistics may
    # reach the gateway a moment after its own client's fill has.
    for attempt in range(50):
        asked = f"stat-{attempt}"
        subscribe(session, asked, kind=0, types=[(267, 5), (269, 2), (269, 7), (269, 8), (269, 9), (269, "B")])
        snapshot = session.told()
        has(snapshot, {35: "W", 262: asked})
        figures = {entry[269]: entry for entry in snapshot.entries(269)}
        if figures["2"][270] == "20.00":
            break
        time.sleep(0.1)
    assert figures["2"][270] == "20.00"
    assert float(figures["7"][270]) >= 20.0 >= float(figures["8"][270])
    assert int(figures["B"][271]) >= 20
    assert 270 in figures["9"]


def test_a_request_that_cannot_be_is_rejected_with_its_reason(session):
    subscribe(session, "bad-1", symbol="NOSUCH")
    has(session.told(), {35: "Y", 262: "bad-1", 281: "0", 58: "unknown symbol"})
    subscribe(session, "bad-2", depth=51)
    has(session.told(), {35: "Y", 262: "bad-2", 281: "5"})
    subscribe(session, "dup-1")
    has(session.told(), {35: "W"})
    subscribe(session, "dup-1")
    has(session.told(), {35: "Y", 262: "dup-1", 281: "1"})
    session.send("V", [(262, "never"), (263, 2), (264, 0), (267, 1), (269, 0), (146, 1), (55, "TESTB")])
    has(session.told(), {35: "Y", 262: "never", 58: "unknown MDReqID"})


def test_an_update_type_of_full_refresh_sends_the_book_again_at_each_change(session, maker):
    subscribe(session, "full-1", update_type=0, types=[(267, 1), (269, 0)])
    has(session.told(), {35: "W", 262: "full-1"})
    rest(maker, "mk-1", 1, 40, "19")
    again = session.told()
    has(again, {35: "W", 262: "full-1"})
    assert levels(again, 269) == [(None, "0", "19.00", "40")]

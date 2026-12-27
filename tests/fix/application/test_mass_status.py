"""§ Gateway, the application suite: order mass status, and the orders a
session did not place itself."""

import time

from conftest import PASSWORD, Exchange
from fixclient import has


def order(client_id, price, quantity=10, symbol="TESTA"):
    return [(11, client_id), (55, symbol), (54, 1), (38, quantity), (40, 2), (44, price), (59, 1)]


def statuses(client, count):
    """The reports that answer a mass status request, until the one marked last."""
    reports = []
    while not reports or reports[-1].get(912) != "Y":
        message = client.told()
        assert message is not None, reports
        assert message[35] == "8" and message[150] == "I", message
        reports.append(message)
    assert len(reports) == count, reports
    return reports


def test_a_session_with_no_orders_is_told_so(exchange):
    client = exchange.session(exchange.trader())
    client.send("AF", [(584, "st-0"), (585, 7)])
    has(client.told(), {35: "8", 150: "I", 39: "8", 584: "st-0", 912: "Y", 58: "unknown order", 37: "NONE"})
    client.close()


def test_the_orders_of_an_earlier_session_are_told_by_the_exchanges_id_and_cancelled_by_it(exchange):
    sender = exchange.trader(keep_orders=True)
    first = exchange.session(sender)
    first.send("D", order("early-1", "90"))
    early = first.told()
    has(early, {150: "0", 11: "early-1"})
    first.send("D", order("early-2", "19", symbol="TESTB"))
    has(first.told(), {150: "0"})
    first.close()
    time.sleep(0.5)

    # The same credential again: its orders stayed, and a new one joins them.
    second = exchange.session(sender)
    second.send("D", order("late-1", "91"))
    late = second.told()
    has(late, {150: "0", 11: "late-1"})
    # The data service has the reports a moment after the engine put them out.
    deadline = time.monotonic() + 10
    while True:
        second.send("AF", [(584, f"st-{time.monotonic()}"), (585, 7)])
        reports = []
        while not reports or reports[-1].get(912) != "Y":
            reports.append(second.told())
        if len(reports) == 3 or time.monotonic() > deadline:
            break
        time.sleep(0.2)
    assert len(reports) == 3, reports
    by_order = {report[37]: report for report in reports}
    has(by_order[early[37]], {150: "I", 39: "0", 55: "TESTA", 44: "90.00", 151: "10", 911: "3"})
    assert 11 not in by_order[early[37]], "an earlier session's ClOrdID is not known any more"
    has(by_order[late[37]], {150: "I", 39: "0", 11: "late-1", 44: "91.00"})

    # Of one symbol only.
    second.send("AF", [(584, "st-b"), (585, 1), (55, "TESTB")])
    only = statuses(second, 1)
    has(only[0], {55: "TESTB", 44: "19.00", 584: "st-b", 911: "1"})

    # The earlier order is cancelled by the exchange's id of it.
    second.send("F", [(11, "can-1"), (41, "NONE"), (37, early[37]), (55, "TESTA"), (54, 1)])
    has(second.told(), {35: "8", 150: "4", 39: "4", 11: "can-1", 37: early[37]})
    second.send("F", [(11, "can-2"), (41, "NONE"), (37, only[0][37]), (55, "TESTB"), (54, 1)])
    has(second.told(), {35: "8", 150: "4", 11: "can-2"})
    second.send("F", [(11, "can-3"), (41, "late-1"), (55, "TESTA"), (54, 1)])
    has(second.told(), {35: "8", 150: "4", 11: "can-3", 41: "late-1"})
    second.close()


def test_after_a_gateway_restart_a_client_finds_its_orders_is_told_their_fills_and_can_cancel_them():
    exchange = Exchange()
    try:
        sender = exchange.trader(keep_orders=True)
        client = exchange.session(sender)
        client.send("D", order("before-1", "95"))
        placed = client.told()
        has(placed, {150: "0"})
        exchange.restart("gateway-0")

        client = exchange.session(sender)
        client.send("AF", [(584, "after"), (585, 7)])
        found = statuses(client, 1)
        has(found[0], {37: placed[37], 39: "0", 44: "95.00", 151: "10", 584: "after"})
        assert 11 not in found[0]
        # The order is the new gateway's now: a fill of it is told to the new session, by the
        # exchange's id.
        seller = exchange.session(exchange.trader({"TESTA": 100}))
        seller.send("D", [(11, "s-1"), (55, "TESTA"), (54, 2), (38, 4), (40, 2), (44, "95"), (59, 3)])
        has(seller.told(), {150: "0"})
        has(seller.told(), {150: "F", 32: "4"})
        filled = client.told()
        has(filled, {35: "8", 150: "F", 37: placed[37], 32: "4", 151: "6", 39: "1"})
        assert 11 not in filled
        client.send("F", [(11, "can-1"), (41, "NONE"), (37, placed[37]), (55, "TESTA"), (54, 1)])
        has(client.told(), {35: "8", 150: "4", 11: "can-1", 37: placed[37]})
        # What the fill cost and what the cancel freed are the account's: it can buy with it.
        client.send("D", order("after-1", "100", quantity=990))
        has(client.told(), {150: "0", 11: "after-1"})
        client.close()
        seller.close()
    finally:
        exchange.stop()

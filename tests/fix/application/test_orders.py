"""§ Gateway, the application suite: every order message, as it should be and
as it should not, and what comes back."""

import pytest

from fixclient import has

BUY, SELL = 1, 2


def order(client_id, side=BUY, quantity=10, price="90", symbol="TESTA", kind=2, extra=()):
    fields = [(11, client_id), (55, symbol), (54, side), (38, quantity), (40, kind)]
    if price is not None:
        fields.append((44, price))
    return fields + list(extra)


def test_a_limit_order_is_accepted_with_everything_it_asked(session, sender):
    session.send("D", order("limit-1", extra=[(59, 1), (1, "desk-7"), (21, 1)]))
    accepted = session.told()
    has(
        accepted,
        {
            35: "8", 49: "DSE", 56: sender, 150: "0", 39: "0", 11: "limit-1", 55: "TESTA",
            54: "1", 38: "10", 40: "2", 44: "90.00", 59: "1", 14: "0", 151: "10", 6: "0.00",
        },
    )  # fmt: skip
    assert accepted[37].isdigit() and accepted[17].startswith("E1-")
    assert len(accepted[60]) == len("20260101-00:00:00.000000")
    assert 41 not in accepted and 58 not in accepted and 103 not in accepted


@pytest.mark.parametrize(
    "time_in_force, lives",
    [("0", True), ("1", True), ("3", False), ("4", False), ("7", True)],
)
def test_each_time_in_force_is_taken(session, time_in_force, lives):
    # At the reference price: an order for the close is not taken outside the bands (§ Market rules).
    session.send("D", order("tif-" + time_in_force, price="100", extra=[(59, time_in_force)]))
    has(session.told(), {150: "0", 59: time_in_force})
    if not lives:
        # Nothing to trade with: what is immediate or nothing is cancelled at once.
        has(session.told(), {150: "4", 39: "4", 151: "0", 11: "tif-" + time_in_force})


def test_good_till_date_needs_its_date(session):
    session.send("D", order("gtd-1", extra=[(59, 6), (126, "20991231-21:00:00")]))
    has(session.told(), {150: "0", 59: "6"})
    session.send("D", order("gtd-2", extra=[(59, 6)]))
    has(session.told(), {35: "j", 372: "D", 379: "gtd-2", 380: "5", 58: "conditionally required field missing (126)"})


def test_an_order_for_the_close_outside_the_bands_is_refused(session):
    session.send("D", order("close-1", price="60", extra=[(59, 7)]))
    has(session.told(), {150: "8", 39: "8", 103: "0", 58: "price outside bands", 37: "NONE"})


def test_at_the_open_is_refused_in_continuous_trading(session):
    session.send("D", order("opg-1", extra=[(59, 2)]))
    has(session.told(), {150: "8", 39: "8", 103: "11", 58: "TIF not valid in this phase"})


def test_stop_and_stop_limit_orders_are_taken_with_their_prices(session):
    session.send("D", order("stop-1", side=SELL, kind=3, price=None, extra=[(99, "80")]))
    has(session.told(), {150: "0", 40: "3", 99: "80.00"})
    session.send("D", order("stop-2", side=SELL, kind=4, price="79.5", extra=[(99, "80")]))
    has(session.told(), {150: "0", 40: "4", 99: "80.00", 44: "79.50"})
    session.send("D", order("stop-3", side=SELL, kind=3, price=None))
    has(session.told(), {35: "j", 380: "5", 58: "conditionally required field missing (99)"})


def test_a_market_order_with_nothing_to_trade_with_is_cancelled(session):
    session.send("D", order("market-1", kind=1, price=None, symbol="TESTB"))
    first = session.told()
    has(first, {11: "market-1", 40: "1"})
    assert first[150] in ("0", "4", "8"), first
    if first[150] == "0":
        has(session.told(), {150: "4", 151: "0"})


def test_all_or_none_and_self_trade_prevention_are_taken(session):
    session.send("D", order("aon-1", extra=[(18, "G"), (7928, "O")]))
    has(session.told(), {150: "0", 11: "aon-1"})
    session.send("D", order("stp-x", extra=[(7928, "X")]))
    has(session.told(), {35: "3", 371: "7928", 373: "5"})


@pytest.mark.parametrize(
    "fields, reason, code",
    [
        (order("bad-qty-1", quantity=0), "invalid quantity", "13"),
        (order("bad-qty-2", quantity="2.5"), "invalid quantity", "13"),
        (order("bad-px-1", price="90.00001"), "invalid price increment", "99"),
        (order("bad-px-2", price="0"), "invalid price increment", "99"),
        (order("bad-sym-1", symbol="NOSUCH"), "unknown symbol", "1"),
        (order("bad-sym-2", symbol="NINECHARS"), "unknown symbol", "1"),
        (order("too-big-1", quantity=2000000, price="1"), "order too large", "3"),
        (order("no-cash-1", quantity=5000, price="100"), "insufficient buying power", "3"),
        (order("no-shares-1", side=SELL, quantity=5000, price="100"), "insufficient shares", "3"),
    ],
)
def test_an_order_that_cannot_be_is_rejected_with_the_reason(session, fields, reason, code):
    session.send("D", fields)
    rejected = session.told()
    has(rejected, {35: "8", 150: "8", 39: "8", 58: reason, 103: code, 11: fields[0][1], 151: "0"})
    assert rejected[55] == fields[1][1]


def test_a_limit_order_without_a_price_is_a_business_reject(session):
    session.send("D", order("no-price-1", price=None))
    has(session.told(), {35: "j", 372: "D", 379: "no-price-1", 380: "5", 58: "conditionally required field missing (44)"})


def test_shares_that_are_not_there_are_sold_short_when_it_is_said_so(session):
    """`54=5`, and `544=2` for money: § Gateway, "Borrowing"."""
    session.send("D", order("plain-1", side=SELL, quantity=1010, price="110"))
    has(session.told(), {150: "8", 58: "insufficient shares"})
    session.send("D", order("short-1", side=5, quantity=1010, price="110"))
    has(session.told(), {150: "0", 39: "0", 11: "short-1", 151: "1010"})
    session.send("D", order("cash-1", quantity=1500, price="90"))
    has(session.told(), {150: "8", 58: "insufficient buying power"})
    session.send("D", order("margin-1", quantity=1500, price="90", extra=[(544, 2)]))
    has(session.told(), {150: "0", 11: "margin-1"})
    session.send("D", order("margin-2", quantity=3500, price="90", extra=[(544, 2)]))
    has(session.told(), {150: "8", 58: "insufficient buying power"})


def test_an_id_an_open_order_has_cannot_be_used_again(session):
    session.send("D", order("twice-1"))
    has(session.told(), {150: "0"})
    session.send("D", order("twice-1", quantity=5))
    has(session.told(), {150: "8", 58: "duplicate client order id", 103: "6", 37: "NONE"})


def test_a_cancel_cancels_and_a_cancel_of_nothing_is_rejected(session):
    session.send("D", order("c-1"))
    accepted = session.told()
    session.send("F", [(11, "c-2"), (41, "c-1"), (55, "TESTA"), (54, BUY), (38, 10)])
    has(session.told(), {35: "8", 150: "4", 39: "4", 11: "c-2", 41: "c-1", 37: accepted[37], 151: "0"})
    # It is no order any more, and never was under another name.
    for original in ("c-1", "never-was"):
        session.send("F", [(11, "c-3-" + original), (41, original), (55, "TESTA"), (54, BUY)])
        has(
            session.told(),
            {35: "9", 11: "c-3-" + original, 41: original, 37: "NONE", 39: "8", 434: "1", 102: "1", 58: "unknown order"},
        )


def test_a_replacement_changes_price_and_quantity_and_the_chain_goes_on(session):
    session.send("D", order("r-1"))
    accepted = session.told()
    session.send("G", order("r-2", quantity=20, price="91") + [(41, "r-1")])
    has(session.told(), {150: "5", 39: "0", 11: "r-2", 41: "r-1", 38: "20", 44: "91.00", 151: "20", 37: accepted[37]})
    session.send("G", order("r-3", quantity=15, price="92") + [(41, "r-2")])
    has(session.told(), {150: "5", 11: "r-3", 41: "r-2", 38: "15", 44: "92.00"})
    # The id it had before is the order's no more.
    session.send("G", order("r-4", quantity=15, price="93") + [(41, "r-1")])
    has(session.told(), {35: "9", 11: "r-4", 41: "r-1", 434: "2", 102: "1", 58: "unknown order"})
    # What cannot be: no shares, and more than the account can pay for.
    session.send("G", order("r-5", quantity=0, price="93") + [(41, "r-3")])
    has(session.told(), {35: "9", 11: "r-5", 41: "r-3", 434: "2", 39: "0", 58: "invalid quantity"})
    session.send("G", order("r-6", quantity=5000, price="100") + [(41, "r-3")])
    has(session.told(), {35: "9", 11: "r-6", 434: "2", 58: "insufficient buying power"})
    session.send("G", [(11, "r-7"), (41, "r-3"), (55, "TESTA"), (54, BUY), (38, 15), (40, 2)])
    has(session.told(), {35: "j", 372: "G", 379: "r-7", 380: "5"})


def test_a_mass_cancel_cancels_by_symbol_or_everything(session):
    session.send("D", order("m-1"))
    session.send("D", order("m-2", symbol="TESTB", price="19"))
    session.send("D", order("m-3", symbol="TESTB", price="18"))
    for _ in range(3):
        has(session.told(), {150: "0"})
    session.send("q", [(11, "mass-1"), (530, 1), (55, "TESTB")])
    told = [session.told() for _ in range(3)]
    cancelled = sorted(m[11] for m in told if m[35] == "8")
    report = [m for m in told if m[35] == "r"]
    assert cancelled == ["m-2", "m-3"], told
    has(report[0], {11: "mass-1", 530: "1", 531: "1", 533: "2", 55: "TESTB"})
    session.send("q", [(11, "mass-2"), (530, 7)])
    told = [session.told() for _ in range(2)]
    assert sorted(m[35] for m in told) == ["8", "r"], told
    has([m for m in told if m[35] == "r"][0], {11: "mass-2", 530: "7", 531: "7", 533: "1"})
    session.send("q", [(11, "mass-3"), (530, 1)])
    has(session.told(), {35: "j", 372: "q", 380: "5", 58: "conditionally required field missing (55)"})
    session.send("q", [(11, "mass-4"), (530, 1), (55, "NOSUCH")])
    has(session.told(), {35: "r", 11: "mass-4", 531: "0", 532: "1", 58: "unknown symbol"})


def test_two_clients_trade_and_each_is_told_its_side(exchange, session):
    other = exchange.session(exchange.trader())
    session.send("D", order("t-1", side=SELL, quantity=30, price="100"))
    has(session.told(), {150: "0"})
    other.send("D", order("t-2", side=BUY, quantity=20, price="100.5"))
    has(other.told(), {150: "0", 11: "t-2"})
    bought = other.told()
    has(bought, {150: "F", 39: "2", 11: "t-2", 32: "20", 31: "100.00", 14: "20", 151: "0", 6: "100.00", 851: "2"})
    sold = session.told()
    has(sold, {150: "F", 39: "1", 11: "t-1", 32: "20", 31: "100.00", 14: "20", 151: "10", 6: "100.00", 851: "1"})
    assert sold[880] == bought[880] and sold[17] != bought[17]
    other.close()


def test_an_order_says_how_much_of_it_others_see(session):
    """`111` MaxFloor and `18=M`: § Market rules, "Orders that do not show"."""
    session.send("D", order("piece-1", quantity=30, extra=[(111, 10)]))
    has(session.told(), {150: "0", 11: "piece-1", 38: "30", 111: "10"})
    session.send("D", order("unseen-1", quantity=30, extra=[(111, 0)]))
    has(session.told(), {150: "0", 11: "unseen-1", 111: "0"})
    session.send("D", order("middle-1", quantity=30, extra=[(18, "M")]))
    has(session.told(), {150: "0", 11: "middle-1", 18: "M"})
    # A piece as large as the order hides nothing; only a limit order that may wait can hide.
    session.send("D", order("piece-2", quantity=30, extra=[(111, 30)]))
    has(session.told(), {150: "8", 58: "invalid quantity", 103: "13"})
    session.send("D", order("unseen-2", quantity=30, extra=[(111, 0), (59, 3)]))
    has(session.told(), {150: "8", 58: "TIF not valid in this phase"})

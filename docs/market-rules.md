# Market rules

How this exchange trades, for whoever trades on it. It is modelled on the US stock exchanges. The full rules, with every edge case and the test that holds each, are in [the developers' page](architecture/market-rules.md). Nothing here is real: the companies are invented and the money is play money.

## Prices and shares

- A price is a multiple of **one cent**, or of a hundredth of a cent below $1.00. Any other price is refused.
- Orders are for whole shares, any number from 1. The round lot is 100, but smaller orders trade the same way.
- One order can be for at most 1,000,000 shares and $10,000,000, and an account can have 500 orders open.
- You can only sell shares you own, and only buy what your cash covers. An open order sets its cash or shares aside until it trades or ends.

## Orders

| Order | What it does |
|---|---|
| **Limit** | Trades at your price or better. What does not trade waits in the book. |
| **Market** | Trades at once at the best prices there are, never beyond the price band. What is left is cancelled. |
| **Stop** | Waits, unseen, until the last trade reaches your stop price; then it is a market order. |
| **Stop limit** | The same, but it becomes a limit order. |

| It stands | Until |
|---|---|
| **Day** | The end of the trading day. |
| **Good till cancelled** | You cancel it, or 90 trading days pass. |
| **Good till date** | The close of the trading day in which the time you name passes. |
| **Immediate or cancel** | Now: what can trade does, the rest is cancelled. |
| **Fill or kill** | Now: all of it trades, or none. |
| **At the open** | The opening auction only. |
| **At the close** | The closing auction only. It is taken until two minutes before that auction. |

**All or none** can be added to an order: it trades in full or not at all, and waits until it can. Most real exchanges no longer have it.

## Who trades first

The best price goes first. At one price, the order that came first goes first. A trade happens at the price of the order that was waiting.

Changing an order keeps its place only if you lower its quantity and leave its price alone. A new price or a larger quantity sends it to the back of the queue.

**You never trade with yourself.** If your order would meet another of yours, the new one is cancelled. An account can choose instead to cancel the older one, to cancel both, or to take the smaller quantity off each.

## The trading day

A whole day passes in four hours, so that every part of it can be seen:

| Part | Lasts | What happens |
|---|---|---|
| Closed | 20 min | Orders can be cancelled, not placed. |
| Pre-open | 10 min | Orders are collected. Nothing trades. |
| Opening auction | an instant | Everything that can trade does, at one price. It comes at a random moment in the last 15 seconds of the pre-open. |
| Open | 3 h 20 min | Orders trade as they meet. |
| Closing call | 10 min | Orders are collected again. |
| Closing auction | an instant | One price again: the day's close. |

**An auction** picks the one price at which the most shares trade. If several do, it takes the one that leaves the fewest shares over, then the one closest to the last price, then the higher. While orders are being collected, the price the auction would have now is shown every second.

An exchange that hosts this software can run the hours of New York instead.

## Price bands and pauses

Each symbol trades inside a band around its average price of the last five minutes: 5 % either way for the large companies, 10 % for the others, and wider for prices under $3. The band is doubled just after the open and just before the close.

- Nothing trades outside the band. A buy above it or a sell below it is moved to the band's edge, and you are told.
- If the best price stays at the edge for 15 seconds, trading in the symbol **pauses for five minutes** and starts again with an auction.
- The exchange can also **halt** a symbol, with no set end.

These minutes are minutes of the trading day, which here pass faster than the clock's.

## When an order is refused

The reason is always one of these, the same over the web and over FIX: unknown symbol, market closed, symbol halted, invalid price increment, invalid quantity, price outside bands, TIF not valid in this phase, duplicate client order id, unknown order, too late to cancel, exchange busy, insufficient buying power, insufficient shares, order too large, rate limit exceeded, protocol version mismatch, too many open orders, request pending.

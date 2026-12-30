# Market rules

How this exchange trades, for whoever trades on it. It is modelled on the US stock exchanges. The full rules, with every edge case and the test that holds each, are in [the developers' page](architecture/market-rules.md). Nothing here is real: the companies are invented and the money is play money.

## Prices and shares

- A price is a multiple of **one cent**, or of a hundredth of a cent below $1.00. Any other price is refused.
- Orders are for whole shares, any number from 1. The round lot is 100, but smaller orders trade the same way.
- One order can be for at most 1,000,000 shares and $10,000,000, and an account can have 500 orders open.
- Unless an order says that it may borrow, you can only sell shares you own, and only buy what your cash covers. An open order sets its cash or shares aside until it trades or ends.

## Borrowing

An order can be allowed to borrow: money, to buy more than your cash covers, or shares, to **sell short** what you do not have and buy it back later. It is said on each order; without it nobody owes anything.

- **To take on more**, your own money must be at least half of all you have a stake in. With $100,000 you can hold $200,000 of shares, or sell $200,000 short.
- **To keep it**, your own money must stay above a quarter of the shares you hold and three tenths of those you owe. Below that the exchange closes positions for you, the largest first, until there is room again.
- Buying back what you owe is always allowed.
- **Borrowed money costs** the central bank's rate and 1.5 % more a year, taken each night.
- **Borrowed shares cost** from 0.3 % a year when there are plenty to 80 % when nearly all are lent; the page of a company says what its shares cost now. There may be none left: then nobody can sell it short until somebody buys back.

A short sale loses when the price rises, and there is no limit to how far that can go.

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

### Orders that do not show

Everybody sees the book, so a large order in it tells everybody something. A limit order can keep that to itself:

| It shows | What that means |
|---|---|
| **All of it** | The ordinary order. |
| **A part** (an *iceberg*) | A piece at a time. When a piece has traded the next is shown, at the back of the queue. |
| **Nothing** (*hidden*) | It is in no figure of the book. At one price, every order that shows goes before it. |
| **Nothing, in the middle** (*midpoint*) | It trades at the price halfway between the best bid and the best offer, never beyond your limit, and moves with them. Both sides save half the spread. |

Your trades are printed like everybody's: a price where the book showed nothing is how others find out.

## Fees and rewards

An order that trades at once takes from the book, one that waited gives to it. The exchange charges the first and pays a part of it to the second, as US exchanges do:

| | At $1.00 or more | Below $1.00 |
|---|---|---|
| **You took** | 0.3 cents a share | 0.3 % |
| **You waited** | you get 0.2 cents a share | nothing |

Auctions are free. What your day's trades come to is settled in the night, with interest and dividends; the *Fills* list has the fee of each trade.

## Who trades first

The best price goes first. At one price, the order that came first goes first. A trade happens at the price of the order that was waiting.

Changing an order keeps its place only if you lower its quantity and leave its price alone. A new price or a larger quantity sends it to the back of the queue.

**You never trade with yourself.** If your order would meet another of yours, the new one is cancelled. An account can choose instead to cancel the older one, to cancel both, or to take the smaller quantity off each.

## The trading day

A whole day passes in eight hours, three to a day of the calendar. Trading goes on for as long as it does in New York:

| Part | Lasts | What happens |
|---|---|---|
| Closed | 1 h | Orders can be cancelled, not placed. |
| Pre-open | 30 min | Orders are collected. Nothing trades. |
| Opening auction | an instant | Everything that can trade does, at one price. It comes at a random moment in the last 15 seconds of the pre-open. |
| Open | 6 h 20 min | Orders trade as they meet. |
| Closing call | 10 min | Orders are collected again. |
| Closing auction | an instant | One price again: the day's close. |

**An auction** picks the one price at which the most shares trade. If several do, it takes the one that leaves the fewest shares over, then the one closest to the last price, then the higher. While orders are being collected, the price the auction would have now is shown every second.

An exchange that hosts this software can run the hours of New York instead.

## The night

While the market is closed the exchange settles: fees and rewards, interest on what you owe, and what companies have decided.

- **A dividend** is paid to whoever holds the shares at the close of the day that was named. Whoever owes them pays it.
- **A split** gives you more shares, each worth that much less. What you have in all stays the same. Orders in that company are cancelled.
- **A company that fails** trades for one last day, and then its shares are worth nothing. Whoever sold it short owes nothing.
- **New companies** are listed, up to 100, with an opening auction like any other day's.

When a company comes, leaves or is split, the orders of its market that would have outlived the day are cancelled too.

## Lead market makers

Each company has one simulated market maker as its lead. It has promised to be there: a bid and an offer of a round lot at least, no more than 4 % apart, all day. The page of a company says how it has kept that: how much of the day it was there, how often at the best price, and how far apart.

## Price bands and pauses

Each symbol trades inside a band around its average price of the last five minutes: 5 % either way for the large companies, 10 % for the others, and wider for prices under $3. The band is doubled just after the open and just before the close.

- Nothing trades outside the band. A buy above it or a sell below it is moved to the band's edge, and you are told.
- If the best price stays at the edge for 15 seconds, trading in the symbol **pauses for five minutes** and starts again with an auction.
- The exchange can also **halt** a symbol, with no set end.

## The whole market

If all companies together fall far in one day, all of them pause. How far is measured by the index, against its last close:

| It has fallen | Trading pauses |
|---|---|
| 7 % | 15 minutes; not in the last 35 minutes of the day |
| 13 % | 15 minutes; the same |
| 20 % | for the rest of the day |

Each level counts once a day. Trading goes on with an auction.

## When an order is refused

The reason is always one of these, the same over the web and over FIX: unknown symbol, market closed, symbol halted, invalid price increment, invalid quantity, price outside bands, TIF not valid in this phase, duplicate client order id, unknown order, too late to cancel, exchange busy, insufficient buying power, insufficient shares, order too large, rate limit exceeded, protocol version mismatch, too many open orders, request pending.

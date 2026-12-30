# Market rules

How the exchange behaves, modelled on US equities venues (Nasdaq and NYSE Arca rulebooks, Reg NMS tick sizes, the Limit Up–Limit Down plan), simplified where a single venue makes a rule meaningless. Every rule here has tests in `tests/engine/rules/`, and `docs/market-rules.md` explains them for users.

The rule tests are tables (`tests/engine/rules/*.toml`, TOML because the project already reads it): each case sets a book up, gives it inputs, and lists exactly what they must put out. The engine and the reference model must each match the table, so the table is what decides.

## Prices and quantities

- Prices are integers in 1/10,000 dollar. **Tick size:** $0.01 for prices at or above $1.00, $0.0001 below. Instruments may override with their own tick table in the seed data. Off-tick prices are rejected (`invalid price increment`).
- Quantities are whole shares, minimum 1 and at most 1,000,000,000 (`invalid quantity` beyond; gateway limits are far lower). The round lot is 100 (shown in the UI); odd lots trade normally. Prices are positive and at most $100,000,000.
- Gateway limits ([Gateway](gateway.md)) cap order size and notional before an order reaches the engine.

## Order types and instructions

| | FIX | Behaviour |
|---|---|---|
| Limit | `40=2` | Matches at its price or better; the rest rests (unless the TIF says otherwise) |
| Market | `40=1` | Matches immediately against the opposite side, never beyond the price band (a *collar*); any rest is cancelled. Rejected during a halt; queued for the cross in pre-open and closing call |
| Stop | `40=3` | Rests unseen until the last trade price reaches the stop (buy: ≥, sell: ≤), then enters as a market order |
| Stop limit | `40=4` | As stop, but enters as a limit order at its limit price |

| Time in force | FIX `59` | Behaviour |
|---|---|---|
| Day | `0` | Expires at the end of the trading day, after the closing cross |
| GTC | `1` | Persists across trading days; expires after `max_gtc_days` trading days (default 90) |
| At the open | `2` | Only participates in the opening (or reopening) cross; the rest is cancelled. Rejected outside pre-open |
| IOC | `3` | Fills what it can immediately; the rest is cancelled |
| FOK | `4` | Fills completely and immediately, or is cancelled without any fill |
| GTD | `6` | As GTC, but expires at the end of the trading day in which `ExpireTime` (`126`) passes; one that has passed already makes it a day order |
| At the close | `7` | Only participates in the closing cross. Accepted until the closing call cutoff |

- **All-or-none** (`18=G`): never partially filled. A resting AON order is skipped by sweeps that cannot fill it entirely and does not block orders behind it; an incoming AON is matched only if its whole quantity is available within its limit, and otherwise rests untouched (or is cancelled, if its type or time in force does not rest). A resting AON order is only filled by an incoming order large enough; it may rest across the spread, and orders that arrive later on its own side do not add up against it. Real lit venues mostly have no AON orders.
- **Whether an order can fill completely** (fill-or-kill, incoming all-or-none) is decided by walking the book exactly as the sweep would: best price first, passing over all-or-none orders too large for what is still needed at that point. Meeting an order of its own account counts as not being able to, unless the instruction is cancel oldest (that order would be cancelled and the walk goes on).
- **Stops.** A stop whose price the last trade has already reached when it arrives (or when a replace moves it there) enters at once. Otherwise it waits, and after each input the stops reached by that input's trades enter: buy stops at or below the highest of those trades, from the lowest stop price up, then sell stops at or above the lowest, from the highest down; first come first at one price. They enter one after the other after the input is fully processed (no recursion inside a sweep), and the trades they make can reach further stops. A triggered stop is not reported as such: its fills, or the cancel of what a stop market order could not fill, say so. Stops trigger on auction prints too.

## Orders that do not show

`display` (`DisplayKind` in `idl/common.idl`; in the engine one of the `Terms`, so that all-or-none and these exclude each other), of limit orders that may wait: day, good-till-cancel and good-till-date; a midpoint order may be immediate-or-cancel too. Any other is refused `TIF not valid in this phase`.

- **Iceberg** (`display_quantity`, less than the order's quantity, or `invalid quantity`). In the book it shows a piece. When a piece is gone the next goes to the back of its level's queue, and the level's update says what is shown. The first piece may be smaller, so that the last is whole: 250 with pieces of 100 begins with 50. An order that sweeps the level meets every piece in its turn.
- **Hidden.** In no level, no count and no snapshot. At one price it comes after all that show; a better price of its own comes before a worse one that shows.
- **Midpoint.** Its price is the middle between the best bid and offer that show, to a hundredth of a cent, never beyond its own limit. It trades with what arrives, or, itself arriving, with what rests there or better. It rests in no level; without a middle (a side is empty, the book is crossed or the middle is outside the bands) it waits. A sweep takes the middle as it was when the sweep began.
- **In a cross** a hidden or iceberg order takes part with all of its quantity, at its limit; a midpoint order does not take part.
- **Reports** to who placed it say what it is; prints say nothing.

## Fees and rewards

`fee_of` (`types.hpp`), in each trade's report: the aggressor pays $0.0030 a share and the resting order gets $0.0020 at $1.00 and above; below, the aggressor pays 0.3 % and nobody gets anything. A cross is free. The engine works it out so that every report says it; it is paid in the night ([Data service](data-service.md)), so that a balance does not move by tenths of a cent all day.

## Lead market makers

The simulator's three makers share the companies out as leads. The promise: a two-sided quote of a round lot at least, no wider than 4 % of the price, whenever the company trades. `Simulator::duty` counts, over the day, how much of it the lead was there, how much at the best price and how far apart; the gateway that runs the bots publishes that for each company every second (`dse.quoting.v1`), and `GET /companies` has it.

## Priority and matching

- **Price, then time.** Within a level, first in first out by sequencer stamp. Executions happen at the resting order's price.
- An incoming order sweeps levels best-first until filled, until its limit, or until the band.
- **Cancel/replace** (`35=G`): keeps time priority only when the quantity is decreased and the price is unchanged; a price change or a quantity increase loses priority (re-queued at the back). Replacing to a quantity at or below the filled quantity cancels the remainder. Side, symbol and order type cannot change (rejected). A replace of an order that is fully filled or unknown gets `OrderCancelReject` with `102=1` (unknown order) or `102=0` (too late).
- **Self-trade prevention:** two orders of the same account never trade. Default *cancel newest* (the incoming order's remaining quantity is cancelled); accounts may choose *cancel oldest*, *cancel both*, or *decrement and cancel* in settings or per order with tag `7928` (values `N`, `O`, `B`, `D`). Bots use cancel oldest. The incoming order's instruction decides; the gateway fills in the account's setting when the order carries none, and the engine reads "none" as cancel newest. *Decrement and cancel* takes the smaller order's remaining quantity off both orders' quantities: the smaller is cancelled, the larger is reported `restated` with what is left and carries on (a resting one keeps its place); two equal orders are both cancelled. Fills made before the orders met stand.
- **Mass cancel** (`35=q`): an account's open orders in one symbol or in all, waiting stops included, oldest first, each with its own cancel report; then one report with the count.
- **What is checked first.** A new order is rejected for the first of: unknown symbol, invalid quantity, invalid price increment (limit and stop prices), time in force not valid in this phase, an id that one of the same gateway's open orders already has (`duplicate client order id`; the gateway itself refuses the reuse of a `ClOrdID` within the day), no room (`exchange busy`). A replace is refused for the first of: order not found, invalid quantity, invalid price increment, id in use.
- **Cancel/replace, in full.** The new quantity is the order's total quantity; what is left is that less what has filled. After a replace the order is known by the replace's id. The order keeps its place only if no price changed (limit, and the stop price of a waiting stop) and nothing more is left to fill than before; otherwise it enters as if new, at the back, and may trade at once.

## The trading day

Each market has a schedule. The **compressed schedule** (default for the public instance) runs a whole trading day in a cycle (default 8 hours, three to a day of the calendar, so that a visitor sees every phase and trading goes on for as long as in New York); the **real schedule** uses US Eastern time and the NYSE holiday calendar in seed data. Session time maps 09:30–16:00 onto the continuous phase so the UI can show a familiar clock.

| Phase | Default length (compressed) | Accepts | Matching |
|---|---|---|---|
| Closed | 1 h | cancels only | none; Day and expired GTD orders are cancelled at its start |
| Pre-open | 30 min | all order types and TIFs | none; the indicative opening price and imbalance are published every second |
| Opening cross | instant, at a random moment in the last 15 s of pre-open | — | single-price auction |
| Continuous | 6 h 20 min | all except at-the-open | continuous matching |
| Closing call | 10 min | all; at-the-close until the cutoff 2 min before the end; cancels of at-the-close orders until the cutoff | none; indicative close and imbalance published every second |
| Closing cross | instant | — | single-price auction including all resting orders |

**Single-price auction:** the price that maximizes executed volume; ties broken by the smallest unmatched quantity at that price, then by the price closest to the reference price (the previous close for the open, the last trade for the close and reopenings), then by the higher price. Orders execute at that one price in price-then-time priority. Market and at-the-open/at-the-close orders have priority over limit orders at the same price. The cross price must be inside the band. Prints carry the condition `opening cross`, `closing cross` or `reopening cross`.

How the day runs, in full:

- **Starting.** A market that has had no input is not started. Its first input (the engine gives a new market a `wake` timer) puts it in the phase its schedule gives that moment, with no cross and no expiry for what would have come before. From then on a phase ends when its timer comes; if the timer is late (the engine was down), every phase that has ended by then ends in turn, each with its cross and its expiries.
- **The schedules.** Compressed: the cycle is closed, pre-open, continuous, closing call, and cycles are counted from the Unix epoch, so every engine with the same schedule is in the same phase at the same moment. Real: continuous trading starts at 09:30 Eastern on weekdays that are not holidays, the pre-open ends there and the closing call follows continuous trading; Eastern time follows the United States' rule in force since 2007 (daylight time from the second Sunday of March to the first Sunday of November). The closed phase belongs to the trading day that follows it.
- **The opening cross** comes at a moment in the last 15 seconds of the pre-open that is not announced; it is fixed by the trading day and the market, so that a replay of the journal finds it again. Continuous trading begins with the cross, so the pre-open ends that much early; the phase message still names the scheduled end.
- **Who is taken when.** Closed: nothing new and no replace (`market closed`); cancels and mass cancels are carried out. Pre-open and closing call: a limit order rests without matching (the book may cross), a market order is held for the cross of that call, an immediate-or-cancel or fill-or-kill order is accepted and cancelled at once, a stop waits (nothing trades, so nothing triggers). An at-the-open order is taken only in a pre-open. An at-the-close order is taken whenever the market is open until the cutoff, and held; after the cutoff it can be neither entered, cancelled nor changed (`TIF not valid in this phase`, `too late to cancel`), and a mass cancel passes it over. A stop cannot be at-the-open or at-the-close.
- **Who takes part in a cross:** the book's limit orders, the market orders held during the call, and the at-the-open (opening) or at-the-close (closing) orders. All-or-none orders take no part: a cross fills its marginal orders in part. Self-trade prevention does not apply: as on the US venues' crosses, everything executes against the cross at one price and the pairing of buyers with sellers is only how it is reported, so an account's buy and its sell may both execute.
- **In what order.** Each side is filled in this order until the matched quantity is reached: market orders as they arrived; then by price, the best first; at one price the held orders (at-the-open, at-the-close) before the book's, each as they arrived. Buyers and sellers are paired in that order; each pair is a trade: the buyer's report, the seller's report, the print (neither side is the aggressor). Then the book's levels the cross took from, bids from the highest and offers from the lowest, each once. Then the held orders that were only for this cross and are not filled are cancelled, oldest first. When no price would trade anything there is no cross, and those orders are cancelled all the same.
- **After the crosses of all symbols** the market enters its next phase; then the stops the cross prints reached enter (after an opening cross into continuous trading; after a closing cross a stop-limit order rests and a stop market order is cancelled), and the statistics follow.
- **Indicative.** Each second of a call, a symbol's indicative (price, matched quantity, and what would be left over on which side) is published if it differs from the last one published in that call; a call starts with none. When no price would trade anything the indicative is "none".
- **The end of the day.** After the closing cross and the change to closed, the orders that do not outlive the day expire, oldest first: day orders, good-till-date orders whose time has passed, good-till-cancel orders at the close of their `max_gtc_days`-th trading day (the day they came counts). Each symbol's last trade becomes its previous close and its figures for the day start over.

## Price bands and halts (Limit Up–Limit Down, single venue)

- **Reference price:** the mean trade price over the last 5 session-minutes (the previous close until the first trade), recalculated when it moves by 1 % or more.
- **Band percentage** by reference price: 5 % above $3 for tier-1 instruments, 10 % for tier 2; 20 % between $0.75 and $3; the lesser of $0.15 or 75 % below $0.75. Doubled during the first 15 and last 25 session-minutes of continuous trading. Tiers come from the seed data.
- No execution happens outside the bands. A limit buy priced above the upper band (or sell below the lower) is re-priced to the band and rests, with `price adjusted` in its report; a market order's sweep stops at the band.
- **Limit state:** when the best offer equals the lower band or the best bid equals the upper band, the symbol enters limit state for 15 session-seconds. If it does not leave limit state in that time, trading **pauses** for 5 session-minutes and reopens with a reopening cross (orders accepted during the pause as in pre-open).
- Administrative halts ([Matching engine](matching-engine.md)) behave like a pause with no automatic end.

In full:

- **Session time.** A trading day's continuous trading and closing call together are 6 h 30 min of session time, whatever they take on the clock: under a schedule with a shorter day a session-minute is that much shorter. With the default day it is a minute of the clock.
- **The reference price** is the previous close until the symbol trades. After each input that traded, and everything that input set off, the mean is taken of the prices of the symbol's trades of the day in the last five session-minutes (each trade counts once, whatever its size; the time is kept in steps of ten session-seconds, the current step and the 29 before it); if that mean is 1 % of the reference price or more away from it, it is the new reference price. So one order, however large, trades inside the bands as they were when it came. At the close the reference price is the previous close again.
- **The bands** are the lowest valid price at or above the reference price less the width, and the highest valid price at or below the reference price plus the width. The width is doubled outside continuous trading, until 15 session-minutes after the scheduled start of continuous trading, and from 25 session-minutes before its end; the change comes with a timer of the market. An operator can give a symbol its own percentage, from 0.01 % to 50 % ([Matching engine](matching-engine.md)); it is doubled like the rule's.
- **A limit beyond the band** on the side it trades towards (a buy above the upper band, a sell below the lower) is brought to the band when the order is accepted, when a replace puts it at the back, and when a stop-limit order is triggered, in every phase: the order is reported `restated` with its new limit, which it keeps. Orders priced far away on their own side (a buy far below, a sell far above) rest where they are.
- **A sweep stops at the band:** what is left of a market order is cancelled, of a limit order rests at the band; a fill-or-kill or all-or-none order counts only what is inside the bands.
- **Orders for a cross** (at-the-open, at-the-close) are not re-priced: a limit outside the bands is rejected (`price outside bands`), when entered and when replaced. If the bands move later, a limit beyond a band stands for that band in the cross and keeps its place among the others; a cross price is always inside the bands.
- **When the bands move,** the bids above the new upper band and the offers below the new lower band go to the band, the best first, behind what rests there: the levels they leave are published, then each order is reported `restated`, then the band's level.
- **Limit state** is shown in the symbol's statistics. Trading goes on in it. It ends when no quote is at a band any more (filled, cancelled, or the bands moved), and begins anew, with a new 15 session-seconds, when one is again.
- **A pause** is announced with its reason and the time of the reopening. During it the symbol takes orders as in a call: limit orders rest without matching, market orders are held for the reopening cross, stops wait; immediate-or-cancel and fill-or-kill orders are rejected (`symbol halted`), at-the-open orders too (`TIF not valid in this phase`); at-the-close orders are held as always. Its indicative is published each second that it changes. The reopening cross leans on the day's last trade (the previous close before any) and its prints carry `reopening cross`; the market orders it does not fill are cancelled; then the symbol is announced as trading, the stops the cross reached enter, and the statistics follow. If the symbol is still at a band, a new limit state begins.
- **A pause that has not ended when continuous trading does** ends with it, without a cross: the symbol is in the closing call with its market, and the market orders held in the pause take part in the closing cross.
- **An administrative halt** is a pause without an end, in any phase. When the operator resumes the symbol during continuous trading it reopens with a cross as after a pause; otherwise it is simply in its market's phase again. While halted a symbol has no opening or closing cross, and the orders that were only for that cross are cancelled when it would have been. A halt lasts across trading days. Halting or resuming the market is halting each symbol, or resuming each halted one.
- **The other operator commands** ([Matching engine](matching-engine.md)). *Cancel an account's orders:* every open order of the account, oldest first, also an at-the-close order after the cutoff; each is reported cancelled to the gateway it came through. *End the trading day:* in any phase but closed, the closing crosses run at once, the market is closed until the next scheduled pre-open, and the day ends as at any close.
- **At the end of the day** every symbol's statistics are published, with the new previous close and the new day's reference price and bands.

## The whole market

The market-wide circuit breakers of the US exchanges, with the index of all companies ([News](news.md)) in the place of the S&P 500.

| Level | The index is below its last close by | Trading pauses for |
|---|---|---|
| 1 | 7 % | 15 session-minutes |
| 2 | 13 % | 15 session-minutes |
| 3 | 20 % | the rest of the trading day |

- Levels 1 and 2 pause trading once each in a trading day, and not in the last 35 session-minutes of continuous trading; level 3 does at any time. A fall straight past a level counts for the highest it reached.
- The data service, which has every company's last price, watches the index each second and halts every symbol of every market by the operator's command ([Matching engine](matching-engine.md)), and resumes them when the time is over, the trading day ends or the market closes. To an engine it is an administrative halt; the pause is in the database, so a data service that takes the lead ends one that another began.
- The pause is on the website, on the `world` channel, and a headline when it begins and ends.

## Market data

- Level 2: aggregate quantity and order count per price level, full depth, as incremental updates plus periodic and on-request snapshots. Clients may subscribe to top N levels (default 10).
- Trades: price, quantity, aggressor side, condition, trade id, session time.
- Statistics per symbol: previous close, open, high, low, last, change, volume, VWAP, phase, bands, limit state, halt reason.
- Auction indicative messages during calls: indicative price, matched volume, imbalance quantity and side.

How the engine publishes it (the messages are in [Messaging](messaging.md)):

- **A level's update** is its whole new state: the aggregate quantity and the number of orders at that price on that side, quantity 0 when the level is gone. It follows the event that changed the level; a sweep publishes each level once, when it has done with it. A consumer that applies every update holds the engine's book: the tests check this after every input.
- **A print** carries the side of the incoming order as the aggressor; in a cross neither side is, and the print says which cross.
- **Statistics** carry the previous close, the day's open, high, low and last, the volume and the notional (the sum of price × quantity), the bands' reference price, the two bands and the limit state. The change is the last less the previous close and the VWAP the notional over the volume: they are worked out where they are shown. Statistics are published after every input that changed any of them, and for every symbol at the end of the day; before a symbol's first trade of the day its open, high, low and last are 0.
- **The phase** is published for the market when it changes, with its scheduled end; **a pause or halt** for the symbol, with the scheduled reopening of a pause, and again when the symbol trades.
- **A book snapshot** is a symbol's whole book (bids from the highest, then offers from the lowest), its statistics, its market's phase and its halt reason, as of a named market-data update: exactly the updates up to that one, so a consumer applies the later ones on top. Every symbol's snapshot is published once in every `DSE_SNAPSHOT_INTERVAL`, the symbols of a market one after the other across the interval. A consumer whose missed updates are no longer kept for retransmission gets the market's snapshots at once ([Messaging](messaging.md)).
- **Top N levels** is a subscription at the gateway ([Web API](web-api.md)): the engine always publishes full depth.

## Rejections

Reasons are an enumeration with fixed text (golden-tested), shared by FIX `58`/`103` and the web API: unknown symbol, market closed, symbol halted, invalid price increment, invalid quantity, price outside bands (only for at-the-open/at-the-close limit prices), TIF not valid in this phase, duplicate client order id, unknown order, too late to cancel, exchange busy, insufficient buying power, insufficient shares, order too large, rate limit exceeded, protocol version mismatch, too many open orders, and request pending (a replacement of the order is on its way; the last two are the gateway's, [Gateway](gateway.md)). The texts are those words (`Reasons.EveryReasonHasItsFixedText`).

## What the tests hold

- A rule test per row and bullet above, written as a table of input streams and expected outputs (`tests/engine/rules/*.toml`, run by one data-driven test, `Table/Rules.EngineAndModelDoWhatTheTableSays`): `priority.toml`, `orders.toml`, `cancel-replace.toml`, `self-trade.toml`, `rejections.toml`, `trading-day.toml`, `bands.toml`, `market-data.toml`, `unseen.toml` (104 cases). The rejections the gateway decides (buying power, shares, order size, rate limit, protocol version) are tested with the gateway.
- Auction tests cover every tie-break, market-order priority, and empty or one-sided books; the indicative price published in the last second equals the cross price when nothing changes. `tests/engine/rules/trading-day.toml`: "among prices that trade the same, the cross takes the one that leaves the least unmatched", "…the one closest to the previous close", "and among those equally close, the higher", "in a cross market and at-the-open orders are filled before limit orders at the same price", "with one side only there is no cross…", "the last indicative before the cross is the price and quantity of the cross" (18 cases in all).
- Iceberg, hidden and midpoint orders: who goes first, what is shown, and what a sweep pays. `tests/engine/rules/unseen.toml` (8 cases), and the differential test's streams have them.
- Limit state and pause timings verified with a fake clock across band doublings. `tests/engine/rules/bands.toml`: "after fifteen session-seconds of limit state the symbol pauses for five session-minutes and reopens with a cross", "limit state ends when the quote at the band is gone, and no pause follows", "when the bands narrow, a bid that is now at the upper band puts the symbol in limit state, and the pause follows", "when the bands widen, the quote is no longer at a band: limit state ends and its timer does nothing", "a pause that has not ended when continuous trading does ends with it…" (23 cases in all); `SessionTime.*`, `Bands.*`.
- Cancel/replace priority rules verified with a book where priority decides who fills. `tests/engine/rules/cancel-replace.toml` ("a replace that only lowers the quantity keeps its place in the queue", "a replace that raises the quantity goes to the back of the queue", and twelve more).
- All four self-trade prevention modes, including partial fills. `tests/engine/rules/self-trade.toml` (seven cases).
- The model matcher ([Matching engine](matching-engine.md)) implements these rules independently, and the differential test covers all phases. `Differential.EngineAndModelAgreeOnRandomStreams`: the random streams run through four trading days each, timers and operator commands included, and must agree on every phase change, indicative, cross, expiry, band, limit state, pause, halt and reopening.

# 05 — Market rules

How the exchange behaves, modelled on US equities venues (Nasdaq and NYSE Arca rulebooks, Reg NMS tick sizes, the Limit Up–Limit Down plan), simplified where a single venue makes a rule meaningless. Every rule here has tests in `tests/engine/rules/`, and `docs/market-rules.md` explains them for users.

## Prices and quantities

- Prices are integers in 1/10,000 dollar. **Tick size:** $0.01 for prices at or above $1.00, $0.0001 below. Instruments may override with their own tick table in the seed data. Off-tick prices are rejected (`invalid price increment`).
- Quantities are whole shares, minimum 1. The round lot is 100 (shown in the UI); odd lots trade normally.
- Gateway limits (spec 07) cap order size and notional before an order reaches the engine.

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
| GTD | `6` | As GTC, but expires at `ExpireTime` (`126`, session time) |
| At the close | `7` | Only participates in the closing cross. Accepted until the closing call cutoff |

- **All-or-none** (`18=G`): never partially filled. A resting AON order is skipped by sweeps that cannot fill it entirely and does not block orders behind it; an incoming AON is matched only if its whole quantity is available within its limit. The original project supported AON; real lit venues mostly do not, which the docs mention.
- Stops trigger in price then time order; orders triggered by one trade enter after that trade's input is fully processed, in trigger order (no recursion inside a sweep). Stops trigger on auction prints too.

## Priority and matching

- **Price, then time.** Within a level, first in first out by sequencer stamp. Executions happen at the resting order's price.
- An incoming order sweeps levels best-first until filled, until its limit, or until the band.
- **Cancel/replace** (`35=G`): keeps time priority only when the quantity is decreased and the price is unchanged; a price change or a quantity increase loses priority (re-queued at the back). Replacing to a quantity at or below the filled quantity cancels the remainder. Side, symbol and order type cannot change (rejected). A replace of an order that is fully filled or unknown gets `OrderCancelReject` with `102=1` (unknown order) or `102=0` (too late).
- **Self-trade prevention:** two orders of the same account never trade. Default *cancel newest* (the incoming order's remaining quantity is cancelled); accounts may choose *cancel oldest*, *cancel both*, or *decrement and cancel* in settings or per order with tag `7928` (values `N`, `O`, `B`, `D`). Bots use cancel oldest.

## The trading day

Each market has a schedule. The **compressed schedule** (default for the public instance) runs a whole trading day in a cycle (default 4 hours) so a visitor sees every phase; the **real schedule** uses US Eastern time and the NYSE holiday calendar in seed data. Session time maps 09:30–16:00 onto the continuous phase so the UI can show a familiar clock.

| Phase | Default length (compressed) | Accepts | Matching |
|---|---|---|---|
| Closed | 20 min | cancels only | none; Day and expired GTD orders are cancelled at its start |
| Pre-open | 10 min | all order types and TIFs | none; the indicative opening price and imbalance are published every second |
| Opening cross | instant, at a random moment in the last 15 s of pre-open | — | single-price auction |
| Continuous | 3 h 20 min | all except at-the-open | continuous matching |
| Closing call | 10 min | all; at-the-close until the cutoff 2 min before the end; cancels of at-the-close orders until the cutoff | none; indicative close and imbalance published every second |
| Closing cross | instant | — | single-price auction including all resting orders |

**Single-price auction:** the price that maximizes executed volume; ties broken by the smallest unmatched quantity at that price, then by the price closest to the reference price (the previous close for the open, the last trade for the close and reopenings). Orders execute at that one price in price-then-time priority. Market and at-the-open/at-the-close orders have priority over limit orders at the same price. The cross price must be inside the band. Prints carry the condition `opening cross`, `closing cross` or `reopening cross`.

## Price bands and halts (Limit Up–Limit Down, single venue)

- **Reference price:** the mean trade price over the last 5 session-minutes (the previous close until the first trade), recalculated when it moves by 1 % or more.
- **Band percentage** by reference price: 5 % above $3 for tier-1 instruments, 10 % for tier 2; 20 % between $0.75 and $3; the lesser of $0.15 or 75 % below $0.75. Doubled during the first 15 and last 25 session-minutes of continuous trading. Tiers come from the seed data.
- No execution happens outside the bands. A limit buy priced above the upper band (or sell below the lower) is re-priced to the band and rests, with `price adjusted` in its report; a market order's sweep stops at the band.
- **Limit state:** when the best offer equals the lower band or the best bid equals the upper band, the symbol enters limit state for 15 session-seconds. If it does not leave limit state in that time, trading **pauses** for 5 session-minutes and reopens with a reopening cross (orders accepted during the pause as in pre-open).
- Administrative halts (spec 04) behave like a pause with no automatic end.

## Market data

- Level 2: aggregate quantity and order count per price level, full depth, as incremental updates plus periodic and on-request snapshots. Clients may subscribe to top N levels (default 10).
- Trades: price, quantity, aggressor side, condition, trade id, session time.
- Statistics per symbol: previous close, open, high, low, last, change, volume, VWAP, phase, bands, limit state, halt reason.
- Auction indicative messages during calls: indicative price, matched volume, imbalance quantity and side.

## Rejections

Reasons are an enumeration with fixed text (golden-tested), shared by FIX `58`/`103` and the web API: unknown symbol, market closed, symbol halted, invalid price increment, invalid quantity, price outside bands (only for at-the-open/at-the-close limit prices), TIF not valid in this phase, duplicate client order id, unknown order, too late to cancel, exchange busy, insufficient buying power, insufficient shares, order too large, rate limit exceeded, and protocol version mismatch.

## Acceptance criteria

- [ ] A rule test per row and bullet above, written as a table of input streams and expected outputs (`tests/engine/rules/*.yaml`, run by one data-driven test).
- [ ] Auction tests cover every tie-break, market-order priority, and empty or one-sided books; the indicative price published in the last second equals the cross price when nothing changes.
- [ ] Limit state and pause timings verified with a fake clock across band doublings.
- [ ] Cancel/replace priority rules verified with a book where priority decides who fills.
- [ ] All four self-trade prevention modes, including partial fills.
- [ ] The model matcher (spec 04) implements these rules independently, and the differential test covers all phases.

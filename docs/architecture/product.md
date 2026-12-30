# Product

Who the exchange is for, and what a visitor can do on it.

## Who it is for

1. **Visitors to the public instance**, [exchange.prabhas.io](https://exchange.prabhas.io) (everywhere else the repository says `exchange.example.com`). They arrive with no account, place a trade within seconds, and come away understanding how an exchange works.
2. **Programmers** who run an exchange of their own and point a trading bot at it: a documented WebSocket API and a genuine FIX 4.4 session. The public instance is a website: it does not offer credentials or take FIX from outside.
3. **People reading the code**, who want to see how a low-latency distributed system is put together, measured and tested.
4. **Self-hosters** who want their own exchange: `docker compose up`, or one app per component on any container host, with any topology.

## What a visitor can do

- Open the site and start trading immediately as a **guest** with $100,000 of play money (one click, no form), or first take a **quick tour** of the trade screen and what is behind it. The guest account lives in a signed cookie and in the data service.
- **Sign in with GitHub** at any time to keep the account across devices; the guest's portfolio and history move to the GitHub account. Signing in on a new device with an existing GitHub account offers to merge or discard the guest account.
- See every **market** and symbol, the session phase of each market (pre-open, opening auction, continuous, closing auction, closed, halted), price bands, and the indicative auction price during calls.
- For a symbol: candlestick chart with volume (1 s, 1 m, 5 m, 1 h, 1 trading day), level-2 depth, trade tape, statistics (open, high, low, last, change, volume, VWAP).
- Place every order type the exchange supports ([Market rules](market-rules.md)): limit, market, stop, stop-limit; Day, GTC, IOC, FOK, at-the-open, at-the-close; all-or-none. Click a depth level to prefill the ticket.
- See open orders live; **cancel**, **cancel/replace** (price or quantity, with the priority consequence explained), **mass cancel** (all, by symbol, by side).
- See fills and execution reports as they happen, order history (FIX OrderMassStatus), positions, cash, buying power, realized and unrealized P&L.
- **Reset** the account to the starting balance.
- A **leaderboard** of human accounts by return over the current trading day, a week, a month and all time (bots excluded; display names are GitHub logins or generated guest names).
- **How it works page**: the live topology (gateways, engines with the markets they own, data services, their health and message rates), the path of an order through the system, and links to the code.
- **Watch the exchange live**: a big board of every company, the trading floor, the wire with every headline and who moved which price, and a control room with how it runs and how it went over time. 24 firms and 120 small traders can each be followed: how it decides, its diary, what it has made since it began ([News](news.md), [Simulator](simulator.md)).
- **Borrow**: buy with borrowed money or sell short, up to twice what the account is worth, with positions closed by the exchange when it owes too much ([Gateway](gateway.md), "Borrowing").
- **Hide an order**: show a part of it, nothing of it, or wait unseen in the middle of the spread ([Market rules](market-rules.md)).
- **Look into the machine**: the book as it was over the last minutes, races for a price in slow motion, how far everybody is from the exchange, and one's own place in the queue ([Website](website.md)).

Unless an order says that it borrows, buying power is cash minus open buy orders' reserved notional, and sells are limited to held shares minus shares reserved by open sells. Fees, interest and what companies pay are settled each night ([Data service](data-service.md), "The night").

## Instruments

Fictional companies only (names, tickers and logos invented for the project), so nothing implies a real security. The seed data has at least 24 symbols and a fund that holds them all, across 3 markets with varied price levels (from about $2 to about $900) so tick-size rules and bands are visible. Companies fail and new ones come, of a pool of invented ones ([News](news.md)). Self-hosters provide their own seed file ([Data service](data-service.md)).

## What the tests hold

- A first-time visitor reaches a funded guest account and the trade screen with one click, and a placed order within 2 s of the first byte. `tests/e2e/real.spec.ts`, against the real three services.
- Every feature listed above has an end-to-end test ([Testing](testing.md)). `tests/e2e/*.spec.ts` for what the terminal does, `tests/fix` for FIX and the API.
- Guest-to-GitHub upgrade and merge keep positions, cash, open orders and history exactly; tested with a fake OAuth provider. `tests/fix/session/test_github.py::test_a_merge_keeps_the_guests_positions_cash_open_orders_and_history_exactly` (a guest's fill and resting bid, merged into an account that existed; the bid later fills for the person), `test_a_guest_that_signs_in_keeps_its_account_as_theirs`; `Accounts.Merging*` (3) at the data service.
- Seed instruments are fictional: every ticker and company name in `deploy/seed/` was checked against the directories of US-listed securities and by web search (`deploy/seed/exchange.toml` says how), and the UI labels prices as simulated. 24 companies and the fund in 3 markets, from $2.10 to $872.50: `Seed.TheRepositorysSeedIsValidAndWhatTheProductPromises`. The label is in the terminal's bar on every screen ("Simulated prices, play money") and in the welcome.

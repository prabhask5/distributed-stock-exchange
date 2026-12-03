# 01 — Product

## Who it is for

1. **Visitors to the public instance** (the reference deployment runs at a public URL; the repository uses `exchange.example.com`). They arrive with no account, want to place a trade within seconds, and should come away understanding how an exchange works.
2. **Programmers** who want to point a trading bot at something real: a documented WebSocket API and a genuine FIX 4.4 session over TLS.
3. **People reading the code** (including hiring managers): it should read as a credible, measured, well-tested low-latency system, and its README and architecture page should explain the distributed design in a few minutes.
4. **Self-hosters** who want their own exchange: `docker compose up` locally, or three Dokploy applications, with any topology.

## What a visitor can do

- Open the site and start trading immediately as a **guest** with $100,000 of play money (one click, no form). The guest account lives in a signed cookie and in the data service.
- **Sign in with GitHub** at any time to keep the account across devices; the guest's portfolio and history move to the GitHub account. Signing in on a new device with an existing GitHub account offers to merge or discard the guest account.
- See every **market** and symbol, the session phase of each market (pre-open, opening auction, continuous, closing auction, closed, halted), price bands, and the indicative auction price during calls.
- For a symbol: candlestick chart with volume (1 s, 1 m, 5 m, 1 h, 1 trading day), level-2 depth, trade tape, statistics (open, high, low, last, change, volume, VWAP).
- Place every order type the exchange supports (spec 05): limit, market, stop, stop-limit; Day, GTC, IOC, FOK, at-the-open, at-the-close; all-or-none. Click a depth level to prefill the ticket.
- See open orders live; **cancel**, **cancel/replace** (price or quantity, with the priority consequence explained), **mass cancel** (all, by symbol, by side).
- See fills and execution reports as they happen, order history (FIX OrderMassStatus), positions, cash, buying power, realized and unrealized P&L.
- **Reset** the account to the starting balance.
- A **leaderboard** of human accounts by return over the current trading day and all time (bots excluded; display names are GitHub logins or generated guest names).
- **Developers page**: create and revoke FIX credentials and API tokens, connection details for FIX over TLS and the WebSocket API, copy-paste examples (QuickFIX/J, QuickFIX/n, Python `simplefix`, JavaScript WebSocket).
- **How it works page**: the live topology (gateways, engines with the markets they own, data services, their health and message rates), the path of an order through the system, and links to the code.

Accounts are cash accounts: buying power is cash minus open buy orders' reserved notional; sells are limited to held shares minus shares reserved by open sells. There is no short selling and no margin. Fees are zero.

## Instruments

Fictional companies only (names, tickers and logos invented for the project), so nothing implies a real security. The seed data has at least 24 symbols across 3 markets with varied price levels (from about $2 to about $900) so tick-size rules and bands are visible. Self-hosters provide their own seed file (spec 06).

## Acceptance criteria

- [x] A first-time visitor reaches a funded guest account and the trade screen with one click; end-to-end test measures under 2 s on the CI runner from first byte to a placed order. `tests/e2e/real.spec.ts`, against the real three services: 601 ms locally.
- [x] Every feature listed above has an end-to-end test (spec 14). `tests/e2e/*.spec.ts` for what the terminal does, `tests/fix` for FIX and the API.
- [x] Guest-to-GitHub upgrade and merge keep positions, cash, open orders and history exactly; tested with a fake OAuth provider. `tests/fix/session/test_github.py::test_a_merge_keeps_the_guests_positions_cash_open_orders_and_history_exactly` (a guest's fill and resting bid, merged into an account that existed; the bid later fills for the person), `test_a_guest_that_signs_in_keeps_its_account_as_theirs`; `Accounts.Merging*` (3) at the data service.
- [x] Seed instruments are fictional: every ticker and company name in `deploy/seed/` was checked by search against real listings when it was added, and the UI labels prices as simulated. The seed is done: 24 symbols in 3 markets from $2.10 to $872.50, each ticker and name checked on 2026-12-01 against the Nasdaq Trader symbol directories (all US-listed securities) and by web search (`deploy/seed/exchange.toml` says how; `Seed.TheRepositorysSeedIsValidAndWhatTheProductPromises`). The label is in the terminal's bar on every screen ("Simulated prices, play money") and in the welcome.

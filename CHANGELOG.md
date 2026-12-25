# Changelog

Notable changes to the exchange. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## Unreleased

### Changed

- The libraries are the newest: Fast DDS 3.6.3 and Fast CDR 2.3.8 (a dozen security fixes, and leaks and a hang in its shared memory), uWebSockets 20.81.0, SQLite 3.55.0, libsodium 1.0.23, zlib 1.4, and OpenSSL 3.5.10, the series with long-term support.
- With no `DSE_ALLOWED_ORIGINS` the gateway takes a browser's requests from its own address (the `Origin` of the `Host` the request was sent to) instead of refusing them all: an exchange started with no configuration can make guests. With origins named, nothing changes.
- An engine's memory follows the most orders it has held open, not its limit (`DSE_MAX_ORDERS`): an idle engine of three markets holds 57 MB where it held 495 MB with room for a million orders each.

### Fixed

- When the last reports of a burst of orders were lost between the engine and the gateway, nothing showed it: the orders were told `exchange busy` after five seconds though the engine had them, and an account with 500 of them could send nothing meanwhile. The gateway asks for them after half a second.
- A symbol could be quoted and not traded for minutes: the simulated people who trade at once met the waiting orders of those who do not, which were the same account's. They have an account of their own now.
- The simulated traders would have run out of cash or shares after some weeks and left books with one side. They now start with a trillion dollars and a hundred million shares of each company.
- Behind a reverse proxy whose address changes, as a container's does, all visitors shared the limits of one address: the sixth person in an hour got no guest account. `DSE_TRUSTED_PROXIES` now takes networks (`10.0.0.0/8`), any number of trusted proxies is looked through, `DSE_CLIENT_ADDRESS_HEADER` names another header (`CF-Connecting-IP` behind a Cloudflare tunnel), and the gateway's log says when visitors cannot be told apart. IPv6 visitors are counted by their /64.
- The guide to a platform with one app per component did not say that the gateway needs `DSE_SIM=on`: without it nobody trades.
- Over plain HTTP the guest account was gone with the next page: in Safari at `http://localhost:8080`, in every browser at a server's own address. The session's cookie is `Secure` only for a page that came over HTTPS now.
- A page left open while the gateway was replaced asked its visitor to connect again though it had, and one whose session had ended meanwhile stood still. It comes back by itself, and offers an account when there is none any more.
- The tape began with the first trade a visitor saw happen and said that there were none today. It has the day's earlier trades too.
- In a window 1,366 pixels wide the markets' volumes were cut off, on a phone an order's Change and Cancel lay beyond the edge, and the portfolio listed a "cancel all" as a purchase of no shares and a return of −0.00%.
- On a phone on its side the first visit's popup was taller than the screen and did not scroll: its buttons could not be reached. On a tablet held upright the bar was wider than the screen and the account's button ran off it. On a narrow phone the menu now shows the screen the visitor is on.
- The database grew by 2.6 GB a day with the simulated traders on, for good. Their executions are now kept for six hours (`DSE_BOT_HISTORY_HOURS`) and prints for a week (`DSE_PRINT_DAYS`), let go of a little at a time; balances still add up. Of a person's account the newest 10,000 execution reports are kept (`DSE_ACCOUNT_HISTORY`), so that nobody's program can fill the disk either.
- A data service whose disk was full went on without a word: what it could not record was passed over, and lost for good once there was room again. It ends with the reason instead, as the engine does, and when it is started again asks the engines for everything it has not got.
- After a power cut the database could be without its last minutes: a guest's account and all it did since the last checkpoint. An account, a sign-in or a key is now on the disk before its owner is told of it, and the trades after it are asked of the engine again.
- An engine that was killed shortly after a snapshot could no longer give a data service that had been behind what it missed. It starts from the snapshot before the newest now, and has the last trading day's reports to give.
- `/health` said `ok` for a gateway or data service whose work stood still. It now says `degraded: no progress for <n> s` after 30 s.
- Working out the leaderboard took the square of the number of accounts: some seconds with 5,000 that had traded, over a minute with 20,000, every ten seconds, and nothing else was recorded or answered meanwhile. It goes through them once now, in 40 ms.
- Reading an account's open orders went through all it ever had, and letting go of an idle guest through every account; both use an index now. With more idle guests than one pass takes (200), the next pass follows in ten seconds instead of an hour.
- `rebuild` of the database after old executions had been let go of gave positions the wrong cost.
- A data service that stood still for longer than five seconds could be let go of by the engines and gateways for good: nothing was recorded any more and the simulated traders stopped, while it said it was ready. It notices that it is not answered and joins anew. `dse_data_rejoined_total` and `dse_data_held_messages` show it.
- After some hours the data service began to drop answers to the gateways, in bursts, and its memory grew by a hundred megabytes: each engine kept the reader open that it had asked for its first prices with, and never read it again. It closes it now. `dse_data_refused_answers` says when an answer had to be dropped.
- A gateway with more WebSocket clients than its processors can serve at the pace of the market fell further behind with every update. Books and candles now wait for the event loops and go out merged, as they stand.
- A service that was killed while it was reading and started again on the same host could be matched with its peers and hear nothing from them; a restarted data service then recorded no more trades. It was the shared memory of Fast DDS, which now carries a patch.
- The first change of a book that had been quiet since before a gateway started made the gateway wait for the book's next snapshot: its clients saw the change up to a snapshot interval late. The gateway now follows a quiet stream from the snapshot on.
- `DELETE /credentials/fix?id=` revoked an API token of the account, and either path the session the request came with: a path now revokes only what it lists.
- The WebSocket counted an address's connections by the connection's own address: behind a reverse proxy, every visitor's. It now takes the address a trusted proxy says (`DSE_TRUSTED_PROXIES`), as the HTTP API does.
- The WebSocket's `error` for a message it could not read quoted a piece of the message, which need not be text; a message that is not UTF-8, or that names something with a control character, is now refused in fixed words. Found by fuzzing, with a read past the end of a message cut short and an overflow on a time far in the future.

### Added

- Guides to the market rules ([docs/market-rules.md](docs/market-rules.md)) and to trading over FIX ([docs/fix-api.md](docs/fix-api.md)).
- A gateway names an engine or data service that speaks another version of the internal protocol, in its log and in `/health` (`degraded`).
- The terminal's look is Graphite: near-black and neutral, with one amber. A mark for every company of the seed, a quick tour of the trade screen, a countdown while a market is closed; a phone opens on the chart, and the side pages stand in the middle of the screen.
- The markets page shows the biggest movers, a line of the last hours for each symbol, and when each market's next phase begins. How it works draws the exchange as it runs and follows an order through it, and says how long each engine takes to answer (`ack_p50_us` and `ack_p99_us` in `GET /api/v1/topology`).
- `deploy/compose.topology.yml`: three gateways, three engines with a market each and one data service on one host, to look at.
- The simulator (spec 10): `DSE_SIM`, `DSE_SIM_SEED`, `DSE_SIM_RATE`. Market makers, noise traders and momentum traders as bot accounts (`CREATE_BOT`), in the gateway that runs them; on in the all-in-one and in `deploy/compose.yml`. `Instrument` carries the seed's `volatility`.
- The rest of the terminal: the portfolio (equity, gains, positions, every execution with a CSV, the reset, the default for meeting one's own orders), the leaderboard, how it works (what is running, the path of an order), the rules; sign-in with GitHub and the choice of what becomes of a guest; an account menu.
- `order.new` over the WebSocket takes `all_or_none`; `GET /candles` takes `interval=86400`, a candle a trading day.
- The trade screen in full: stop and stop-limit orders, every time in force with the reason one is not to be had now, all-or-none, a search of symbols, the session's clock, what a pause, a halt or an auction means now, changing an order in place with what it does to its place in the queue, cancelling many, the history of orders, candles from a second to a day.
- The web terminal's first screens, in the gateway's image at port 8080: a guest account in one press, the trade screen (book, tape, chart, a ticket for limit and market orders, open orders, fills, positions) at a desk and on a phone, and the markets.
- `DSE_WS_CONNECTIONS_PER_ADDRESS`, and a measurement of the gateway with 10,000 WebSocket clients on a book (`tests/bench/ws_fanout.sh`, three new budgets).
- The data service lets go of guest accounts not used for 30 days (`DSE_GUEST_IDLE_DAYS`), of prints and candles older than `DSE_RETENTION_DAYS`, and of web sessions not used for 90 days; a session's cookie is renewed whenever it is used.
- `GET /api/v1/topology`: the engines, gateways and data services that are running, with their health and message rates. Gateways and data services say how they are on a new topic, `dse.node.v1`.
- The WebSocket's `candles:SYM:INTERVAL` channel, and book updates batched into one message for each turn of the gateway.
- `PATCH /api/v1/account/settings`: the account's own self-trade prevention, for orders that name none. `GET /api/v1/account` says it, and a GitHub account's picture.
- A reset cancels the account's open orders before it takes its cash and shares back.
- What a position cost: `average_cost` in the WebSocket's `account` and in `GET /api/v1/account`, kept by the data service with every trade.
- Cloudflare Turnstile on guest accounts (`DSE_TURNSTILE_SECRET`, `DSE_TURNSTILE_SITE_KEY`), and `GET /api/v1/config`, which tells a terminal whether there is GitHub sign-in and which Turnstile widget to show.
- Sign-in with GitHub (`DSE_GITHUB_CLIENT_ID`, `DSE_GITHUB_CLIENT_SECRET`): `GET /api/v1/auth/github`, its callback, and `POST /api/v1/auth/merge` for a guest account that meets a GitHub account that was there already.
- FIX credentials and API tokens over HTTP: `GET`, `POST` and `DELETE` of `/api/v1/credentials/fix` and `/api/v1/credentials/tokens`, and `POST /api/v1/account/reset`.
- History over HTTP: `GET /api/v1/candles`, `/trades`, `/leaderboard`, `/orders` and `/executions` ([docs/http-api.md](docs/http-api.md)); the API's requests are limited to 20 a second for an address.
- Trading over the WebSocket: a connection that shows a session cookie or an API token is a session of its account; `order.new`, `order.cancel`, `order.replace` and `order.mass_cancel`, every execution report as `exec`, the `account` channel, and `kick` when the account is taken elsewhere.
- The WebSocket at `/api/v1/ws` with the public market data: `book`, `trades`, `stats` and `market` channels ([docs/websocket-api.md](docs/websocket-api.md)).
- Guest accounts over the web API: `POST /api/v1/auth/guest`, `GET /api/v1/account`, `POST /api/v1/auth/logout`, with a signed session cookie (`DSE_SESSION_SECRET`, `DSE_ALLOWED_ORIGINS`, `DSE_TRUSTED_PROXIES`, `DSE_GUESTS_PER_HOUR`).
- `GET /api/v1/markets` and `GET /api/v1/instruments`: what the exchange lists, with phases and price bands ([docs/http-api.md](docs/http-api.md)).
- The WebSocket API's messages as a contract: [docs/websocket-api.md](docs/websocket-api.md), a JSON Schema and TypeScript types in `web/packages/api`, all generated from the gateway's own structs.
- The gateway's HTTP listener (`DSE_HTTP_ADDR`, `DSE_HTTP_THREADS`, `DSE_WEB_DIR`): `GET /api/v1/status`, and the web terminal's files with their security headers when they are installed.
- Images of the three components (`fix-gateway/Dockerfile`, `matching-engine/Dockerfile`, `data-service/Dockerfile`), the gateway's being the whole exchange in one container by default (`DSE_MODE`), `deploy/compose.yml`, and [docs/deploy-docker.md](docs/deploy-docker.md).
- The gateway drains when it is told to stop: FIX clients are logged out with `gateway restarting`, their accounts' leases released, and it is gone within ten seconds.
- The three services (`dse-matching-engine`, `dse-data-service`, `dse-fix-gateway`) as processes that read their configuration from the environment and an optional TOML file, serve `/health` and `/metrics`, answer a `healthcheck` subcommand and stop cleanly on `SIGTERM`.
- A pinned toolchain image, CMake presets, the vcpkg manifest, and CI that runs every suite inside the image.
- The web workspace skeleton under `web/`.
- The message contracts between the services (`idl/`, version 1 of every topic) and the messaging layer on Fast DDS: Discovery Server instead of multicast, a discovery server whose address changes is found again, shared memory within a host and UDP or TCP between hosts.
- Configuration: `DSE_DDS_INTERFACES`, `DSE_DDS_MAX_MESSAGE`, `DSE_DDS_TRANSPORT`.
- The matching core (not yet connected to the services): price-time priority, limit, market, stop and stop-limit orders, day, GTC, GTD, IOC and FOK, all-or-none, cancel/replace priority rules, four self-trade prevention modes, mass cancel, with benchmarks held to `budgets.toml`.
- The engine's journal: every input is stamped, written with a checksum and made durable in a group commit before it is matched; snapshots; recovery that replays to the identical state and cuts off a batch torn by a crash.
- The trading day in the matching core: closed, pre-open, continuous trading and closing call on a compressed or a real (US Eastern) schedule, opening and closing crosses with indicative prices, at-the-open and at-the-close orders, and the expiry of day, good-till-date and good-till-cancel orders.
- Price bands in the matching core (Limit Up–Limit Down for one venue): a reference price that follows the trades, bands by price and tier that are wider at the start and end of continuous trading, re-pricing of limits beyond a band, market-order sweeps that stop at it, limit state, pauses that reopen with a cross, and the operator's commands (halt and resume a symbol or the market, a symbol's band percentage, cancel an account's orders, end the trading day).
- Book snapshots: the engine's publisher follows each book as its market data describes it and publishes every symbol's book, statistics, phase and halt once in every snapshot interval, and at once for a consumer whose missed updates are no longer kept.
- The data service's storage: SQLite in WAL mode behind one writer thread with batched commits, schema migrations built into the binary (with a rule for when an older binary may run on a newer database), and the seed of 24 invented companies in three markets.
- `dse-data-service` opens its database, seeds it when empty, runs the embedded discovery server, publishes the markets and instruments as reference data and answers an engine's request for the prices it starts from. `DSE_SEED`, `DSE_SEED_DIR` and `DSE_SHARD` configure it.
- The data service records every market's execution reports, prints and last prices, and keeps balances and positions from the trades, each report exactly once across crashes and restarts. `dse-data-service rebuild` checks them against the executions.
- Execution reports carry `report_seq`, their number among all of a market's reports, and a consumer can ask the engine for a range of all gateways' reports by it. Execution reports and retransmission replies are keep-last.
- The engine's publisher: every output numbered per market and per stream, written to DDS, and kept so that a consumer that missed a range gets it again.
- `dse-matching-engine` runs the matching core: it starts from the data service's reference data and last prices, takes order requests, journals, matches and publishes, writes snapshots while it runs and recovers from them and the journal at start, and refuses to start for a market that another engine owns. `DSE_MARKETS`, `DSE_ENGINE_THREADS`, `DSE_IDLE`, `DSE_CPU_AFFINITY`, `DSE_JOURNAL_SYNC`, `DSE_JOURNAL_SEGMENT_RECORDS`, `DSE_MAX_ORDERS`, `DSE_RETRANSMIT_WINDOW`, `DSE_SNAPSHOT_RECORDS` and `DSE_SNAPSHOT_INTERVAL` configure it.
- Accounts in the data service: guest accounts with $100,000 of play money and a generated name, GitHub sign-in that turns a guest into the user's account, reset to the starting balance, and merging a guest into a GitHub account (keep either, or both), each told to the gateways as an account event.
- Leases in the data service (an account is active on one gateway at a time, handed over within 15 s of being asked for) and credentials (FIX credentials kept as argon2id hashes, API tokens as SHA-256; made, checked, listed, revoked).
- Candles (1 s, 1 m, 5 m, 1 h) and day statistics built in the data service as trades are recorded, and history over RPC: candles, trading days, prints, an account's executions and the status of its orders, in pages.
- The leaderboard in the data service: human accounts that have traded, by return over the current trading day and since they were made, worked out every 10 s.
- The gateway's pre-trade risk and rate limits as a library: cash and shares set aside for every open order, limits per order and per account, and a token bucket per session.
- The gateway's session API: an account's lease and loading, orders checked and sent to the engine, reports applied and passed back, cancel on disconnect, and an answer for a request the engine never answered.
- FIX 4.4 messages in the gateway's core (not yet connected to the binary): the dictionary of what the exchange takes (`fix-gateway/spec/FIX44.xml`), new orders, cancels, replacements and mass cancels read into the exchange's requests, and execution reports, cancel rejects and mass cancel reports written from its reports. FIX sessions on QuickFIX: logon with a credential checked by the data service, heartbeats, resending, logout, limits on message size and logon attempts.
- The gateway keeps every symbol's book from the engines' snapshots and market data, asking again for what it misses; it follows its execution reports the same way.
- `DSE_GATEWAY_MAX_ORDERS` (default 65,536): the gateway's room for open orders, which was a million and cost a gigabyte of memory at start.
- `dse-loadgen` measures order-to-acknowledgement times through a running exchange. An engine no longer spends a hundred microseconds on every gateway for every execution report it writes, and an idle gateway sleeps until a client or the exchange has something for it.
- FIX over TLS by the gateway itself (`DSE_FIX_TLS_CERT`, `DSE_FIX_TLS_KEY`), for those without a reverse proxy to do it.
- Order mass status over FIX (`AF`); orders of an earlier session are told and can be cancelled by the exchange's order id.
- An account's open orders follow it to the gateway that takes it: after a gateway restarts, or another takes the account, fills of those orders are told there (`TAKE_ORDERS` in the orders contract, `ORDERS_TAKEN` among the execution types).
- Market data over FIX (`V`: snapshots and subscriptions to a depth of 50, incremental or full refresh, trades and the day's statistics) and the security list (`x`).
- `dse-fix-gateway` takes FIX 4.4 clients: `DSE_FIX_ADDR` (default `0.0.0.0:9878`), `D
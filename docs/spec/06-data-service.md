# 06 — Data service

The system of record. The original kept an in-memory SQLite database and wrote it out on shutdown, which lost everything on a crash; the new service writes through to an on-disk database.

## Storage

- **SQLite** in WAL mode at `DSE_DATA_DIR/dse.db`, `synchronous=NORMAL`, one writer thread, a small pool of reader connections. Execution reports, trades and candles are written in batched transactions (at most every 50 ms or 10,000 rows); account changes that a user sees (reset, merge, credentials) commit immediately.
- Schema migrations in `data-service/migrations/NNNN_name.sql`, applied in order at start inside a transaction, recorded in `schema_version`. A newer database than the binary knows refuses to start (rollback safety: migrations are additive so N-1 can run on an N database, tested).
- The repository commits no database. `deploy/seed/` holds the seed as SQL/TOML text (markets, schedules, instruments with tick tables, tiers, sector, display names, starting reference prices); the service loads it into an empty database, or on `DSE_SEED=reset` (previews).
- Hot data the gateways read often (instruments, last prices, account snapshots) is cached in memory with explicit invalidation; the original's LRU credential cache is replaced by argon2id verification results cached for 60 s per (credential, hash) pair.

How the storage library (`dse_data`, `data-service/include/dse/data/`) does it:

- **Connections** (`database.hpp`). The writer's connection sets WAL and `synchronous=NORMAL`: a commit survives the process being killed, and the file is never left inconsistent. Readers open the file read-only and see what was committed when each of their statements began; they are not blocked by a write in progress. Errors are values (`std::expected`), never exceptions.
- **Migrations** (`migrations.hpp`). The files are built into the binary in the order of their numbers, which start at 1 and have no gaps (the build fails otherwise). At start the ones the database does not have are applied in one transaction, so a failing migration leaves the database as it was, and each is recorded in `schema_version` with the time. A migration is taken to be additive: a database that has it still runs with the binary of the schema before it. One that is not says so in a first line `-- runs-with: N`, the oldest schema whose binary can still use the database. A binary that finds a database ahead of it starts, changing nothing, if every migration beyond its own allows its schema, and otherwise refuses with the schema the database needs. That is what makes a rollback of the service safe, and what stops an unsafe one.
- **The seed** (`seed.hpp`) is every `*.toml` file of the seed directory, in name order, read as one: `[[market]]` tables (id, name, and optionally the schedule kind, the phases' lengths in seconds, `max_gtc_days`, holidays as `yyyymmdd`; the defaults are the compressed four-hour day of spec 05) and `[[instrument]]` tables (symbol, market, name, sector, reference price, and optionally tier, round lot, the simulator's yearly volatility in hundredths of a percent, and a tick table). Prices are dollars as text (`"48.20"`), so that none is rounded on the way in. An unknown key, a value of the wrong type or out of range, a reference price off its tick table, a repeated market or symbol, or an instrument of a market that is not there is an error; all of them are reported at once, each with the file and the market or instrument it is about. The seed is loaded in one transaction into a database that has no markets; a database that has reference data keeps it.
- **The store** (`store.hpp`). One thread owns the writer's connection. A queued write is committed with the others of its batch, in the order queued, when the batch has waited 50 ms or holds 10,000 rows. A write someone waits for (`write_now`) is a transaction of its own, committed, with everything queued before it, when the call returns. A write that fails is a mistake in the service, not in its input: its batch is rolled back and written again one write to a transaction, so that only the failing write is lost, and it is counted. Reads borrow one of a few read-only connections for their duration.

## Start

`dse-data-service` starts in this order, with `/health` saying `starting: database` and then `starting: messaging` on the way, and exits with status 1 and the reason on standard error if a step fails:

1. It creates `DSE_DATA_DIR` if need be and opens `dse.db` there, bringing its schema up to date. With `DSE_SEED=reset` it removes the database first, at every start: for previews, which must not keep state.
2. If the database has no markets it reads the seed from `DSE_SEED_DIR` (default `/usr/share/dse/seed`, where the image puts `deploy/seed/`) and loads it. A seed with mistakes, or none, is then a failure that lists every mistake. A database that has reference data does not look at the seed.
3. It starts the embedded discovery server if `DSE_DISCOVERY_SERVER` is not `off` (spec 02), then joins DDS.
4. It publishes every market and instrument on `dse.ref.v1` and starts answering requests in the partition of its shard, `s<DSE_SHARD>` (default 0). Then it is ready.

On `SIGTERM` it stops answering, leaves DDS, commits what is queued and closes the database.

## Data held

| Table | Contents |
|---|---|
| `markets`, `holidays`, `instruments`, `tick_rules` | Reference data; replaces the old `instruments.properties` JSON blob with typed columns. A market's schedule is columns of its row |
| `accounts` | id, kind (`guest`, `github`, `bot`), display name, GitHub id and login, created, last seen, settings (STP mode), starting balance; for a guest that was merged the account it was merged into, for one given up when it was closed; the count of its events |
| `adjustments` | Cash and shares given or taken other than by a trade (reset, merge, credit) |
| `account_requests` | The account changes asked for, by the asker's key, with what each gave |
| `account_events` | What gateways are told of an account, and whether it has been published |
| `balances`, `positions` | Cash and shares per account, updated from execution reports and adjustments; a guest that was merged has none of its own, and its trades count for the account it was merged into. `applied` holds, per market, the last `report_seq` and market-data `stream_seq` applied: what makes applying idempotent and where to go on from after a restart |
| `credentials` | FIX credentials (SenderCompID, argon2id hash, cancel on disconnect) and API tokens (SHA-256, first characters for display, scope), the owner's label, created and last used, revoked |
| `orders`, `executions` | Every order's latest state and every execution report, for order status, history and audit |
| `last_prices` | Per symbol, the last trade and the previous close from the market's statistics: what an engine starts from |
| `trades` | Every print, with conditions |
| `let_go_cash`, `let_go_shares` | What an account's executions that are no longer kept came to |
| `candles` | Open, high, low, close, volume and notional per symbol at 1 s, 1 m, 5 m and 1 h, built incrementally from the prints; 1 s candles are kept for 2 trading days |
| `leases` | Which gateway holds each active account, with expiry, and the gateway that has asked for it meanwhile |
| `equity_marks`, `leaderboard`, `leaderboard_run` | Each account's equity at the start of the trading day; the board as last worked out, by period and rank; when that was |
| `day_stats` | Per symbol per trading day: when the day starts, open, high, low, close, volume, notional (the VWAP is the notional over the volume) |

Retention: executions and orders of guest accounts idle for 30 days are deleted with the account, those of the simulated traders after 6 hours, prints after 7 days, candles after a year.

As built (`retention.hpp`, in the writer's turn): a pass over accounts a minute after the start and then every hour (`prune`), and every ten seconds a little of what comes in all day long (`trim`, at most 5,000 rows of a kind, a second later when there was more), so that recording never waits for a large deletion.

- **A guest is idle** when nothing of it is newer than `DSE_GUEST_IDLE_DAYS` (30): when it was last seen, when any of its credentials was made or last used (a web session is used whenever the gateway asks whose it is), its last execution. It is deleted with its executions, orders, adjustments, credentials, events, balance and positions. One that **still has an order open, or that a gateway holds, is left** until it has not: the order is the engine's to end, and a guest's day orders end with the day. A guest that was **merged into a GitHub account stays for good**: its trades are that account's. At most 200 are deleted in a pass.
- **A GitHub account is never deleted.** Of a person's account the newest 10,000 execution reports are kept (`DSE_ACCOUNT_HISTORY`), more than anyone trading by hand makes; an older one goes as a simulated trader's does (below), so that a program that sends orders day and night cannot fill the disk. A trim looks at 50 accounts, the next one at the next 50.
- **Sessions** (API tokens labelled `session`) not used for 90 days are revoked; the credential check refuses them from that moment, pass or no pass.
- **Simulated traders** (`DSE_BOT_HISTORY_HOURS`, 6): with the seed's 24 companies they make 150 executions a second, 2.6 GB a day, which nobody asks for again. Their executions go, and an order with its last report; an order that is open stays. What the executions came to is added up in `let_go_cash` and `let_go_shares`, which the consistency check and `rebuild` count with the rest.
- **Prints** (`DSE_PRINT_DAYS`, 7) are the other thing there is much of, 150 MB a day. The candles made of them stay.
- **Candles and day statistics** older than `DSE_RETENTION_DAYS` (365) are deleted, and candles of one second after two days. The days are days of 24 hours, not trading days: a compressed schedule has several trading days in one, and the point is how much is kept.
- **What it comes to** (measured on 2026-12-24 with the seed and the simulator): about 700 MB of bots' history, 1 GB of prints and 1 GB of candles after a year, and what people trade. A trim takes 11 ms with six hours of bots' history there, and the check at the start 5 s.
- What is left always passes the ledger's consistency check (tested).

## Services

All over `dse.rpc.v1` (spec 03), idempotent by correlation id:

- **Reference data:** published on `dse.ref.v1` (transient-local) and re-published on change. One record per market (with its schedule and holidays) and per instrument, keyed, so a participant that joins later gets the latest of each; a record's `revision` counts its changes. An instrument without a tick table of its own is published with the exchange's, so that no consumer has to know it.
- **Engine seeding:** last prices and previous closes for a market's symbols, when an engine starts without a journal. `LAST_PRICES` answers a market's symbols in symbol order, 64 to a page, the next page asked for with the last symbol of the one before; a symbol that has not traded has its reference price as previous close and no last price (0). A market the service does not have is `RPC_NOT_FOUND`.
- **Accounts:** load an account with balances and positions (gateway at logon); create guests, sign in with GitHub, reset and merge (and publish `AccountEvent`). See "Accounts" below.
- **Credentials:** verify FIX logons and API tokens; create, list, revoke.
- **Leases:** acquire, renew (every 5 s, expiry 15 s), release. Acquiring an account held by another gateway sends that gateway a `kick` and grants the lease when it releases or expires.
- **History:** candles, trades, day stats, order and execution history, paged.
- **Order status:** FIX `OrderMassStatusRequest` answers from `orders`.
- **Leaderboard:** computed every 10 s from balances, positions and last prices; humans only. See "Leaderboard" below.

Every reply carries the request's requester and correlation ids and a body of the kind that was asked, whatever its status: `RPC_VERSION_MISMATCH` for a request in another protocol version, `RPC_NOT_FOUND`, `RPC_INVALID` for a request the service cannot make sense of, `RPC_BUSY` when the database could not be read. Requests that only read are idempotent as they are; those that change something say below how a repeat is recognized.

Balances and positions are derived state: `dse-data-service rebuild` recomputes them from executions and must match (tested).

**What a position cost.** Each position has a `cost` beside its quantity: what was paid for the shares still held, in price units. Shares that come add their price each; shares that go take with them the same part of the cost as they are of the shares, rounded toward nothing, whatever they are sold at; a position that comes to nothing, or below it, costs nothing, and shares that bring it back above cost their price for as many as it is then above. So the average cost of a share (cost over quantity, which is what the API shows) changes when shares are bought and not when they are sold. Shares given other than by a trade (a credit) cost nothing; a merge brings the guest's cost with its shares; a reset leaves none. The rule is one function, `dse::cost_after` in `common/`, which the gateway uses too: an account's gateway works the same cost out from the same reports and says it at once, without asking. The cost is kept with the quantity, in the trade's own transaction. `rebuild`, and a database from before positions had a cost, work it out again from the executions and adjustments in the order they happened; the consistency check compares quantities and not costs, because for an account that was merged the order of two accounts' trades in time need not be the order they were applied in.

## Accounts

`accounts.hpp`. A gateway loads an account with `ACCOUNT_LOAD` and changes one with `ACCOUNT_CHANGE`.

- **Load.** Who the account is, its cash, and its positions by symbol, 64 to a page, the next page asked for with the last symbol of the one before. An account that was merged or closed is `RPC_NOT_FOUND`. (Its open orders are an order status request.)
- **A change has a key**, a random 64-bit number its asker chooses, never 0. The change and its key are one transaction, committed before the answer; the same key again is answered with what the change gave the first time and nothing is done twice. That holds for a change that was refused as for one that was made: a request can arrive a second time long after the first (spec 03), and must not do then what it could not do before. A key used for one action and then for another, or for an account change and then for a credential, is `RPC_INVALID`.
- **A guest** (`CREATE_GUEST`) gets the next account id from 1,000,000 (the ids below are for bots and seeds), $100,000 as starting balance and as cash, and a generated name, `swift-otter-4821`, from its key. The limit on how many guests one address may make is the gateway's (spec 13): the data service does not see addresses.
- **Signing in with GitHub** (`SIGN_IN_GITHUB`, with the user's GitHub id and login). If that user has an account, it is the answer, with `existed` set, under the login they have now; the guest the request names is left as it is, and the gateway offers the merge. If they have none and the request names a guest, the guest becomes their account: the same id, so its cash, positions, open orders and history are untouched. If it names none, a new account is made. A login is 1 to 39 letters, digits and hyphens.
- **Reset** (`RESET`). Cash goes back to the starting balance and the positions go; the executions stay. It is written as adjustments (the cash and the shares taken or given), so that balances and positions remain what starting balances, executions and adjustments add up to. The gateway cancels the account's open orders before it asks; a fill that arrives after the reset is applied like any other.
- **A bot** (`CREATE_BOT`, with `bot_name`: 1 to 32 lower-case letters, digits and hyphens): the simulator's account of that name (spec 10), kind `bot`, made the first time with a starting balance of $1,000,000,000,000 and a credit of 100,000,000 shares of every instrument at its reference price; asked for again, the same account (`existed`), credited then for an instrument listed since and for nothing else. Bots are on no leaderboard.
- **Merge** (`MERGE`, a guest into a GitHub account; anything else is `RPC_INVALID`). `KEEP_GITHUB`: the guest is closed; what it had stays in the books under its id and is nobody's. `KEEP_BOTH`: the guest is merged into the GitHub account, which then has the cash and positions of both, and both starting balances count for it (a later reset is to their sum; a return is measured against it, so merging guests does not buy a better one). `KEEP_GUEST`: the GitHub account is emptied first, by adjustments, and then takes what the guest has. A merged guest's executions keep its id; whatever its open orders still trade moves the GitHub account's cash and shares, and its history is read with the account's.
- **Settings** (`SET_SELF_TRADE_PREVENTION`): one of the four modes of spec 05 (`ACCOUNT_DEFAULT` and anything else is `RPC_INVALID`), kept with the account and told as `ACCOUNT_CHANGED`, on which the account's gateway loads it again. An account's page says its setting and, for a GitHub account, the user's id at GitHub.
- **Events.** A reset is told as `ACCOUNT_RESET`; a merge as `ACCOUNT_MERGED` for the guest (with the GitHub account as the other) and, unless the guest was only closed, `ACCOUNT_CHANGED` for the GitHub account, whose gateway loads it again. An event is numbered per account (`event_seq`), written in the transaction of its change, published after the commit and then marked; one a crash kept back is published at the next start, so an event may come twice and a consumer drops what it has seen by its number.

## Leases

`leases.hpp`. An account's orders are taken by one gateway at a time: the one that holds its lease. A lease lasts 15 s from when it is given or renewed; a gateway renews every 5 s and takes the account's orders only while the last answer it has says the account is its own and that time has not passed. Times are Unix nanoseconds of the data service's clock; a gateway allows for the difference between the clocks (spec 07).

- **Acquire or renew** an account that nobody holds, or whose lease has run out: it is the asker's, for 15 s. An account that does not exist, or was merged or closed, is `RPC_NOT_FOUND`.
- **The holder renews** and its lease is extended, unless another gateway has asked for the account: then the renewal is refused and the lease ends when it was going to. So an account changes hands 15 s after it is asked for at the latest, whether or not the holder hears of it.
- **Acquire an account another gateway holds**: refused, with who holds it and until when. The first such request from a gateway tells the holder to let go: `AccountEvent` `LEASE_KICK` with the holder's `gateway_id`. The asker asks again until it is given the account.
- **Release**, by the holder: the account is nobody's at once. From anyone else it changes nothing.
- A lease is a row written before its answer, so a data service that restarts knows who held what.

A lease request is a request at a moment, without a key: one that arrives a second time later is a new request, which can give its sender a lease it does not know it holds, for the 15 s of a lease at most, and never gives an account to two gateways. Requests from one gateway arrive in the order it sent them and so do the answers; a gateway that releases an account stops taking its orders when it sends the release and takes no notice of answers to what it asked before.

## Credentials

`credentials.hpp`. A FIX credential is a SenderCompID and a password; an API token is one string beginning `dse_`. Both are made by the gateway, which shows the secret to its owner once and sends it here with `CREDENTIAL_CHANGE`; neither is kept.

- **A FIX password** is kept as its argon2id hash (libsodium's `crypto_pwhash_str`, two passes over 19 MiB, the least OWASP's password storage guidance gives for argon2id; the passwords are long and random, and the hash is against someone who has the database). It is 16 to 128 printable characters without spaces. The SenderCompID is made here from the request's key: `DSE-` and ten letters and digits. A FIX credential trades, and may ask for its orders to be cancelled when its session ends.
- **A token** is kept as its SHA-256 and found by it; its first 12 characters are kept to show which one it is. It is 40 to 128 characters and its scope is `read` or `trade`.
- **Made with a key**, like an account change: the same key again gives the same credential, as it is by then (it may have been revoked); a creation that was refused is refused again. An account has at most 20 credentials that are not revoked; a 21st is `RPC_INVALID`.
- **Checked** with `CREDENTIAL_CHECK`: the answer says whether what was presented is valid, and if so the account, the credential, its scope and whether to cancel on disconnect. A wrong password is an answer (`valid` false), not an error. A password that was verified is remembered by its SHA-256 for 60 s, in memory, so that a client reconnecting in a loop does not cost 19 MiB and some tens of milliseconds each time; whether the credential is revoked is looked up every time. A credential of an account that was merged or closed is not valid.
- **Listed** oldest first, 64 to a page, with when each was made and last used (recorded with the next batch of writes) and whether it is revoked. **Revoked** credentials stay listed and are good for nothing from the moment the revocation is answered.

Limits on wrong attempts per address are the gateway's (spec 13).

## History

`history.hpp`, read on the reader connections. `HISTORY` and `ORDER_STATUS` answer 64 rows to a page.

- **Candles** are built as each print is recorded, in the print's transaction, and a print already recorded is not counted again. Intervals of 1, 60, 300 and 3,600 seconds, counted from the Unix epoch: a candle is the open (the first print), high, low, close (the last), volume and notional of the prints in [start, start + interval). An interval without prints has no candle. Any other interval asked for is `RPC_INVALID`.
- **Day statistics** are the same for a symbol's prints of one trading day, asked for as `DAY_STATS`. The trading day of a print is the one its market's schedule puts its time in, by the same reckoning as the engine's (`dse/common/schedule.hpp`, shared by the two): the number of the cycle under a compressed schedule, the Eastern date under a real one. A day's `start_time` is the start of its cycle, or 00:00 UTC of its date.
- **Prints** (`TRADES`) of a symbol.
- **Executions** of an account, with those of the guests merged into it, of one symbol or of all.
- **Order of rows and pages.** All four are newest first, within [`from_time`, `to_time`), where a `to_time` of 0 is no upper bound. Candles and days are in the order of their start, prints of their trade id, and executions of their time, with the later market and `report_seq` first among those of one moment. A page that has more after it gives a `next_cursor` to ask the next with: the start of its last candle, the id of its last print, or its last report's market (in the high 16 bits) and `report_seq`; rows recorded meanwhile do not shift the pages.
- **Order status** is the latest state of an account's orders (and of its merged guests'), each as the last execution report that changed it, by order id from the lowest; of its open orders only, or of all. The cursor is the last order id of the page before.

## Leaderboard

`leaderboard.hpp`. Worked out when the service starts and every 10 s after, with the next batch of writes, and read as it was last worked out (`LEADERBOARD`: the first 64 of a period, the asker's own place, how many accounts are on the board, and when it was worked out). Leases and orders' records wait for it, so it goes through the accounts, positions and executions once: 20,000 accounts take it some 40 ms.

- **Who is on it**: guest and GitHub accounts that someone can use (not merged, not closed) and that have traded at least once, be it in executions no longer kept. Bots are not.
- **Equity** is cash and positions, each at its symbol's last price: the last trade of today, the previous close until there is one, the reference price until the symbol has ever traded.
- **Since the account was made** (`PERIOD_ALL`): equity against the starting balance, with those of the guests merged into the account, in hundredths of a percent, rounded towards zero.
- **Over the day** (`PERIOD_DAY`): equity against the account's mark, which is its equity at the first working-out of the trading day at which it was on the board; an account that starts trading during the day is marked then. The trading day is that of the market with the lowest id, by its schedule. A reset or a merge removes the account's mark, so that its day starts over from what it then has.
- **Order**: best return first; of equal returns, the older account.

## Recording the engines' output

- **What is kept** (`ledger.hpp`). Every execution report as published. An order's row is brought up to date by each report about it (accepted, trade, cancelled, replaced, expired, restated); a rejected new order has no order, and the answers to cancels and mass cancels change none. A trade moves cash (price × quantity) and shares between nothing and the account: a buy pays and receives, a sale the reverse, a broken trade undoes its trade; a position that comes to 0 has no row. An account nobody created (a test's) counts from nothing. Prints are kept once by trade id; a symbol's last price and previous close follow its statistics, a statistics message without a trade (the end of a day) leaving the last price as it is.
- **Exactly once.** A market's reports are applied in the order of `report_seq`, and one at or before the last applied is dropped; the report, its effects and the new position in the stream are one transaction. So whatever is delivered or asked for twice changes nothing, and a crash loses at most what was not yet committed, which is asked for again.
- **Following the streams** (`recorder.hpp`). For each market the service reads the execution reports and the market data. A message ahead of a missing one is kept aside (up to 100,000) while the engine is asked for the missing range (spec 03); a request unanswered for 2 s is made again; an answer that brought something is followed by the next request at once, since an answer is at most 4,096 messages. When it starts, and then every 5 s, each stream asks for whatever follows what it has: that is how it catches up after being down, and how the end of a stream that was lost with nothing after it is found.
- **What the engine no longer keeps is lost**, and said so: the count of lost execution reports is logged as an error and `/health` is `degraded: <n> execution reports lost` from then on. Lost market data costs prints in the history, and is counted.
- **`rebuild`** (the service stopped): compares balances and positions with what the accounts' starting balances, the executions and the adjustments give (those of a merged guest for the account it was merged into), says whether they match, and makes them again if they do not. Exit status 1 when the database cannot be used.

## Acceptance criteria

- [x] Crash at random points under load (kill -9 in a loop): no acknowledged execution is lost or applied twice; balances equal a rebuild from executions. `DataServiceRecovery.KilledAgainAndAgainUnderLoadItKeepsEveryExecutionExactlyOnce` (the engine's real publisher at 1,000 trades a second, six kills, 40,000 reports), `DataServiceRecovery.RebuildMakesDamagedBalancesAndPositionsAgain`, `Recorder.*` (7), `Ledger.*` (9).
- [x] Migration tests: empty → latest; each N-1 → N; N-1 binary on an N database. `Migrations.AnEmptyDatabaseGetsEveryMigrationInOrderAndRecordsThem`, `Migrations.EachVersionIsBroughtToTheNextAndADatabaseUpToDateIsLeftAlone`, `Migrations.AnOlderBinaryRunsOnANewerDatabaseOnlyIfWhatWasAddedAllowsIt`, `Migrations.AFailingMigrationLeavesTheDatabaseAsItWas`, `Migrations.TheBuiltInOnesApplyToAnEmptyDatabase`, `Store.ADatabaseFromANewerServiceThatNeedsItIsRefused`.
- [x] Every RPC is idempotent under duplicate delivery (property test). `RpcProperty.ARequestDeliveredAgainChangesNothingAndAChangeIsAnsweredAsBefore`: three runs of 800 random requests of every kind to two data services, one of which gets earlier requests again at random (half of them changes that were refused); a change is answered as it was the first time, and at the end the two hold the same accounts, balances, adjustments, events, credentials and leases. Requests that only read change nothing; a lease request is delivered twice at its own moment (above).
- [x] Lease handover between two gateways never lets both accept orders for the account (fake clock, randomized timings). `Lease.HoweverTheMessagesAreDelayedOnlyOneGatewayAcceptsOrders`: three gateways acquiring, renewing and releasing at random over 60,000 steps, requests and answers late by up to 8 s; it fails (391 moments of two holders) when a lease is taken to end 2 s early. `Lease.*` (7).
- [x] What is let go of is what is old enough and nobody's, a little at a time, and balances add up after it, made again from what is left too. `Retention.*` (7).
- [x] Candle building is exact against a reference built from the trade list for random trade streams. `Candles.RandomTradeStreamsGiveExactlyTheCandlesOfTheTradeList` (three streams of 4,000 trades in bursts and gaps, one print in ten delivered twice; every interval's candles and the day statistics equal the reference), `Candles.APrintOpensItsCandlesAndTheNextAddsToThem`, `Candles.ADaysStatisticsAreOfTheTradingDayItsMarketsScheduleGives`.
- [x] Sustains the end-to-end rate of spec 11 without growing its input queue. `data.behind` in `budgets.toml` (`tests/bench/e2e_latency.sh`): when ten seconds of 10,000 orders a second through the real engine end, each two execution reports, the data service has every one of them recorded (measured: 0 behind, all there 8 ms after the last order's acknowledgement; the budget allows a tenth of a second's worth). The store by itself records 55,000 to 116,000 messages a second (`data.record.throughput`). An earlier measurement, in which it fell behind at 10,000 trades a second, was taken while Fast DDS's filter held the engine's publisher back (spec 03) and every write to a reader that was behind cost several times more. The engine benchmark's millions a second are beyond any database and are not what is asked.

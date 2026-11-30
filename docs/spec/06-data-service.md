# 06 — Data service

The system of record. The original kept an in-memory SQLite database and wrote it out on shutdown, which lost everything on a crash; the new service writes through to an on-disk database.

## Storage

- **SQLite** in WAL mode at `DSE_DATA_DIR/dse.db`, `synchronous=NORMAL`, one writer thread, a small pool of reader connections. Execution reports, trades and candles are written in batched transactions (at most every 50 ms or 10,000 rows); account changes that a user sees (reset, merge, credentials) commit immediately.
- Schema migrations in `data-service/migrations/NNNN_name.sql`, applied in order at start inside a transaction, recorded in `schema_version`. A newer database than the binary knows refuses to start (rollback safety: migrations are additive so N-1 can run on an N database, tested).
- The repository commits no database. `deploy/seed/` holds the seed as SQL/TOML text (markets, schedules, instruments with tick tables, tiers, sector, display names, starting reference prices); the service loads it into an empty database, or on `DSE_SEED=reset` (previews).
- Hot data the gateways read often (instruments, last prices, account snapshots) is cached in memory with explicit invalidation; the original's LRU credential cache is replaced by argon2id verification results cached for 60 s per (credential, hash) pair.

## Data held

| Table | Contents |
|---|---|
| `markets`, `schedules`, `instruments` | Reference data; replaces the old `instruments.properties` JSON blob with typed columns |
| `accounts` | id, kind (`guest`, `github`, `bot`), display name, GitHub id and login, created, last seen, settings (STP mode), starting balance |
| `balances`, `positions` | Cash and shares per account, updated from execution reports, with the last applied `market_seq` per market for idempotency |
| `credentials` | FIX credentials (SenderCompID, argon2id hash) and API tokens (hash, prefix for display, scopes), created and last used, revoked |
| `orders`, `executions` | Every order's latest state and every execution report, for order status, history and audit |
| `trades` | Every print, with conditions |
| `candles` | OHLCV per symbol at 1 s, 1 m, 5 m, 1 h, 1 day, built incrementally from trades; 1 s candles are kept for 2 trading days |
| `leases` | Which gateway holds each active account, with expiry |
| `day_stats` | Per symbol per trading day: open, high, low, close, volume, VWAP |

Retention: executions and orders of guest accounts idle for 30 days are deleted with the account; trades and candles are kept (bounded by `DSE_RETENTION_DAYS`, default 365 trading days).

## Services

All over `dse.rpc.v1` (spec 03), idempotent by correlation id:

- **Reference data:** published on `dse.ref.v1` (transient-local) and re-published on change.
- **Engine seeding:** last prices and previous closes for a market's symbols, when an engine starts without a journal.
- **Accounts:** load an account with balances, positions and open orders (gateway at logon); apply reset and merge (and publish `AccountEvent`); create guests (rate-limited per source address, spec 13).
- **Credentials:** verify FIX logons and API tokens; create, list, revoke.
- **Leases:** acquire, renew (every 5 s, expiry 15 s), release. Acquiring an account held by another gateway sends that gateway a `kick` and grants the lease when it releases or expires.
- **History:** candles, trades, day stats, order and execution history, paged.
- **Order status:** FIX `OrderMassStatusRequest` answers from `orders`.
- **Leaderboard:** computed every 10 s from balances, positions and last prices; humans only.

Balances and positions are derived state: `dse-data-service rebuild` recomputes them from executions and must match (tested).

## Acceptance criteria

- [ ] Crash at random points under load (kill -9 in a loop): no acknowledged execution is lost or applied twice; balances equal a rebuild from executions.
- [ ] Migration tests: empty → latest; each N-1 → N; N-1 binary on an N database.
- [ ] Every RPC is idempotent under duplicate delivery (property test).
- [ ] Lease handover between two gateways never lets both accept orders for the account (fake clock, randomized timings).
- [ ] Candle building is exact against a reference built from the trade list for random trade streams.
- [ ] Sustains the engine benchmark's output rate (spec 11) without growing its input queue.

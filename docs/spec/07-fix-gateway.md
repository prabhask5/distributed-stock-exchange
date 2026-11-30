# 07 — FIX gateway

The gateway is the only component reachable from outside. This section covers its FIX side, its order handling and risk; spec 08 covers HTTP and WebSocket, spec 10 the simulator it hosts.

## Internal session API

Every client kind (FIX session, WebSocket connection, bot) is a *session* bound to one account, and goes through one C++ interface: `submit(OrderRequest)`, `cancel`, `replace`, `mass_cancel`, `subscribe(market data)`, `status`. Risk, leases, rate limits and translation live behind it, so the three front ends cannot behave differently. Tests drive this interface directly.

## FIX 4.4

- **QuickFIX** (C++) handles the session layer: logon, heartbeats and test requests, sequence numbers, resend and gap fill, sequence reset, logout. Message stores are in memory with `ResetOnLogon=Y` (sessions are not resumable across gateway restarts, which the docs state), and logs go to the gateway's structured log, not files.
- The data dictionary is `fix-gateway/spec/FIX44.xml`, trimmed to the supported messages and fields plus custom tag `7928` (self-trade prevention).
- **Acceptor:** plain TCP on `DSE_FIX_ADDR` (default `0.0.0.0:9878`). TLS is terminated by the reverse proxy in production (spec 12); the gateway can also terminate TLS itself (`DSE_FIX_TLS_CERT`, `DSE_FIX_TLS_KEY`) for self-hosters without one.
- **Dynamic sessions:** any `SenderCompID` may connect; the logon (`35=A`) must carry `553` (Username, the credential's SenderCompID) and `554` (Password). Credentials are checked with the data service; failure gets a `Logout` with the fixed text `invalid credentials`, rate-limited per address. `TargetCompID` must be the gateway's `DSE_FIX_COMP_ID` (default `DSE`).

Supported application messages:

| In | Out |
|---|---|
| `D` NewOrderSingle | `8` ExecutionReport (`150` = `0` new, `F` trade, `4` canceled, `5` replaced, `8` rejected, `C` expired, `D` restated for band re-pricing) |
| `F` OrderCancelRequest | `8` or `9` OrderCancelReject |
| `G` OrderCancelReplaceRequest | `8` or `9` |
| `q` OrderMassCancelRequest (`530` = 1 by symbol, 7 all) | `r` OrderMassCancelReport |
| `AF` OrderMassStatusRequest | `8` per order (`912` LastRptRequested on the last) |
| `x` SecurityListRequest | `y` SecurityList |
| `V` MarketDataRequest (snapshot and snapshot+updates; `264` depth; entry types bid, offer, trade, opening, closing, high, low, VWAP, volume, imbalance) | `W` snapshot, `X` incremental refresh, `Y` reject |
| anything else | `j` BusinessMessageReject |

`ClOrdID` must be unique per session per trading day; `OrigClOrdID` refers to the latest id in a replace chain. Execution reports carry `37` OrderID (exchange id), `17` ExecID, `31`/`32` last price and quantity, `14`/`151` cumulative and leaves, `6` average price, `60` transact time (UTC, microseconds).

## Order handling and pre-trade risk

On every new order or replace, before publishing to the engine:

1. Validate fields, symbol, tick, quantity, TIF against the market's current phase where the gateway can know it (the engine checks again authoritatively).
2. Limits per order: at most 1,000,000 shares and $10,000,000 notional (market orders use the far band for notional); configurable.
3. Per account: buy notional reserved against cash; sell quantity reserved against shares; at most 500 open orders; the reservations are released on cancel, expiry or fill.
4. Rate limits per session: 50 messages/s sustained with bursts of 100 for FIX, lower for the web and guests (spec 13). Excess messages are rejected with `rate limit exceeded`; a session that keeps exceeding is logged out.

Risk state comes from the data service at logon and is kept in the gateway, which is correct because the account's lease guarantees that only this gateway accepts its orders. When the lease is lost (kick or expiry) the gateway cancels nothing (orders belong to the account, not the session), stops accepting orders for the account and disconnects its sessions. **Cancel on disconnect** is a per-credential option (default on for FIX, off for the web), implemented as a mass cancel.

## Market data fan-out

The gateway subscribes to the market-data partitions its clients need, keeps a book per subscribed symbol (from snapshot + increments, with gap recovery), and fans out to sessions. Slow consumers get **conflation**: per session, per symbol, only the latest state of each level and the latest statistics are queued; trades are never conflated but a session more than 10,000 trades behind is disconnected with a reason.

## Configuration

`DSE_FIX_ADDR`, `DSE_FIX_COMP_ID`, `DSE_FIX_TLS_*`, `DSE_HTTP_ADDR` (spec 08), `DSE_DATA_SHARDS`, limits as listed above. Each gateway process picks a random 64-bit instance id at start; it routes execution reports and keys leases, so gateways need no configured identity and two instances overlapping during an update never confuse their traffic (spec 12).

## Acceptance criteria

- [ ] FIX session conformance suite (`tests/fix/session`): logon variants, bad credentials, heartbeat and test request, resend request and gap fill, sequence too low, logout, garbled messages, wrong `TargetCompID`.
- [ ] Application suite: every supported message with valid and invalid variants, golden FIX output.
- [ ] Two clients on different gateways trade with each other; cancel and replace chains; mass cancel by symbol and all; order mass status after a gateway restart.
- [ ] Risk: random sequences of orders, fills and cancels never let reserved cash or shares go negative or exceed the balance (property test).
- [ ] Conflation: a stalled consumer's queue stays bounded while a fast consumer sees every update.
- [ ] FIX decoder fuzzing (libFuzzer over QuickFIX's parser with our dictionary) runs in CI without findings.
- [ ] Clients tested against: QuickFIX/J and `simplefix` (Python) in the end-to-end suite.

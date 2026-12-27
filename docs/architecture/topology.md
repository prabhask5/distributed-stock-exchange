# Topology

## Topology

```
              browsers ── HTTPS/WSS ─┐        FIX clients ── FIX over TLS ─┐
                                      ▼                                     ▼
                      ┌──────────────── fix-gateway (1..n) ────────────────┐
                      │ web API · static UI · FIX acceptor · risk · bots   │
                      └───────┬──────────────────────────────▲─────────────┘
          orders, cancels     │ DDS partition = market        │ exec reports, market data
                              ▼                               │
                 ┌──── matching-engine (1..n) ────┐           │
                 │ owns markets; sequencer,       │───────────┤
                 │ journal, books, auctions       │           │
                 └──────────────┬─────────────────┘           │
         exec reports, trades,  │                             │ reference data, history,
         market data, snapshots ▼                             │ order status, leases
                 ┌──── data-service (1 + copies) ─┐───────────┘
                 │ SQLite (WAL) · accounts ·      │
                 │ instruments · history          │
                 └────────────────────────────────┘
      all three join one DDS domain through a Discovery Server
```

- **Markets** are the unit of partitioning. A market is a named set of symbols with its own session schedule. Each market is owned by exactly one engine at a time; an engine may own several. Ownership comes from the engine's configuration (`DSE_MARKETS`) and is announced on the `engine.status` topic. An engine says which markets it means to own before it takes them, as `starting`, and listens for 1 s (twenty of a discovery client's rounds, [Messaging](messaging.md)): if an engine that is running has one of them it exits with status 2 and a message naming the market and the owner's node; of two that start together, the one with the greater engine id gives way. An engine that is running and hears another running engine claim one of its markets (two that could not hear each other when they started) reports `degraded` and logs it; which of them stops is the operator's decision.
- **The data service** is one record: it holds every account, and records what the engines report at the budgeted rate without falling behind ([Performance](performance.md)). Accounts are not split across several, because more writers would not make an order faster: none waits for it. It can have **copies** ([Data service](data-service.md)), which have everything it has, answer what is only read, and of which one takes its place when it is gone.
- **Gateways** are stateless apart from the sessions connected to them and in-memory caches; any number can run behind one address. An account is on one gateway at a time, by a lease, and any other gateway passes the account's clients on to that one ([Gateway](gateway.md)), so a load balancer may send a connection anywhere.

## Order path

1. A client sends an order to a gateway (FIX `35=D`, WebSocket `order.new`, or a bot call). The gateway validates it, checks risk, assigns a gateway-local id, and publishes `OrderNew` on the `orders` topic in the DDS partition of the symbol's market.
2. The owning engine's sequencer stamps it (market sequence number, session timestamp), appends it to the journal, and the engine thread matches it.
3. The engine publishes `ExecutionReport`s (to the originating gateway's partition and to data services) and market-data increments (book changes, trades, statistics, phase changes) on the market's partition.
4. The gateway translates reports back to the client protocol and updates risk state. Data services persist reports, trades and candles.

Acknowledgement means "journaled": no report leaves the engine for an input that is not in the journal (group commit keeps this cheap, [Matching engine](matching-engine.md)).

## Start-up and recovery

- The data service starts first in the dependency sense but nothing requires ordering: every component retries discovery and requests what it needs until it gets it, and reports `starting` on its health endpoint until then.
- An engine on start: waits for the reference data of its markets (their schedules, instruments and tick tables: it has no copy of its own), makes sure no other engine owns one of them, then loads the snapshot before its newest ([Matching engine](matching-engine.md)) and replays the journal after it ([Matching engine](matching-engine.md)); if it has neither, it starts from what the data service has recorded of its markets: their last prices, the numbers that are taken and the orders to cancel ([Matching engine](matching-engine.md)). It reports `ready` when its markets are loaded; until then `/health` says `starting: reference data`, `starting: market ownership`, `starting: prices` or `starting: recovery`.
- Consumers (gateways, data services) track the per-market sequence number of everything they receive. On a gap they request a retransmission from the engine (bounded in-memory window) and fall back to a book snapshot.

## Configuration

Every component is configured by environment variables (container-friendly), optionally overlaid by a TOML file named in `DSE_CONFIG`. The full list with defaults lives in `docs/configuration.md` and is generated from the code's config structs, with a test that the document matches. The shared ones:

| Variable | Meaning | Default |
|---|---|---|
| `DSE_DOMAIN_ID` | DDS domain | `0` |
| `DSE_DISCOVERY` | Discovery Server address list (`host:port,…`) this process connects to | `127.0.0.1:11811` |
| `DSE_DISCOVERY_SERVER` | Also run an embedded discovery server on this `host:port`; `off` to disable | data service: `0.0.0.0:11811`; others: `off` |
| `DSE_NODE_NAME` | Unique node name, shown on the topology page | hostname |
| `DSE_HEALTH_ADDR` | Health and metrics HTTP listener | `0.0.0.0:8081` |
| `DSE_LOG_LEVEL` | `trace`…`error` | `info` |
| `DSE_DATA_DIR` | Persistent state (journal, database) | `/var/lib/dse` |
| `DSE_DDS_INTERFACES` | Network interfaces DDS uses and announces ([Messaging](messaging.md)) | `auto` |
| `DSE_DDS_MAX_MESSAGE` | Largest datagram DDS sends, in bytes | `1400` |
| `DSE_DDS_TRANSPORT` | `udp` or `tcp` between hosts | `udp` |

Component-specific variables are in [Matching engine](matching-engine.md), [Data service](data-service.md) and [Gateway](gateway.md).

- **Precedence:** a value in the environment wins over the file, and the file wins over the default, so a variable set in the deployment's environment always takes effect.
- **The file:** its keys are the variable names in lower case without the `DSE_` prefix (`DSE_HEALTH_ADDR` is `health_addr`); values are strings or integers. An unknown key is an error.
- **Unknown variables:** a `DSE_` variable the component does not know is logged as a warning and ignored, not an error, because in the all-in-one image the three components share one environment. A variable that is another component's (`DSE_SEED` to an engine) is passed over without a word, in the environment and in the file alike: it is neither applied nor checked there.
- **Errors:** invalid configuration prints every error at once to standard error, one per line, and exits with status 2. So do invalid command-line arguments. A failure at run time (for example the health address is in use) exits with status 1.
- Addresses are `host:port`, with IPv6 literals in brackets (`[::1]:8081`).

## Health and metrics

Each component serves, on `DSE_HEALTH_ADDR` (internal network only):

- `GET /health` → `200 ok` when ready, `503 starting: <what>` or `503 degraded: <why>` otherwise (`no progress for <n> s` when the loop of a gateway or data service has not come round for more than 30 s); the body is that text and a newline, as `text/plain`; strings held by golden tests. Used by Docker's health check (through the binary's `healthcheck` subcommand, so images need no `curl`) and by a Swarm's automatic rollback of a failed update. `healthcheck` reads the same configuration, asks `/health` on `DSE_HEALTH_ADDR` (through loopback when that is a wildcard address), prints the body, and exits 0 only for `200`.
- `GET /metrics` → Prometheus text: message rates, queue depths, latency histograms (HDR), journal lag, DDS discovery state. Every component exports `dse_build_info{component,version}` and `dse_start_time_seconds`.
- Anything else: another path is `404`, another method on those two paths is `405`, a malformed request is `400`, and a request head over 4 KB is `431`. The listener answers one connection at a time and gives a client 2 s to send its request.

## What the tests hold

- Integration test: 2 gateways, 3 engines owning 3 markets, 1 data service, real Fast DDS on localhost: orders for every market from both gateways match and report correctly. `tests/fix/topology/test_topology.py::test_two_gateways_and_three_engines_each_with_a_market_trade_every_market`: the built services as processes, FIX clients at both gateways; in each of the three markets a seller at either gateway is bought from at the other and at its own, and each side's report names the trade and the market's engine.
- A second engine configured with an owned market exits with status 2 and a message naming the owner. `EngineProcess.AMarketHasOneEngine`, `EngineProcess.OfTwoThatStartTogetherForOneMarketOneGivesWay`.
- Components start in every order (all 6 permutations) and reach `ready`. `test_the_components_start_in_any_order_and_an_order_trades` (the six orders, each component a second and a half after the one before; all reach ready and an order trades).
- Killing a consumer's subscription for N messages triggers gap recovery and ends with an identical book view. `GatewayStreams.MarketDataTheGatewayFellBehindOnIsAskedForAndTheBookIsTheEngines` (a gateway that does not read while the engine's publisher puts out 24,576 updates loses 16,384 of them, asks, and has the engine's book) and `GatewayStreams.WhenTheEngineNoLongerHasWhatWasMissedTheBookIsMadeAnewFromASnapshot`.
- `docs/configuration.md` is generated and checked in CI. Tests: `ConfigurationDocument.CommittedFileMatchesTheCode`, the `generated` suite.

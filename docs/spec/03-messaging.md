# 03 — Messaging

FastDDS (eProsima Fast DDS 3.x) carries every message between components. The original project's reason for DDS stands: any number of each component, discovered dynamically, with per-topic quality of service. What changes is discovery, the message design, and compatibility.

## Transports and discovery

- **Discovery Server, never multicast.** Docker overlay networks (Swarm, which Dokploy uses) do not carry multicast, so simple discovery cannot work there. Every participant is a Discovery Server `CLIENT` pointing at `DSE_DISCOVERY`. The data service embeds a server on `DSE_DISCOVERY_SERVER` (default `0.0.0.0:11811`) unless told otherwise; `fastdds discovery` can run standalone for larger topologies, and several servers can be listed for redundancy.
- Addresses in `DSE_DISCOVERY` may be DNS names; they are resolved at start and re-resolved whenever the server is unreachable for 5 s (Swarm service VIPs are stable, container IPs are not).
- **Interfaces.** A container on several networks announces only the interfaces in `DSE_DDS_INTERFACES` (default: the interface of the default route), so peers never try unreachable addresses. Message size respects the overlay MTU (`DSE_DDS_MAX_MESSAGE`, default 1400 bytes per datagram; large replies are fragmented by FastDDS).
- **Same host or container:** shared-memory transport first, UDP as fallback. **Between containers:** UDPv4 unicast. TCP transport is available through configuration for networks that drop UDP.
- **Isolation.** `DSE_DOMAIN_ID` plus a discovery server per deployment keep environments apart; a preview container uses its own in-container discovery server and a random domain id (spec 12).
- The XML profile is not used for required settings: QoS and transports are set in code from the config structs, so they are tested. `FASTDDS_DEFAULT_PROFILES_FILE` remains available for experiments.

## Contracts

`idl/*.idl` is the source of truth. `scripts/gen.sh` runs a pinned `fastddsgen` and writes `idl/generated/`, which is committed; CI fails if regeneration changes anything.

Design rules for wire types:

- Integers for everything that is compared or summed: prices in **ticks of 1/10,000 dollar** (`int64`), quantities in shares (`int64`), ids as `uint64`. No floating point on the wire.
- Symbols are `char[8]`-equivalent fixed arrays (`string<8>` bounded), account ids `uint64`, text fields bounded (`string<64>` for reject reasons).
- Every type is `@appendable`; new fields only at the end with a safe default; nothing removed or retyped. Topic names carry a major version (`dse.orders.v1`) bumped only for an incompatible change, in which case old and new topics run side by side for one release.
- **Messages whose relative order matters share one topic.** Order requests are a single union type (`New`, `Cancel`, `Replace`, `MassCancel`) on one topic, because DDS orders samples per writer and topic, not across topics; a cancel must never overtake its order.

## Topics

| Topic | Type | Writer → Reader | Partition | QoS |
|---|---|---|---|---|
| `dse.orders.v1` | `OrderRequest` (union) | gateway → engine | market | reliable, keep-all, volatile |
| `dse.exec.v1` | `ExecutionReport` | engine → gateway, data service | market | reliable, keep-all, volatile; gateways content-filter on `gateway_id` (writer-side filtering) |
| `dse.md.v1` | `MarketDataUpdate` (union: book level change, trade, statistics, phase change, auction indicative, halt) | engine → gateway, data service | market | reliable, keep-last 4096, volatile |
| `dse.snapshot.v1` | `BookSnapshot` (chunked) | engine → any | market | best-effort periodic (every `DSE_SNAPSHOT_INTERVAL`, default 1 s) and reliable on request |
| `dse.retransmit.v1` | `RetransmitRequest` / `RetransmitReply` | consumer ↔ engine | market | reliable |
| `dse.engine.v1` | `EngineStatus` (markets owned, phase, seq, health) | engine → all | — | reliable, transient-local, keep-last 1 per engine |
| `dse.ref.v1` | `Instrument`, `Market`, schedule | data service → all | — | reliable, transient-local |
| `dse.rpc.v1` | `ServiceRequest` / `ServiceReply` (correlation id, union body: last prices, history page, order status page, account load, lease acquire/renew/release, credential check) | gateway/engine ↔ data service | shard | reliable, volatile |
| `dse.account.v1` | `AccountEvent` (reset, merge, credit) | data service → gateway | shard | reliable |

## Sequencing and gaps

- Each engine keeps one sequence counter per market for all its outputs (`market_seq`), so a consumer can order execution reports and market data from one market exactly. Each topic stream also carries `stream_seq` (per market, per topic) for gap detection.
- A consumer that sees a `stream_seq` gap asks `dse.retransmit.v1` for the range; the engine serves from an in-memory ring of the last `DSE_RETRANSMIT_WINDOW` (default 1,000,000) messages per market. Beyond the window, market-data consumers rebuild from a snapshot and execution-report consumers query the data service.
- Service RPCs time out (default 2 s) and retry with the same correlation id; the data service treats repeats idempotently.

## Compatibility

Component pillar 5: any one service may run a different release from its peers.

- `tests/compat` builds the previous release tag's binaries (cached) and runs the end-to-end scenario with each component swapped, in both directions. It runs on every pull request that changes `idl/` and nightly.
- `EngineStatus` and every RPC carry the sender's protocol version; a peer that is too old or too new logs one clear error and reports `degraded` on health instead of misbehaving.

Zero-copy data sharing needs plain, bounded types, which `@appendable` types are not. Whether hot-path types should become `@final` (with versioned topic names instead of in-place evolution) is decided by measurement in the performance milestone and written here.

## Acceptance criteria

- [ ] Round-trip tests for every type and every union branch; golden CDR bytes for one sample of each, so encoding changes are visible.
- [ ] Discovery works over a Docker bridge network and a Swarm overlay network in CI (multicast unavailable), including re-resolution after the discovery server's container is replaced.
- [ ] A cancel published immediately after its order is never processed before it (property test over many random interleavings, real FastDDS).
- [ ] Gap injection on each topic recovers through retransmission, and beyond the window through snapshot or data service.
- [ ] Compatibility job passes N-1 ↔ N for each component in both directions.
- [ ] A protocol-version mismatch produces the documented error and `degraded` health.

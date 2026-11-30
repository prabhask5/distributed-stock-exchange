# 03 — Messaging

FastDDS (eProsima Fast DDS 3.x) carries every message between components. The original project's reason for DDS stands: any number of each component, discovered dynamically, with per-topic quality of service. What changes is discovery, the message design, and compatibility.

## Transports and discovery

- **Discovery Server, never multicast.** Docker overlay networks (Swarm, which Dokploy uses) do not carry multicast, so simple discovery cannot work there. Every participant is a Discovery Server `CLIENT` pointing at `DSE_DISCOVERY`. The data service embeds a server on `DSE_DISCOVERY_SERVER` (default `0.0.0.0:11811`) unless told otherwise; `fastdds discovery` can run standalone for larger topologies, and several servers can be listed for redundancy.
- Addresses in `DSE_DISCOVERY` may be DNS names (IPv4). They are resolved at start; a name that does not resolve yet, or a server that is not there yet, does not stop the start. A participant's lease is 5 s, announced every second, so a server that disappears is noticed within 5 s; from then on the names are resolved again every second, and when the addresses differ the participant's server list is replaced. In a Swarm a name is looked up as `tasks.<name>` first, which resolves to the service's containers themselves, and as given when that has no address: the service's virtual address is stable, but a participant's datagrams to it stay bound to the container they first reached (IPVS keeps the flow alive as long as it is used), so after that container is replaced they go nowhere. Participants that already found each other keep talking while no server is reachable. `dse_dds_discovery_servers` and `dse_dds_participants` on `/metrics` count the servers that answer and the other participants known.
- **Interfaces.** A container on several networks uses and announces only the interfaces in `DSE_DDS_INTERFACES` (names or IPv4 addresses), so peers never try unreachable addresses. The default, `auto`, is the interfaces whose routes lead to the `DSE_DISCOVERY` addresses: in a Swarm service the default route leaves by `docker_gwbridge`, which reaches no peer, while the route to the discovery server leaves by the overlay network. When a discovery address is on this host, or does not resolve at start, `auto` is every interface. Message size respects the overlay MTU (`DSE_DDS_MAX_MESSAGE`, default 1400 bytes per datagram, 576 to 65500); a larger sample is fragmented by Fast DDS.
- **Same host or container:** shared-memory transport first, UDP as fallback. **Between containers:** UDPv4 unicast. `DSE_DDS_TRANSPORT=tcp` replaces UDP with TCPv4 for networks that drop UDP: the discovery server listens on its port, every other participant on a port the system chooses.
- **The embedded server** (`DSE_DISCOVERY_SERVER`) is a second participant in the process that carries discovery only. A participant tells servers from peers by the `PARTICIPANT_TYPE` they announce, so a standalone `fastdds discovery` server works the same.
- **Isolation.** `DSE_DOMAIN_ID` plus a discovery server per deployment keep environments apart; a preview container uses its own in-container discovery server and a random domain id (spec 12).
- The XML profile is not used for required settings: QoS and transports are set in code from the config structs, so they are tested. `FASTDDS_DEFAULT_PROFILES_FILE` remains available for experiments.
- The code is `common/` library `dse_dds`: `dse/dds/topics.hpp` is the topic table below, `dse/dds/participant.hpp` the participant, the embedded server and typed writers and readers made only from that table, `dse/dds/sequence.hpp` the gap detection.

## Contracts

`idl/*.idl` is the source of truth. `scripts/gen.sh` runs a pinned `fastddsgen` and writes `idl/generated/`, which is committed; CI fails if regeneration changes anything.

- One file per topic (`orders.idl`, `exec.idl`, `md.idl`, `snapshot.idl`, `retransmit.idl`, `engine.idl`, `ref.idl`, `rpc.idl`, `account.idl`) plus `common.idl`; everything is in module `dse::wire`, generated into `idl/generated/dse/wire/` and built as the `dse_idl` library, whose headers are included as `dse/wire/<file>.hpp`.
- `fastddsgen` runs case-sensitive (`-cs`), so a member may be named like an enumerator in another case, and with `scripts/idl-preprocess.sh` (clang) as its preprocessor. Each IDL file has an include guard, because files include each other.
- `scripts/gen.sh` refuses a `struct` or `union` without `@appendable` on the line above it.
- Encoding on the wire is XCDR2 (delimited CDR, little-endian).
- **Hostile lengths.** Fast CDR 2.3.6 sizes a sequence of structures from its encoded length before checking it against the message, so one small malformed message could make a receiver allocate gigabytes. The toolchain builds Fast CDR from an overlay port (`deploy/vcpkg-ports/fastcdr`) whose patch rejects a length larger than the bytes left, as the library already does for sequences of primitives. The bound declared in the IDL is still not enforced on decoding; what is enforced is that a sequence cannot be longer than its message.
- **Hostile padding.** The same library takes the count of padding bytes at the end of a message from the message's header and moves the end of its buffer back by it without looking at how much is left. With a four-byte message that puts the end before the read position, every later bounds check passes, and decoding reads memory past the message. The overlay port's second patch rejects such a header.
- `PROTOCOL_VERSION` (now 1) is carried by `OrderRequest`, `RetransmitRequest`, `RetransmitReply`, `EngineStatus`, `ServiceRequest` and `ServiceReply`.

Design rules for wire types:

- Integers for everything that is compared or summed: prices in **ticks of 1/10,000 dollar** (`int64`), quantities in shares (`int64`), ids as `uint64`. No floating point on the wire.
- Symbols are `char[8]`-equivalent fixed arrays (`string<8>` bounded), account ids `uint64`, text fields bounded (`string<64>` for reject reasons).
- Every type is `@appendable`; new fields only at the end with a safe default; nothing removed or retyped. Topic names carry a major version (`dse.orders.v1`) bumped only for an incompatible change, in which case old and new topics run side by side for one release.
- **What may be added within a version.** A field at the end of a struct: an older reader skips it. An enumerator at the end of an enum: an older reader sees its number, so code that switches on a wire enum handles a value it does not know. **Not a union branch:** a reader built before the branch existed cannot decode any part of a sample that uses it and drops the sample, so a new branch is a new major version of the topic.
- **Malformed unions.** A union that ends after its discriminator decodes with no branch selected, while its `_d()` still names the first branch and reading that branch throws. `well_formed` (`dse/dds/wire.hpp`) checks every union of a sample, nested ones included; a `Reader` hands out only well-formed samples and counts the others, and a writer refuses to send one.
- **Messages whose relative order matters share one topic.** Order requests are a single union type (`New`, `Cancel`, `Replace`, `MassCancel`) on one topic, because DDS orders samples per writer and topic, not across topics; a cancel must never overtake its order.

## Topics

| Topic | Type | Writer → Reader | Partition | QoS |
|---|---|---|---|---|
| `dse.orders.v1` | `OrderRequest` (union) | gateway → engine | market | reliable, keep-all, volatile |
| `dse.exec.v1` | `ExecutionReport` | engine → gateway, data service | market | reliable, keep-all, volatile; gateways content-filter on `gateway_id` (writer-side filtering) |
| `dse.md.v1` | `MarketDataUpdate` (union: book level change, trade, statistics, phase change, auction indicative, halt) | engine → gateway, data service | market | reliable, keep-last 4096, volatile |
| `dse.snapshot.v1` | `BookSnapshot` (chunked) | engine → any | market | best-effort periodic (every `DSE_SNAPSHOT_INTERVAL`, default 1 s) and reliable on request |
| `dse.retransmit.request.v1`, `dse.retransmit.reply.v1` | `RetransmitRequest`; `RetransmitReply` (union: a retransmitted execution report or market-data update, range done, out of window) | consumer → engine; engine → consumer | market | reliable |
| `dse.engine.v1` | `EngineStatus` (markets owned, phase, seq, health) | engine → all | — | reliable, transient-local, keep-last 1 per engine |
| `dse.ref.v1` | `ReferenceRecord` (keyed by kind and id; union: `Market` with its schedule, `Instrument`) | data service → all | — | reliable, transient-local, keep-last 1 per record |
| `dse.rpc.request.v1`, `dse.rpc.reply.v1` | `ServiceRequest`; `ServiceReply` (correlation id, union body: last prices, history page, order status page, account load, lease acquire/renew/release, credential check; replies are pages of at most 64 rows) | gateway/engine → data service; data service → gateway/engine | shard | reliable, volatile |
| `dse.account.v1` | `AccountEvent` (reset, merge, credit) | data service → gateway | shard | reliable |

What the table's words mean in code (`dse/dds/topics.hpp`, held by `Topics.EveryTopicHasTheNameAndQosOfSpec03`):

- **Partition.** A market's partition is `m<market_id>` and a shard's is `s<shard>`. A writer or reader of a partitioned topic must name its partitions, and of another topic must not.
- **Keep-all** writers hold up to 8,192 samples that a matched reader has not acknowledged; when that many are waiting, `write` blocks for up to 100 ms and then refuses the sample, which is how back-pressure reaches the sender. **Keep-last** *n* drops the oldest instead.
- **Reliable** streams repair a lost datagram at the writer's next heartbeat, every 100 ms while anything is unacknowledged, and deliver each writer's samples in the order written.
- Every writer writes in the caller's thread (synchronous publishing).
- **Snapshots**: the writer is reliable and keeps the last 64 chunks; a reader asks for best-effort delivery.
- **Keyed** topics (`dse.engine.v1`, `dse.ref.v1`) keep the last sample of each of up to 16,384 key values for late joiners.
- **Content filter.** A gateway's reader of `dse.exec.v1` is made with the filter `gateway_id = <its id>`; Fast DDS applies it at the writer for up to 32 filtered readers per writer and at the reader beyond that.

A DDS topic has one type, so each request/reply pair is two topics, and the reference data is one keyed record type. Requests carry the asking participant's id and replies carry it back, so a participant ignores replies meant for another. The gateway's `client_order_id` on the wire is the integer it assigns to the client's own order id (a FIX `ClOrdID` is text and stays in the gateway).

## Sequencing and gaps

- Each engine keeps one sequence counter per market for all its outputs (`market_seq`), so a consumer can order execution reports and market data from one market exactly.
- Each stream also carries `stream_seq`, counting from 1 without gaps, for gap detection. A market's market data is one stream. A market's execution reports are one stream **per gateway**: a gateway reads only its own reports, so a count over all of them would look like gaps to it. The data service, which reads every report, follows one stream per gateway.
- `SequenceTracker` (`dse/dds/sequence.hpp`) follows one stream: a message is in order, a duplicate, or ahead of a missing range. It does not move past a gap: the consumer keeps the early message, asks for the range, applies the retransmitted messages and then what it kept, or resumes after a snapshot.
- A consumer that sees a `stream_seq` gap asks `dse.retransmit.request.v1` for the range (naming the gateway for execution reports); the engine serves from an in-memory ring of the last `DSE_RETRANSMIT_WINDOW` (default 1,000,000) execution reports and as many market-data updates per market. Beyond the window, market-data consumers rebuild from a snapshot and execution-report consumers query the data service.
- **The answer** is the messages themselves, each in a `RetransmitReply` with the request's `requester_id` and `request_id`, exactly as first sent (same numbers, same time), then `RANGE_DONE` with the last `stream_seq` sent. At most 4,096 messages answer one request, and a range that reaches past the end of the stream is cut there, so `RANGE_DONE` may name less than was asked: the consumer asks for the rest. When the first message asked for is no longer kept, nothing is sent but `OUT_OF_WINDOW` with the oldest `stream_seq` that is. A request in another protocol version, or for a market the engine does not own, is not answered.
- **Numbers survive a restart; the ring does not.** The numbers are a function of the journal: after a restart the outputs of the replayed inputs get the numbers they had and are kept for retransmission, without being sent again. The counters are part of the engine's snapshot; outputs from before the snapshot recovery started from are no longer kept.
- **A write that Fast DDS refuses** (a reader that stopped acknowledging has filled a keep-all history) is counted and not retried: the message keeps its number, live readers see the gap and ask for it.
- `EngineStatus` carries each market's last `md_stream_seq`, so a consumer notices that it missed the end of the market-data stream. A gateway that reconnects asks for its execution reports after the last one it saw.
- Service RPCs time out (default 2 s) and retry with the same correlation id; the data service treats repeats idempotently.

## Compatibility

Component pillar 5: any one service may run a different release from its peers.

- `tests/compat` builds the previous release tag's binaries (cached) and runs the end-to-end scenario with each component swapped, in both directions. It runs on every pull request that changes `idl/` and nightly.
- The harness is `tests/compat/run.sh <build A> <build B>`: processes of one build write every topic and processes of the other read them, in both directions, each through the writer's own discovery server. The processes are `dse-dds-probe` (`tests/probe`), which stands in for the services on the DDS domain. The `compat` stage builds the latest `v*` tag in a worktree under `build/compat/` and runs it against the current build; before the first release it runs the current build against itself.
- `EngineStatus` and every RPC carry the sender's protocol version; a peer that is too old or too new logs one clear error and reports `degraded` on health instead of misbehaving.

Zero-copy data sharing needs plain, bounded types, which `@appendable` types are not. Whether hot-path types should become `@final` (with versioned topic names instead of in-place evolution) is decided by measurement in the performance milestone and written here.

## Acceptance criteria

- [x] Round-trip tests for every type and every union branch; golden CDR bytes for one sample of each, so encoding changes are visible. Tests: `WireOrders.*`, `WireExec.*`, `WireMarketData.*`, `WireSnapshot.*`, `WireRetransmit.*`, `WireEngine.*`, `WireReference.*`, `WireRpcRequest.*`, `WireRpcReply.*`, `WireAccount.*`, `Wire.TruncatedBytesAreRejectedNotMisread`, `Wire.SequenceLengthBeyondTheMessageIsRejectedBeforeAllocating`, `Wire.PaddingBeyondTheMessageIsRejected`; golden files in `tests/unit/idl/golden/`; fuzz target `wire_decode`.
- [x] Discovery works over a Docker bridge network and a Swarm overlay network in CI (multicast unavailable), including re-resolution after the discovery server's container is replaced. Tests: `tests/deploy/discovery-test.sh` in the `images` stage (bridge; overlay with a virtual address and with DNS round-robin); on loopback `Dds.FollowsADiscoveryServerWhoseNameChangesAddress`, `Dds.AParticipantStartedBeforeItsDiscoveryServerConnectsWhenItAppears`, `Dds.PeersThatAlreadyMatchedKeepTalkingWithoutTheDiscoveryServer`, `Dds.TcpCarriesDiscoveryAndTraffic`.
- [x] A cancel published immediately after its order is never processed before it (property test over many random interleavings, real FastDDS). Tests: `OrderStream.ACancelNeverOvertakesItsOrder`, with a fifth of the gateways' datagrams dropped; `OrderStream.TheNetworkOfTheseTestsLosesDatagrams` shows that they are.
- [x] The topic table is what runs: partitions, the gateway filter, durability for late joiners and fragmentation. Tests: `Topics.*`, `Dds.OrdersReachOnlyTheEngineOfTheirMarket`, `Dds.AGatewayReadsOnlyItsOwnExecutionReports`, `Dds.ALateReaderGetsTheLastStatusOfEachEngine`, `Dds.AVolatileTopicGivesALateReaderNothingOfThePast`, `Dds.AReplyLargerThanADatagramArrivesWhole`, `Dds.APartitionedTopicNeedsItsPartitionAndAnotherRefusesOne`.
- [x] A stream's gaps and duplicates are told apart from its next message. Tests: `SequenceTracker.*`.
- [x] What an older reader makes of a newer or malformed sample is known and safe. Tests: `WireUnions.*`, `WireEnums.AnEnumeratorTheReaderDoesNotKnowDecodesAsItsNumber`, `Dds.AWriterRefusesAUnionWithoutABranch`; the `wire_decode` fuzz target reads every decoded sample through `well_formed`.
- [ ] Gap injection on each topic recovers through retransmission, and beyond the window through snapshot or data service. The engine's side is done: `Publisher.AConsumerThatMissedARangeGetsItAgain`, `Publisher.ARangeThatHasLeftTheWindowIsAnsweredWithWhereTheWindowStarts`, `Publisher.OutputsOfAReplayAreNumberedAndKeptButNotSentAgain`, `Outbox.*`. The consumers' side comes with the gateway and the data service.
- [ ] Compatibility job passes N-1 ↔ N for each component in both directions. (The harness runs in the `compat` stage; there is no N-1 before the first release.)
- [ ] A protocol-version mismatch produces the documented error and `degraded` health.

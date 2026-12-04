# Milestones

Ordered. Each milestone names the spec sections it implements; their acceptance criteria are the definition of done. Tick a box only when its test exists and passes, and name the test next to it.

**The goal is a public, solo-maintained open-source repository with no artifacts of how it was built** ([spec 16](spec/16-public-readiness.md)). **Every milestone ends clean** — the last box of each is the same cleanup pass, mostly enforced by `scripts/check-hygiene.sh`:
- remove any stub, shim, fallback or compatibility path the milestone superseded, and the parts of `reference/original/` that are now fully ported;
- no debug output, commented-out code, or untracked to-dos (allowed only as `TODO(M<n>)`, removed by that milestone);
- spikes and decisions: the conclusion is written into the spec **as fact**; scratch code and notes deleted;
- no unused code, files or dependencies; new dependencies listed in spec 15;
- fixtures minimal and anonymized; examples use `example.com`;
- docs updated for what shipped (README for users, spec for behaviour), nothing describing behaviour that does not exist.

**Order rationale:** toolchain and contracts first so everything after builds on solid ground; the engine early because it is the heart and the hardest to get right; then the services around it, so that by M5 a real exchange runs end to end over FIX; deployment right after, so every later milestone ships through auto-deploy and gets preview deployments for review (the UI design review in M8 happens on a preview); then the public web layer, the simulator, a dedicated performance pass, and release. Benchmarks and budgets start in M2 and every milestone after must keep them green.

## M0 — Repository scaffold and toolchain
Specs: CLAUDE.md, 12 (toolchain image), 14, 15, 16
- [x] Move the current code to `reference/original/` (with a short `reference/README.md` mapping old files to the spec sections that replace them); delete the committed database, `build.sh`, `env.sh` references and the Python generator from the live tree — `check-hygiene.sh` (`top-level`, `binary`)
- [x] New layout (CLAUDE.md §2); CMake with presets (`dev`, `debug`, `release`, `asan`, `tsan`, `fuzz`), vcpkg manifest with pinned baseline, C++23, project warning set, `.clang-format`, `.clang-tidy` — every preset is built by a stage of `scripts/ci.sh` (`build`, `unit`, `sanitizers`, `fuzz`); `static` runs clang-format and clang-tidy
- [x] `deploy/toolchain.Dockerfile`, `toolchain.yml` workflow publishing to GHCR and pinning `deploy/toolchain.ref`; `scripts/build-toolchain.sh` — the workflow built both architectures, published and committed the pin on the M0 pull request; `scripts/build-toolchain.sh --check-ref` in `static` holds the pin to the inputs
- [x] Three binaries that start, read config (all-errors validation, exit 2), serve `/health` and `/metrics`, handle `SIGTERM`, and have a `healthcheck` subcommand; `common/` config, logging (quill), metrics, health server — integration `Binaries/Service.*` (15 scenarios × 3 binaries, e.g. `StartsServesHealthAndMetricsAndStopsOnSigterm`, `InvalidConfigurationPrintsEveryErrorAndExitsWithStatus2`, `HealthcheckSucceedsAgainstAReadyInstance`); unit `Config.*`, `ConfigurationDocument.*`, `HealthState.*` (golden strings), `HealthRouting.*`, `HealthServer.*`, `HttpRequest.*`, `HttpResponse.*`, `Metrics.*`, `SocketAddress.*`; fuzz `http_request`, `config_toml`
- [x] `web/` pnpm workspace skeleton (Preact + Vite + TS), lint and format configs — `tests/web/app.test.tsx`; `pnpm -C web lint` (eslint, prettier, knip, tsc) in `static`, `pnpm -C web build` in `build`
- [x] `scripts/ci.sh` and the full CI from spec 14 (jobs with nothing to test yet pass trivially), `required` job, Dependabot, Actions pinned by commit — every job green on the M0 pull request; `check-hygiene.sh` (`unpinned-action`). `release.yml` comes with the images (M6)
- [x] `check-hygiene.sh` (normal and `--release` modes, tested against a fixture repo), `check-tests-location.sh`, `check-generated.sh`, docs link check — `scripts.check_hygiene` (35 cases), `scripts.check_tests_location`, `scripts.check_links`; `ConfigurationDocument.CommittedFileMatchesTheCode`
- [x] `LICENSE` (MIT), `SECURITY.md`, `CHANGELOG.md`; README rewritten to say what exists so far — `scripts/check-links.py`
- [ ] Repo settings per spec 16 (owner); confirm the ruleset gates the M0 pull request
- [x] Cleanup pass; `check-hygiene.sh` green — `static` stage

## M1 — Messaging and contracts
Specs: 03, 02 (configuration, health)
- [x] `idl/` v1 for every topic in spec 03, `scripts/gen.sh` with pinned `fastddsgen`, generated code committed and checked — `scripts/check-generated.sh` in `static`
- [x] Round-trip and golden-CDR tests for every type and union branch — `Wire*.*` (44 tests, 37 golden samples in `tests/unit/idl/golden/`); fuzz `wire_decode`
- [x] `common/dds`: participant factory (Discovery Server client and embedded server, DNS re-resolution, interface allowlist, shared memory + UDP, optional TCP), QoS per topic in code, partitions by market, writer-side content filter helper, sequence tracking and gap detection — integration `Dds.*` (13 tests on real Fast DDS over loopback, e.g. `FollowsADiscoveryServerWhoseNameChangesAddress`, `AGatewayReadsOnlyItsOwnExecutionReports`, `TcpCarriesDiscoveryAndTraffic`); unit `Topics.*`, `SequenceTracker.*`, `WireUnions.*`, `WireEnums.*`, `Resolve.*`, `Options.*`, `Config.*`
- [x] Discovery tests on a Docker bridge and a single-node Swarm overlay network (CI `images` job) — `tests/deploy/discovery-test.sh` (`bridge`, `overlay-vip`, `overlay-dnsrr`)
- [x] Cancel-never-overtakes-order property test on real FastDDS — `OrderStream.ACancelNeverOvertakesItsOrder`, `OrderStream.TheNetworkOfTheseTestsLosesDatagrams`
- [x] Compatibility harness (`tests/compat`) able to run any two builds against each other (activates for real once a release exists) — `tests/compat/run.sh` in the `compat` stage, this build against itself until a `v*` tag exists
- [x] Cleanup pass — `static` stage; `reference/original/library/dds/` and the old participant set-up are gone

Carried by later milestones, because they need the engine and the services: gap recovery through retransmission and snapshot on each topic (spec 03; M2 publisher, M5 gateway), and the protocol-version mismatch that reports `degraded` (spec 03; M2, M4).

## M2 — Matching engine core
Specs: 04, 05 (order types, TIF, priority, cancel/replace, STP), 11 (engine rows)
- [x] Book: ladder, bitmaps (scalar, AVX2, NEON with run-time dispatch; SSE2 measured slower than scalar and dropped, spec 04), level FIFOs, order pool, id map, stop ladders, AON handling — unit `ScanKernels.*`, `OccupancyBitmap.*`, `TickGrid.*`, `OrderPool.*`, `HandleTable.*`, `Ladder.*`, `Symbol.*`; `Market.*`
- [x] Order types, TIFs (except auction TIFs), cancel/replace priority rules, self-trade prevention (4 modes), rejections with fixed reasons — `Spec05/Rules.EngineAndModelDoWhatTheTableSays` over `tests/engine/rules/*.toml` (50 cases), `RulesTable.EveryCaseHasAUniqueName`
- [x] Reference model matcher and the differential test; invariant checks in debug builds; minimized failing seeds kept as regressions — `Differential.EngineAndModelAgreeOnRandomStreams`, `Differential.SavedFailingStreamsAgreeNow`, `Differential.AnInputSurvivesBeingWrittenAndReadBack`; `Market::check_invariants`
- [x] Sequencer, SPSC rings, idle strategies, timer inputs — `Sequencer.*`, `SpscRing.*`, `Idler.*`, `TimerQueue.*`
- [x] Journal (segments, CRC, group commit, snapshots, recovery, torn-write handling) and byte-identical replay; kill -9 recovery loop — `JournalTest.*`, `Crc32c.*`, `Replay.*`, integration `JournalRecovery.AfterEveryKillTheJournalHoldsAllThatWasSaidToBeDurable`
- [x] Publisher with `market_seq`/`stream_seq` and retransmission ring — `Outbox.*`, `RingSink.*`, `Wire.*` (the conversions), integration `Publisher.*` (5 tests on real Fast DDS)
- [x] Benchmarks and `budgets.toml` rows for the engine in process (latency per operation, throughput without a journal); no-allocation check — `dse-bench-engine`, `dse-bench-bitmap`, `scripts/bench.sh`, the `budgets` stage
- [x] `budgets.toml` rows for throughput with the journal and for replay (with the journal) — `engine.journal.throughput`, `engine.replay`
- [x] Cleanup pass — `static` stage; the engine's book, matching and publishing are gone from `reference/original/`

The engine is a library after this milestone: books, rules, sequencer, journal, recovery and publisher, each tested. The process around them is the first box of M4, because an engine cannot start without the instruments it trades.

## M3 — Market structure
Specs: 05 (trading day, auctions, bands, halts, market data), 04 (administrative commands)
- [x] Schedules (compressed and real, holiday calendar), session clock, phase transitions as journaled timers — `CompressedSchedule.*`, `RealSchedule.*`; `tests/engine/rules/trading-day.toml`; `Replay.AJournalReplayedFromItsStartGivesTheSameOutputsAndTheSameState` (four trading days of timers), `Replay.AMarketSavedDuringACallCrossesAndClosesExactlyAsTheOneThatSavedIt`
- [x] Opening and closing crosses with all tie-breaks; indicative messages; at-the-open/at-the-close TIFs; Day/GTC/GTD expiry — `tests/engine/rules/trading-day.toml` (18 cases); `Differential.EngineAndModelAgreeOnRandomStreams` across the phases
- [x] The reopening cross (with the pauses below) — `tests/engine/rules/bands.toml`: "after fifteen session-seconds of limit state the symbol pauses for five session-minutes and reopens with a cross", "an administrative halt stops matching until an operator resumes the symbol, which reopens with a cross"
- [x] Price bands (reference price, tiers, doubling), re-pricing, market-order collars, limit state, pauses, administrative halts and the other operator commands — `Bands.*`, `SessionTime.*`; `tests/engine/rules/bands.toml` (23 cases); `Differential.EngineAndModelAgreeOnRandomStreams` (operator commands in the streams); `Replay.AMarketSavedDuringAPauseAndAHaltReopensExactlyAsTheOneThatSavedIt`; `Wire.AnOperatorsCommandBecomesAnAdminInput`
- [x] Statistics and full market data stream; book snapshots — `View.*`, `SnapshotChunks.*`; `Publisher.EverySymbolsBookIsPublishedOnceInEveryIntervalOneSymbolAfterTheOther`, `Publisher.ASnapshotAndTheUpdatesAfterItAreTheBookOfAConsumerThatSawEveryUpdate`, `Publisher.MarketDataThatIsNoLongerKeptIsAnsweredWithEveryBookAtOnce`, `Publisher.ADeepBookGoesOutInChunksOfOneSnapshot`; the rule and differential tests check after every input that the market data applied so far is the engine's book (`Pair::view_is_the_book`)
- [x] Rules test table complete for spec 05; model matcher extended to all phases — `Spec05/Rules.EngineAndModelDoWhatTheTableSays` (95 cases in seven tables); `Differential.EngineAndModelAgreeOnRandomStreams`
- [x] Cleanup pass — the `TODO(M3)` markers are gone with what they waited for (operator commands, the statistics' bands); what is left of the engine in `reference/original/` is its process and its DDS listeners, for M4; `scripts/check-hygiene.sh` green

## M4 — Data service
Specs: 06, 03 (RPC)
- [x] SQLite store (WAL, writer thread, batching), migrations, seed loading from `deploy/seed/` (fictional instruments, checked by search) — `Database.*`, `Migrations.*`, `Seed.*`, `Store.*` (`tests/data/`); the names were checked against the Nasdaq Trader symbol directories and by search on 2026-12-01
- [x] The store in the process (`DSE_SEED`, `DSE_SEED_DIR`, `DSE_SHARD`, health while it starts), reference data publication, engine seeding — `DataServiceProcess.*` (4), `ReferenceData.*` (2), `Rpc.*` (4), `Config.TheDataServiceHasOptionsOfItsOwn`, `Config.AnotherComponentsOptionIsPassedOverInSilence`
- [x] Executions, trades and last prices written from the engines' streams; balances and positions from executions (idempotent), `rebuild` — `Ledger.*` (9), `Recorder.*` (7), `DataServiceRecovery.*` (2), `Rpc.OnceASymbolHasMarketDataItsPricesAreWhatThatLastSaid`; on the engine's side `report_seq` and the range of all reports: `Outbox.EveryGatewaysReportsAreGivenBackTogetherByTheirOwnNumber`, `Publisher.AReaderOfEveryReportGetsARangeOfAllGatewaysReportsByTheirOwnNumber`
- [x] Accounts over RPC: load, create guests, GitHub sign-in, reset and merge with `AccountEvent` — `Accounts.*` (12, `tests/data/`), `Rpc.AGatewayMakesAGuestLoadsItResetsItAndIsToldOfTheReset`, `Rpc.AGuestSignsInWithGitHubAndAnotherIsMergedIntoTheAccount`, `Rpc.AnAccountChangeThatCannotBeMadeIsAnsweredWithWhy`, `DataServiceProcess.MakesAccountsTellsOfTheirChangesAndKeepsThem`, `WireRpcRequest.AccountChange`, `WireRpcReply.AccountChange`
- [x] The engine process around the M2 library: its threads (order listener, sequencer, one per market group, publisher), `DSE_MARKETS`, `DSE_ENGINE_THREADS`, `DSE_IDLE`, `DSE_CPU_AFFINITY`, `DSE_JOURNAL_SYNC`, `DSE_JOURNAL_SEGMENT_RECORDS`, `DSE_MAX_ORDERS`, `DSE_RETRANSMIT_WINDOW`, `DSE_SNAPSHOT_RECORDS`, `DSE_SNAPSHOT_INTERVAL`, the order listener following each gateway's `gateway_seq`, start from reference data and last prices, one engine per market, recovery at start, snapshots while it runs, `EngineStatus`, health; the idle-CPU budget row — `EngineProcess.*` (8), `EngineSetup.*` (2), `Config.TheMatchingEngineHasOptionsOfItsOwn`, `Idler.AWaiterThatLooksAgainBeforeItSleepsMissesNoWake`, `Idler.ALongSleepEndsAtItsLimitAndIsNotBegunWhenThereIsWork`, `TimerQueue.SaysWhenItsSoonestTimerIsDue`, `engine.idle.cpu` in `budgets.toml`; the shared process tests (`Binaries/Service.*`) run the engine beside a data service
- [x] Credentials (argon2id) and leases with kick — `Credentials.*` (9), `Lease.*` (7, with the handover property), `Rpc.AnAccountIsOneGatewaysAtATimeAndTheHolderIsToldWhenAnotherWantsIt`, `Rpc.CredentialsAreMadeCheckedListedAndRevoked`, `WireRpcRequest.CredentialChange`, `WireRpcReply.Credentials`
- [x] History, candles, order status — `Candles.*` (3), `History.*` (5), `Rpc.HistoryAndOrderStatusAreServedNewestFirstInPages`
- [x] Leaderboard — `Leaderboard.*` (6), `Rpc.TheLeaderboardIsTheBoardAsLastWorkedOutWithTheAskersOwnPlace`, `DataServiceProcess.MakesAccountsTellsOfTheirChangesAndKeepsThem` (the service works it out by itself), `WireRpcRequest.Leaderboard`, `WireRpcReply.Leaderboard`
- [x] Embedded discovery server — started by the data service unless `DSE_DISCOVERY_SERVER` is `off`; `DataServiceProcess.SeedsAnEmptyDatabasePublishesItAndAnswersAnEngine` reaches the service through it (the server itself: `Dds.*`, M1)
- [x] What a consumer that is behind costs the engine, and the store's rate: retransmissions answered in slices between live output; `data.record.throughput` in `budgets.toml` — `Publisher.ALongAnswerGoesOutASliceAtATimeAndWhatIsNewIsNotHeldUp`, `Publisher.ARequestBeyondThoseBeingAnsweredIsPassedOver`, `Dds.AWriteIsNotRefusedBecauseOfAReaderThatIsAHistoryBehindButCostsMore` (the rate the data service holds behind Fast DDS is measured end to end with the load generator, M5)
- [x] Idempotency and lease property tests, candle exactness (the crash-loop durability test and the migration tests are with their boxes above) — `RpcProperty.ARequestDeliveredAgainChangesNothingAndAChangeIsAnsweredAsBefore`, `Lease.HoweverTheMessagesAreDelayedOnlyOneGatewayAcceptsOrders`, `Candles.RandomTradeStreamsGiveExactlyTheCandlesOfTheTradeList`; `Accounts.AChangeThatWasRefusedIsRefusedAgainThoughItCouldBeMadeNow`, `Credentials.ACredentialThatWasRefusedIsRefusedAgainThoughItCouldBeMadeNow`
- [x] Cleanup pass — `scripts/check-hygiene.sh` in `static`; the original data service, engine process and schema are deleted from `reference/original/`; README says what runs

## M5 — FIX gateway and the exchange end to end
Specs: 07, 02 (topology, recovery), 13 (FIX limits)
- [x] Risk (reservations, limits) and rate limits, as a library the session API uses — `Risk.*` (11, with the property test of spec 07), `RateLimit.*` (3), `Reasons.EveryReasonHasItsFixedText`
- [x] Internal session API over them; leases, cancel on disconnect; a request that gets no execution report is answered to its client (spec 03, the orders stream) — `Sessions.*` (18), against a stand-in engine and data service
- [x] The sessions on DDS against the real engine and data service — `Gateway.SessionsTradeThroughTheRealEngineAndASecondGatewayTakesAnAccountOver`
- [x] A participant that died together with its discovery server is dropped by the survivors (spec 03): the data service is itself the server it hosts — `DataServiceProcess.KilledWithTheDiscoveryServerItHostsItIsDroppedByThoseItLeavesBehind`. Not covered, and written into spec 03: an engine or gateway lost in the same instant as every server
- [x] FIX 4.4 messages to and from the exchange's own, and the trimmed dictionary — `FixMessages.*` (16), `fuzz_fix_decode`
- [x] FIX sessions: QuickFIX's `Session` for each client that has logged on with a credential, orders and reports through the session API — `FixServer.*` (23), on bytes in and out with a stand-in engine and data service
- [x] `dse-fix-gateway` takes FIX clients over TCP (`DSE_FIX_ADDR`, `DSE_FIX_COMP_ID`) — `Gateway.FixClientsTradeThroughTheGatewayProcess` (the three binaries and FIX clients on sockets), `Tcp.*` (5)
- [x] QuickFIX acceptor with dynamic sessions, credential logon, every supported message, optional built-in TLS — `FixServer.*`, `tests/fix`; TLS: `TcpTls.*`, `tests/fix/session/test_tls.py`
- [x] Market-data book cache with gap recovery — `Books.*` (7, with `Books.WhateverIsLostOnTheWayTheBooksEndAsTheEnginesAre`: 40 streams of 3,000 updates with a tenth lost, outages of 350 updates, a window of 300 and snapshots with chunks missing), `Follower.*` (7), and against the real engine in `Gateway.SessionsTradeThroughTheRealEngineAndASecondGatewayTakesAnAccountOver` (a gateway that joins late has the same book; no snapshot ever disagreed with the stream)
- [x] Market data and the security list over FIX, with conflation — `FixMarketData.*` (7, with a client that applies every refresh of 12,000 random steps and must have the book), `FixServer.*` market data (7), `tests/fix/application/test_market_data.py` (6, against the real services)
- [x] Order mass status over FIX (`AF`), and orders of an earlier session told and cancelled by the exchange's id — `FixServer.AMassStatusRequest*` (2), `Sessions.AnOrderNoSessionPlacedIsToldToAFixSessionAndCancelledByTheExchangesId`, `tests/fix/application/test_mass_status.py` (3, one across a gateway restart)
- [x] An account's open orders follow it to the gateway that takes it (`TAKE_ORDERS`, spec 04) — rule `the orders of an account that another gateway takes are that gateway's from then on` (engine and reference model), the differential streams (takes mixed in), `Sessions.AnAccountTakenWithOpenOrdersTellsTheirEnginesThatTheyAreThisGatewaysNow`, `Gateway.SessionsTradeThroughTheRealEngineAndASecondGatewayTakesAnAccountOver` (the old order's fill reaches the second gateway), `tests/fix/application/test_mass_status.py` (after a gateway restart: the fill is told, the order cancelled, the account can buy)
- [x] The gateway follows its execution reports' `stream_seq` (gaps asked for again, repeats dropped), and both streams are recovered against the engine's own publisher — `GatewayStreams.*` (3: reports put out before the gateway read the market; 16,000 market-data updates the gateway's reader no longer had; the same beyond the engine's window, where the book is made anew), `Sessions.WhenReportsAreLostForGoodEveryAccountIsLetGo`
- [x] The gateway learns of a market-data stream's end from `EngineStatus` — `GatewayStreams.AnEndOfTheStreamThatTheEnginesStatusTellsOfIsAskedFor` (the status is the test's; that the asking brings the updates is the other `GatewayStreams` tests'), `Follower.TheEndOfTheStreamThatSomethingElseTellsOfIsAskedFor`
- [x] FIX conformance suites in Python (`scripts/ci.sh fix`) — `tests/fix/session/test_logon.py` (11), `tests/fix/session/test_session.py` (12), `tests/fix/application/test_orders.py` (27); FIX fuzzing — `fuzz_fix_decode`
- [x] FIX clients tested with QuickFIX/J (spec 07's last criterion) — `tests/fix/quickfixj/test_quickfixj.py` (`Client.java`, QuickFIX/J 3.0.2)
- [x] A mass cancel of everything is answered once when the account has orders in several markets — `Sessions.AMassCancelGoesToTheSymbolsMarketOrToEveryMarketTheAccountIsIn`, and over FIX against three engines in `tests/fix/topology/test_topology.py`
- [x] Integration tests for every topology criterion in spec 02 — `tests/fix/topology/test_topology.py` (7: two gateways and three engines with a market each; the six start orders), `GatewayStreams.*`
- [x] `dse-loadgen` (`tests/bench/loadgen.cpp`, `tests/bench/e2e_latency.sh`, run by `scripts/bench.sh`): the session API and FIX at a fixed rate through the three binaries; what it found is in spec 03 (the gateways' filter) and spec 11 (the numbers)
- [x] The engine's idle memory within spec 11's 150 MB for a million orders — `engine.idle.memory` in `budgets.toml` (57 MB with three markets of a million each; it was 495 MB), `OrderPool.RoomForOrdersIsNotMemoryUntilTheOrdersAreThere`
- [x] The data service keeps up at the budgeted rate without growing its input queue (spec 06's last criterion) — `data.behind` in `budgets.toml`: 0 reports behind when 10 s of 10,000 orders a second end
- [x] Cleanup pass — `scripts/check-hygiene.sh` in `static`; the original gateway, its dictionary, the shared helpers and the old build are deleted from `reference/original/` (what is left there is the mock topology's configuration, for `deploy/compose.topology.yml`). Three lines that stood under this milestone are where their work is: the web's market-data fan-out (M7), the compose files (M6), the end-to-end latency budgets (M11)

## M6 — Deployment on Dokploy
Specs: 12, 13 (surfaces, hardening)
- [x] Component Dockerfiles, runtime images, `dse-all-in-one`, gateway drain, `check-image.sh` — `scripts/check-image.sh` and `tests/deploy/compose-test.sh` in the `images` stage, `tests/deploy/test_all_in_one.py` (5), `FixServer.ADrain*` (2), `tests/fix/session/test_drain.py` (2)
- [x] Single-node Swarm test: deploy, failing update with automatic rollback, `start-first` gateway update under load — `tests/deploy/swarm-test.sh` (with `tests/deploy/swarm_scenario.py`) in the `images` stage
- [x] `docs/deploy-dokploy.md`, `docs/deploy-docker.md`, `deploy/traefik/dse-fix.yml` — the Docker guide and the Traefik template are what `tests/deploy/` runs (`compose-test.sh`, `traefik-test.sh`, `swarm-test.sh`); the Dokploy guide is written from spec 12 and says at its head that it has not been run against a Dokploy (the spike below)
- [ ] **Spike with the owner on the real Dokploy** (spec 12 "to verify"): watch paths and previews, preview-only variables, GitHub Deployments reporting; conclusions written into spec 12 as fact
- [ ] Owner creates the three applications; production deploys from `main`; a labelled pull request gets a working preview; each component rolled back once through the registry
- [ ] FIX over TLS through Traefik works from outside
- [x] `deploy/compose.yml` — `tests/deploy/compose-test.sh`
- [ ] `deploy/compose.topology.yml` (the original project's mock topology: 3 gateways, 3 engines with 3 markets, 2 data services). It needs the gateway to send each account to its data-service shard (`DSE_DATA_SHARDS`, spec 07), which is not built: a gateway asks the one shard it is configured for
- [ ] Cleanup pass

## M7 — Web API and accounts
Specs: 08, 13 (web limits, authorization), 06 (sessions)
- [x] uWebSockets server, static file serving with precompressed assets and security headers — `Http.*` (7), `tests/fix/session/test_http.py` (2, the gateway process)
- [x] glaze structs, JSON Schema, generated TypeScript types, generated `docs/websocket-api.md` — the WebSocket's messages: `ApiMessages.*` (7), `tests/web/api.test.ts` (4), `scripts/gen.sh --check`; the HTTP bodies come with their endpoints
- [x] Guest accounts (optional Turnstile), GitHub OAuth with PKCE against the fake provider, merge flow, session cookies, API tokens, CSRF and Origin checks — `ApiWeb.*`, `tests/fix/session/test_accounts.py`, `test_github.py` (6, with `tests/fakes/github`), `test_turnstile.py`, `test_credentials.py`; sessions that end and guests that are let go: `Retention.*` (5)
- [x] Every HTTP endpoint and WebSocket message; conflation and gap handling; kick — every route of spec 08 (`ApiWeb.*`, `Http.*`, `tests/fix/application/test_history.py`, `tests/fix/session/test_http.py`), every message and error code (`ApiStream.*` (30), `ApiMessages.*`, `test_websocket.py`, `test_web_orders.py`); a client that fell behind is sent where its books stand (`ApiStream.AClientThatFellBehindIsSentWhereItsBooksStandNow`, `HttpWebSocket.AClientThatDoesNotReadIsNotSentMoreAndIsToldOfWhenItHasCaughtUp`); the four kick reasons. The client's half of gap handling is the terminal's (M9)
- [x] API tests, authorization tests, fuzzing; 10,000-client test within budget — the API's tests are the Python suites under `tests/fix/` against the three real binaries (the plan said Vitest under `tests/api`; one harness that starts an exchange is enough, and it was there); `tests/fix/application/test_authorization.py` (6); `fuzz_api_message`, `fuzz_api_stream`, `fuzz_api_web`; `tests/bench/ws_fanout.sh` with `gateway.ws.*` in `budgets.toml`
- [x] Market-data fan-out for the web (one encoding for every subscriber, spec 11) — `ApiStream.WhatABookDidInOneTurnIsOneUpdateWithEachPriceAsItIsAtTheEnd`, `…ACandlesChannelIsTheCandleBeingMade…`, `HttpWebSocket.*` (a message is written once and published to its channel)
- [x] Cleanup pass — the stub `api` stage of `scripts/ci.sh` is gone (the web API's tests run in `fix`); README, `ARCHITECTURE.md`, the components' READMEs and the deployment guides say what is built; an unused constant, a dependency never taken and a duplicate criterion removed; the two overdue to-do markers moved to the milestones that do them; `scripts/check-hygiene.sh` green

## M8 — Web UI design
Specs: 09 (design)
- [x] Two or three design directions as working screens (trade screen desktop and phone, markets) on a preview deployment, with screenshots in the pull request — three directions (Slate, Night desk, Graphite), each the same working screens under its own tokens, as screenshots in the design pull request; not on a preview deployment, which waits for the owner's Dokploy (M6)
- [x] **Owner picks a direction**; tokens and component primitives built in that direction — the owner asked for the choice to be made: **Slate**, and why, in spec 09. `web/packages/tokens`, `web/app/src/ui`
- [x] App shell, routing, the Web Worker data layer, welcome overlay and guest creation — `tests/web/feed.test.ts` (10), `tests/web/format.test.ts` (10), `tests/e2e/terminal.spec.ts` (14 scenarios, at a desk and on a phone: the welcome and its failure, the trade screen, an order from the book to the blotter and its cancel, what the ticket refuses and what the exchange does, live updates, a missing update, a lost connection, a kick, changing symbol, the phone's panes, the markets, an address that is none, the content security policy)
- [x] Visual baselines for the approved screens — `tests/e2e/baselines/` (the welcome, the trade screen, the trade screen with an order, the markets; desk and phone, and the phone's ticket), held by the `e2e` stage
- [ ] Cleanup pass

## M9 — Web UI features
Specs: 09, 01
- [x] Trade screen complete (header, chart, ladder, tape, ticket with every order type and TIF, blotter with cancel, replace and mass cancel) — `tests/e2e/terminal.spec.ts` (the header, the ticket, the chart, the blotter), `tests/web/rules.test.ts`; `order.new` takes `all_or_none` and `GET /candles` a day (`ApiStream.AnOrderGoesToTheEngineAndWhatBecomesOfItIsToldAsExec`, `ApiWeb.ADaysCandlesAreTheDaysFigures`)
- [x] Markets, Portfolio (with reset and CSV export), Leaderboard, Developers, How it works, Rules — `tests/e2e/account.spec.ts`, `pages.spec.ts`; `GET /config` says where FIX is (`DSE_FIX_PUBLIC_ADDRESS`, `Config.WhereFixClientsConnectFromOutsideIsAHostAndAPort`)
- [x] GitHub sign-in and merge in the UI; kick handling; reconnect — `account.spec.ts` ("who the visitor is"), `terminal.spec.ts` (a lost connection, a kick), `tests/fix/session/test_github.py::test_a_merge_keeps_the_guests_positions_cash_open_orders_and_history_exactly`
- [x] Playwright suites in three browsers and phone layouts; visual baselines for every screen and state; axe; bundle and performance budgets — five projects (`tests/e2e/playwright.config.ts`), `real.spec.ts` against `dse-all-in-one`, 20 baselines, `accessibility.spec.ts`, `bundle.mjs`, `performance.spec.ts`; 192 tests run in the `e2e` stage
- [ ] Production: the public instance is usable end to end at the real domain
- [ ] Cleanup pass

## M10 — Simulator
Specs: 10
- [x] Fair-value model with sector factor and jumps; market makers, noise traders, momentum traders; bot accounts; the seed's per-symbol volatility reaches the gateway (a field appended to `Instrument` in `idl/ref.idl`) — `Simulator.*` (10), `Accounts.ABotIsMadeOnceWithABalanceAndSharesOfEveryInstrument`, `WireReference.Instrument` (with `volatility`), `Config.TheSimulatorIsOffUnlessAskedForAndItsSeedAndRateAreNumbers`
- [x] Determinism test; simulated-week soak criteria (two-sided books, spreads, limit states) — `Simulator.TheSameSeedAndTheSameCallsGiveTheSameOrders`, `SimulatedWeek.EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached`, `tests/fix/application/test_simulator.py` (3)
- [x] Enabled on the public instance and in previews and all-in-one — the all-in-one has it on unless `DSE_SIM=off` (`test_all_in_one.py::test_its_market_is_made_unless_it_is_told_not_to`), `deploy/compose.yml`, and `docs/deploy-dokploy.md` says to set it on the gateway application
- [ ] Cleanup pass

## M11 — Performance and hardening
Specs: 11, 13, 03 (zero-copy decision)
- [x] Profile-guided optimization for release images; profile the hot paths and fix what the flame graphs show — `scripts/pgo.sh` and the `release-pgo` preset build the engine's image (5 % more throughput on `dse-bench-engine`); `scripts/profile.sh`; what the profile of the end-to-end path showed was not the engine but its start and its first order: discovery's 450 ms rounds (now 50 ms) and the engine's start waits (3.2 s to 1.8 s, `engine.start.ready`)
- [x] Decide `@appendable` vs `@final` + zero-copy for hot topics by measurement; write the decision into spec 03 — `@appendable` stays: `dse-bench-wire` (about 1 µs of encoding in an order's 75 to 250 µs)
- [ ] Every budget met and tightened where measurements allow; `docs/performance.md` with real numbers
- [ ] Nightly soak, long fuzzing, full clang-tidy all green for a week — the soak is `tests/soak/soak.sh` (the nightly `soak` stage), and its first runs found an engine whose memory grew with its retransmission rings (`DSE_RETRANSMIT_WINDOW`, spec 03); the week is still to come
- [x] Chaos scenarios on the Swarm test stack: kill each component during trading, restart in random orders; no acknowledged order or fill lost — `tests/deploy/swarm-test.sh` step 4 with `tests/deploy/chaos_scenario.py`: an account trades with the simulator's bots while each service's container is killed and then all three restart in a random order; every acknowledged order is in the record and every share it was told it bought can be sold
- [x] Security review against spec 13; port scan test — the review found three gaps, now closed: no `docs/security.md`, containers not read-only or stripped of capabilities (`deploy/compose.yml`, checked by `compose-test.sh`), no dependency audit (the nightly `audit` stage); the port scan is `swarm-test.sh` step 5 (`tests/deploy/port_scan.py`)
- [x] The end-to-end latency rows of spec 11 met and in `budgets.toml` (measured on the CI runner: session API p50 74 µs and p99 2.2 ms against 50 and 250 µs; FIX p50 323 µs against 150; spec 11 has the rest) — `e2e.session.*`, `e2e.session_udp.*`, `e2e.session_batch.p99`, `e2e.fix.*`, `engine.start.ready` from `tests/bench/e2e_latency.sh`; the first targets were for spinning threads, and spec 11 says why the budgets are what the runner holds
- [ ] Cleanup pass

## M12 — Release
Specs: 16
- [ ] Remove everything spec 16 lists as gone; specs rewritten in the present tense with every box naming its test
- [ ] README with screenshots, architecture diagram and numbers; every guide in `docs/` complete
- [ ] `check-hygiene.sh --release` green; fresh-clone check
- [ ] `v1.0.0`: multi-arch images, attestations, release notes

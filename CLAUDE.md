# Distributed Stock Exchange

Context for anyone, person or AI, who works on this code. What the exchange does for its users is in `README.md` and `docs/`; how it must behave is in `docs/spec/`; this file is the architecture, the rules, and the reasons that are not visible in the code. [`ARCHITECTURE.md`](ARCHITECTURE.md) explains in depth how what is built so far works, and grows with each milestone; [`docs/development.md`](docs/development.md) has the commands. When the code and a document disagree, fix one of them in the same change.

## 1. What it is

A FIX 4.4 stock exchange split into three independently deployable C++ services that talk over FastDDS, plus a public web trading terminal. Anyone can open the public instance, get a guest account with play money, and trade fictional stocks against other people and against simulated market makers, through the browser, a WebSocket API, or a real FIX session. The topology is configurable: any number of gateways, matching engines (each owning a set of symbols) and data services, discovered over DDS.

The pillars, used to break ties:

1. **Behaves like a real exchange.** Price-time priority, real order types and time-in-force, cancel/replace priority rules, auctions, price bands and halts, self-trade prevention, sequenced and recoverable market data. When unsure how something should work, do what a major US equities venue does and write it down in spec 05.
2. **Fast.** The matching path never allocates, never locks, never touches a string, and is measured in CI against `budgets.toml`. Efficiency beats elegance; measurement beats intuition.
3. **Never lose an acknowledged order or fill.** Every accepted input is journaled before it is acknowledged; a restarted engine replays to the identical state; every consumer detects gaps by sequence number and recovers.
4. **Correct by test, not by hope.** The engine is checked against a reference model on random order streams, every message type has round-trip and compatibility tests, every UI feature has an end-to-end test. A feature without its tests is not done.
5. **Each component deploys alone.** Any one service can be deployed or rolled back without the others: the wire contracts are backward and forward compatible, and nothing assumes the peers run the same commit.
6. **Safe to leave open to the internet.** Anonymous visitors are expected, including hostile ones. Every public input is rate-limited, size-limited and fuzzed; nothing internal is reachable from outside.

Not in scope: real money, real securities or real market data; clearing and settlement; options, futures or other asset classes; multiple currencies; Windows or macOS as a server platform; Kubernetes manifests.

## 2. Components

| Component | Binary | What it does | Spec |
|---|---|---|---|
| Matching engine | `dse-matching-engine` | Owns one or more *markets* (partitions of symbols). Sequences, journals and matches orders; runs auctions, bands and halts; publishes execution reports and market data | 04, 05 |
| Data service | `dse-data-service` | System of record: accounts and credentials, instruments and markets, executions, trades, candles, last prices. Serves reference data, history and order status; seeds engines at start | 06 |
| FIX gateway | `dse-fix-gateway` | The only public entry point: FIX 4.4 acceptor, the HTTP/WebSocket API, the web UI's static files, pre-trade risk, session leases, market-data fan-out, and the market simulator | 07, 08, 09, 10 |
| Web UI | `web/` | Preact + TypeScript terminal, built to static files the gateway serves | 09 |

The three services exchange typed messages over FastDDS (spec 03). DDS discovery uses a Discovery Server, not multicast, so it works on Docker overlay networks. Orders are routed to the engine that owns the symbol with DDS partitions named after markets, so an engine only receives its own traffic.

```
fix-gateway/       gateway sources, its Dockerfile, its README
matching-engine/   engine sources, its Dockerfile, its README
data-service/      data service sources, its Dockerfile, its README
common/            code shared by the three: config, logging, metrics, health server, time, pools (`dse_common`); the trading day's schedule (`dse_schedule`); DDS participant, topic table and gap detection (`dse_dds`)
idl/               DDS message contracts (source of truth); generated C++ under idl/generated/ is committed
web/               pnpm workspace: the web app and its generated API types
deploy/            all-in-one entrypoint, local compose topologies, Traefik example, seed data
tests/             every test, fake, fixture, benchmark and fuzz target
scripts/           ci.sh and its checks; what the workflows call
docs/              guides for users and operators
reference/original/  the pre-overhaul code, for porting only; deleted at release (spec 16)
```

One CMake project (presets in `CMakePresets.json`, dependencies through the vcpkg manifest), one pnpm workspace under `web/`. Toolchains are pinned: the compiler image in `deploy/toolchain.Dockerfile`, `vcpkg.json` baseline, `.node-version`, `packageManager`.

The three binaries share one entry point, `dse::run_service` in `common/src/service.cpp`: arguments, configuration (`common/src/config.cpp`, one table that also generates `docs/configuration.md`), logging, the health and metrics listener, and signal handling. A component adds what is its own on top; it does not grow a second `main`: it hands `run_service` a function that starts its part (`StartService`, as `dse::data::start_data_service` and `dse::engine::start_engine` do) and returns an object whose destruction stops it, and its options are rows of the same table marked as its own. A start that waits for other services (the engine's) does its waiting on a thread of its own and ends the process through `ServiceContext::stop` if it fails.

## 3. Working on it

```bash
scripts/build-toolchain.sh       # once per change of dependencies: the image everything builds in
scripts/ci.sh                    # everything CI runs, in that image; `scripts/ci.sh static unit` for some stages
cmake --preset dev && cmake --build --preset dev && ctest --preset dev   # inside the image
scripts/bench.sh                 # benchmarks; compares with budgets.toml
pnpm -C web test                 # TypeScript; scripts/e2e.sh for the browser scenarios
scripts/gen.sh                   # after changing idl/ or the web API structs: regenerates what is committed
docker compose -f deploy/compose.yml up --build   # the whole exchange locally
```

How a change goes:

1. Read the spec section for the behaviour you touch. Decide what the behaviour should be before writing code.
2. Write the test first, in `tests/`. Then make it pass.
3. `scripts/ci.sh` green, including the sanitizer and benchmark stages for engine changes.
4. Update `README.md` and `docs/` for what a user can see, the spec for behaviour, and this file for what the next developer must know. One focused pull request, squash-merged when the `ci / required` check is green.

Rules:

- **The hot path** (gateway decode → engine match → report encode) does not allocate, lock, throw, log synchronously, or use `std::string`, `std::map`, `std::function` or `shared_ptr`. Objects come from pools; ids are integers; symbols are fixed-size. `tests/bench` holds it to `budgets.toml`.
- **Determinism.** The engine's output is a pure function of its journaled input. No wall-clock reads, randomness or iteration over unordered containers inside matching; time comes from the sequencer stamp. Replay tests enforce it.
- **Contracts change only through `idl/` and `scripts/gen.sh`.** Every type is `@appendable`; fields are only added at the end, never removed or retyped, and a union never gains a branch within a topic version (older readers drop the whole sample); version 1 is what the first release ships. The compatibility job runs the previous release's binaries against the new ones (spec 03).
- **Public interfaces do not change casually:** the FIX dictionary and behaviour (spec 07), the WebSocket and REST API (spec 08), health strings, environment variables, and journal format. Golden tests hold each; changing one is a versioned, documented change.
- **Never weaken a test to make it pass** without saying why in the pull request. A flaky test is a bug until shown otherwise.
- **The look of the UI is fixed** by the visual baselines once approved (spec 09). Changing them is a design change and is called out in the pull request.
- **What an outside program does is checked against that program** (QuickFIX, FastDDS, Dokploy, Traefik, browsers) and written down in the spec with its version. "The tests pass" is a claim about the fakes.
- Never commit secrets or personal data; fixtures use `FAKE…` values and `example.com`.
- C++23, `clang-format`, `clang-tidy` (config in `.clang-tidy`, warnings are errors), `-Wall -Wextra -Werror` plus the project warning set, no exceptions across module boundaries (`std::expected` for errors). TypeScript strict, `eslint`, `prettier`, `knip`.
- `scripts/check-hygiene.sh` (in `static`) fails on debug output, to-do markers, stray or large files, committed binaries or databases, skipped tests without a reason, Actions not pinned by commit, and unexpected top-level paths.

## 4. Key decisions

- **FastDDS stays**, with a Discovery Server (unicast) instead of multicast, shared memory between processes in one container, UDP between containers. Measured cheaper than adding a broker, and it keeps any-topology configuration. Spec 03.
- **IDL is hand-written for the wire, not generated from the FIX dictionary.** The old FIX-shaped IDL carried strings and headers on every hop; internal messages are compact, integer-keyed and fixed-size. FIX exists only at the gateway edge.
- **Risk lives in the gateway**, like exchange pre-trade risk controls, and an account is active on one gateway at a time (a lease held by the data service). This keeps the order path to one hop: gateway → engine.
- **The simulator runs inside the gateway** as in-process clients using the same session API as people, so bots obey every rule and the deployment stays three services.
- **One Dokploy Application per component**, built from the same repository with its own Dockerfile and watch paths. Previews are enabled on the gateway only, and a preview runs all three components from the pull request in one container with a private DDS domain, so a preview can never touch the live exchange. Spec 12.

## 5. Outside programs (versions checked against)

Filled in as behaviour is verified: uWebSockets, SQLite, Dokploy, Traefik, Chromium/Firefox/WebKit for the UI.

- **Fast DDS 3.6.2, Fast CDR 2.3.6, fastddsgen 4.3.0** (the generator that Fast DDS release pairs with). `fastddsgen` needs `-cs` for our names, has no preprocessor of its own (we give it clang through `scripts/idl-preprocess.sh`), and needs include guards in IDL files that include each other. Generated types encode as XCDR2 through their `…PubSubType`. Fast CDR's XCDR2 decoding of a sequence of structures trusts the encoded length, and its reading of the encapsulation header trusts the padding count, which can put the end of the buffer before the read position so that decoding reads past the message (both found by the `wire_decode` fuzz target); we build it with two patches from `deploy/vcpkg-ports/fastcdr`.
- **Fast DDS 3.6.2 as used by `common/` `dse_dds`** (checked by `Dds.*`, `OrderStream.*` and `tests/deploy/discovery-test.sh`; read in its source where marked):
  - Participants in one process hand samples to each other directly, with no transport. Tests that mean to exercise a transport turn that off (`tests/fakes/dds_loopback`); otherwise a test of a lossy network loses nothing.
  - A synchronous writer fragments a sample larger than the datagram size; asynchronous publishing is not needed for that.
  - A Discovery Server client's server list can be replaced at run time with `set_qos`, and it stops pinging the servers no longer listed (source). A server announces `PARTICIPANT_TYPE` `SERVER` or `BACKUP`; that is how a client counts the servers it reaches.
  - A client created with no reachable server, or with an empty server list, starts and connects when a server appears.
  - `test_UDPv4TransportDescriptor::dropDataMessagesPercentage` counts per DATA submessage and drops the whole datagram, so a batch of retransmissions is always dropped and a reliable stream stalls; `percentageOfMessagesToDrop` drops whole datagrams and is what the tests use.
  - Fast DDS headers declare a top-level namespace `dds`; code outside namespace `dse` that says `dds::` after `using namespace dse` is ambiguous.
  - Generated unions (fastddsgen 4.3.0): a discriminator the reader does not know, followed by the branch's bytes, fails to decode; a discriminator alone decodes into a union with no branch whose `_d()` still returns the first enumerator, and whose accessors and encoding throw. Read decoded samples through `dds::Reader`, which checks `well_formed`. An unknown enumerator is just a number.
  - A writer keeps the content filters of up to 32 readers and filters for them itself (source: `reader_filters_allocation`). Its own filter class, DDS SQL, is slow: a write of an execution report cost its writer 27 µs with a plain reader and 244 µs with two filtered readers besides (release build, a laptop's virtual machine), which held an engine's publisher to four thousand reports a second and went unseen until the load generator ran. A filter class of ours (`IContentFilterFactory`, registered on every participant; the reader names it in `create_contentfilteredtopic`) that reads the field out of the encoded sample costs nothing that shows (`Dds.AGatewayIsGivenOnlyItsOwnReportsAndWhatItsFilterCostsIsSaid`).
  - `DataReaderListener::on_data_available` is called from a Fast DDS thread for each arrival; the gateway uses it to wake its one thread out of its sockets (`Participant::wake_on_data`). A listener set after a sample came is not told of that sample.
  - A Discovery Server client checks the lease of servers only; that another client is gone it learns from a server (source: `PDPClient::createParticipantProxyData`). A participant killed together with the server it runs beside stays matched in the survivors for good: their keep-all writers to its readers fill and then block on every write (seen with `dse-exec-feeder` when the data service and its embedded server were killed). So the data service is the server it hosts, one participant (`ParticipantOptions::serve`): a participant of type `SERVER` may have topics of its own, its lease is watched by every client, and an address in its own server list that is itself is left out. Engine outputs are keep-last for the case that remains (an engine or gateway lost with every server). `DomainParticipant::ignore_participant` does drop a participant (source: `RTPSParticipantImpl::ignore_participant` removes it and keeps its prefix in a set that nothing takes it out of), which is why it is not used on a guess.
  - A reader that is a whole history behind makes every write to its topic dearer, for all the topic's readers (measured: nearly twice on the CI runner, 46 µs a write against 25 µs; seven to ten times in a laptop's virtual machine, 270 µs against 30 µs; `Dds.AWriteIsNotRefusedBecauseOfAReaderThatIsAHistoryBehindButCostsMore`); the write is not refused, but now and then one takes about the writer's blocking time of 100 ms (seen under ThreadSanitizer). Consumers take at once and queue on their own side; the engine's publisher answers retransmissions in slices between live output.
  - Reliable delivery is not exactly once across a lost match. A reader that loses a writer other than by its own lease on the writer's participant (the discovery server says the participant is gone) forgets how far it had read that writer, and when the writer is matched again the samples it still holds unacknowledged are delivered a second time (source: `BaseReader::remove_persistence_guid`, `WriterProxy::clear`; seen once, as ten order requests delivered twice on a loaded machine). Consumers drop by their own sequence number (`dds::SequenceTracker`): `gateway_seq`, `stream_seq`.
  - ThreadSanitizer reports data races inside the library itself (`SharedMemTransport::send` reading a payload that `SerializedPayload_t::copy` writes or `TopicPayloadPool::release_history` frees; `EDP::valid_matching` reading proxy data that `WriterProxyData::operator=` or `ReaderProxyData::operator=` assigns; `ReaderProxy::stop` freeing what `RefCountedPointer<BaseReader>::deactivate` reads when one of several participants in a process is deleted), seen now and then in a test's own participants. Also: a writer's collection of its readers' content filters (`ReaderFilterCollection`) is updated on the discovery thread and read on the writing thread under different locks, reported for our own filter class and for the SQL one in the filter test. They are listed in `tests/tsan.supp`, by function; not reported upstream yet. The list reaches a test through the preset's `TSAN_OPTIONS`, and a service that a test starts through `tests/integration/process.cpp`, which hands the sanitizers' options on: until it did, a child had no list, and `EngineProcess.OfTwoThatStartTogetherForOneMarketOneGivesWay` failed now and then with the `EDP::valid_matching` race inside the engine it had started (the loser's exit status 66 is ThreadSanitizer's).
  - A participant being deleted can crash in Fast DDS's own type-lookup thread: `TypeLookupRequestListener::process_requests` answering a request (`TypeLookupManager::send_impl`, `WriterHistory::create_change`) locks a mutex of a builtin writer that is gone (a null pointer). Seen once, as `dse-data-service` dying with a segmentation fault on `SIGTERM` in `DataServiceProcess.MakesAccountsTellsOfTheirChangesAndKeepsThem` under ThreadSanitizer on arm64; not reproduced, not reported upstream, and nothing of ours is on the stack.
  - A Discovery Server client asks its servers for what it has yet to hear every `discoveryServer_client_syncperiod`, 450 ms by default; a new participant's first match with a peer took about 500 ms with it and about 100 ms at 50 ms, which is what `dse_dds` sets (measured by `tests/bench/e2e_latency.sh`: `e2e.session.warmup` and `engine.start.ready`).
  - Exchanges on one host need a domain of their own as well as a discovery server of their own (`DSE_DOMAIN_ID`). Seen in the engine's process tests, each with its own server on domain 0, run side by side: an engine of one test was told of the engine of another and refused to start, after a participant of the other test had been killed. Not traced in the source; a participant's ports follow from the domain and the order in which participants start on the host, so a new participant gets the ports a killed one had, to which its former peers still send. With a domain each it did not happen again in 4 runs of 64 tests.
- **uWebSockets 20.80.0 with uSockets 0.8.8** (the vcpkg baseline's; checked by `Http.*`):
  - Two apps cannot listen on one port: uSockets does not set `SO_REUSEPORT`, and the second `listen` gives a null socket. `addChildApp` does not compile: uWebSockets' `onPreOpen` handler takes four arguments and this uSockets' `us_socket_context_on_pre_open` one. `adoptSocket(fd, address bytes)` works, deferred onto the app's loop.
  - An app's destructor uses its loop: `Loop::get()->free()` comes after the app is gone, or the process crashes at exit (not under ASan, as it happened).
  - A loop with nothing to watch returns from `run()` at once; a timer keeps it.
  - `Loop::defer` is the one call that may come from another thread. `App::close()` closes every socket of the app; with the timer closed too, `run()` returns.
  - `getMethod()` is lower case; `getUrl()` is the path without the query; a handler is corked.
- **Docker 29.10 (Swarm, Compose) and Traefik 3.6** (checked by the `images` stage: `tests/deploy/swarm-test.sh`, `compose-test.sh`, `traefik-test.sh`):
  - A Swarm service update whose new task ends at once is rolled back by `--update-failure-action rollback` and the service's `UpdateStatus.State` ends as `rollback_completed`; with `start-first` the old task goes on serving meanwhile. `docker service update --detach=false` returns non-zero for it.
  - With `--update-order start-first` the old task is sent `SIGTERM` once the new one is healthy, and killed after `--stop-grace-period` (10 s by default, less than the gateway may take to drain: the gateway's services are given 15 s).
  - A long-lived TCP connection through a service's virtual address stays with the task it was made to; a new one may still be given to the old task while both run, which refuses it once its listener is closed. A client tries again.
  - A Swarm config is how a file reaches a service without a volume (`--config source=…,target=…`).
  - `docker compose up --wait` waits for the containers' health checks.
  - Traefik's file provider takes a TCP router with `HostSNI(...)` and `tls` on an entry point that also serves HTTP; it ends the TLS and passes plain bytes on. A handshake with a name no router has does not reach the service.
- **Lightweight Charts 5.3.0** (checked by `tests/e2e`, whose fixture fails a test when the browser reports an error): with `layout.attributionLogo` on (the default) it adds a `<style>` element to the page, which `style-src 'self'` refuses (the chart still draws). It is off, and the attribution is a link. Everything else it does to style goes through the CSSOM, which the policy does not concern.
- **axe-core 4.14.1** through `@axe-core/playwright` (checked by `tests/e2e/accessibility.spec.ts`): `label-content-name-mismatch` holds an `aria-label` to the visible text, so a button whose cells are figures is named by hidden text inside it; an element taken out of the flow (`position: absolute`, as `.quiet` is) is a block to the accessible name, which puts a space before what follows it ("48.72 ,"), so each spoken phrase is one hidden span. A region that scrolls needs a way in from the keyboard (`tabindex="0"`).
- **WebKit** (Playwright's, iPhone 14 at 390 × 664): a grid item whose content is taller than its row overflows onto the rows after it and takes their clicks; a pane that may be taller than the screen is `min-height: 0; overflow-y: auto`.
- **Chromium and WebKit send a `Secure` cookie over plain HTTP to `127.0.0.1`** (a potentially trustworthy origin), which is how the terminal signs in against a local exchange (checked by `tests/e2e/real.spec.ts`).
- **Playwright 1.65.2** with its Chromium, in the toolchain image (checked by `tests/e2e`): `--update-snapshots` leaves a screenshot that differs by less than the allowed ratio as it was, so a small design change keeps its old baseline; `--update-snapshots=all` writes every one. A test file outside the workspace finds `@playwright/test` through `NODE_PATH` (it is loaded as CommonJS there).
- **glaze 9.0.0** (checked by `ApiMessages.*`):
  - A `std::variant` with `tag` and `ids` in its `glz::meta` is written with the tag first and read by it; but a JSON object *without* the tag is still read, as whichever alternative its members fit, and text that is not JSON is reported as `no_matching_variant_type`. The type is therefore read by itself first.
  - With `error_on_missing_keys` a member that is not `std::optional` must be there; an empty optional is not written.
  - A read takes its buffer to end with a NUL unless `opts.null_terminated` is false, and reads past the end of one that does not (found by the fuzz targets, under ASan, on a message cut short in a `std::string_view`). Every read of ours says false.
  - `format_error(error, buffer)` quotes the buffer around the error: bytes that need not be text. No answer of the API uses it.
  - The schema marks an optional as `["T","null"]`, or `anyOf` with `{"type":"null"}` for an enumeration; `required` has only the tag; members are in alphabetical order; a type it reflects on must have linkage (not in an unnamed namespace).
- **QuickFIX (C++) 1.16.0** (checked by `FixMessages.*` and `FixServer.*`; read in its headers where marked):
  - Its acceptors serve only the sessions their settings list: `Acceptor` keeps them in a private map filled at start and has no template for others (header). `FIX::Session` can be made and driven without one: given a `Responder` for its bytes out, a function for the time, each message as text (`next`), and a call a second for its timers. It may be sent on from within its own callbacks, and must not be destroyed there.
  - A message type that the dictionary does not have is answered with a session-level reject (`373=11`), not a business reject; one the dictionary has and the application throws `UnsupportedMessageType` for gets the business reject (`380=3`). `IncorrectTagValue` thrown from `fromApp` becomes a reject naming the tag.
  - `Sessions.*` passed with a stand-in engine that answered a mass cancel with one report; the real engine names the mass cancel in the report of every order it cancels and then says it is done, and the request was forgotten at the first (found by `tests/fix`, which runs the real three). A stand-in says what its author believed.
  - The dictionary's values of a field are not checked inside a repeating group (`269=6` in a `V` passes validation), and a message's body is written in the order of its tags, a group at the place of its count; a group's own fields go in the order given to `FIX::Group`.
  - A session resends session messages as one gap fill and application messages with `43=Y`; a number below the expected one ends the session with a logout, `MsgSeqNum too low, expecting … but received …`.
  - Its messages are maps of strings and it reports by exceptions: the FIX edge allocates and catches, and the rule of the hot path holds from the session API inward. Nothing of QuickFIX's leaves `fix-gateway/`.
  - A dictionary's check of a `UTCTimestamp` refuses a thirteenth month and a twenty-fifth hour but lets the thirtieth of February by; of a quantity or price it refuses an exponent, a plus sign and a space, and lets `.5` and `5.` by.
- **QuickFIX/J 3.0.2** (with MINA 2.2.9; checked by `tests/fix/quickfixj`): an initiator made with it and its stock `FIX44.xml` accepts what the gateway sends for logon, security list, execution reports (new, replaced, cancelled, rejected, and the status reports with `584`, `911`, `912`), and logout, with validation on. `UseDataDictionary=Y` with `DataDictionary=FIX44.xml` takes the dictionary from the `quickfixj-messages-fix44` jar. The logon's `553`/`554` are set in `toAdmin`. With no SLF4J provider on the class path it says so on the error output and goes on; its session log goes to the standard output (`ScreenLogFactory` is the default of the four-argument `SocketInitiator`).
- **OpenSSL 3.6.5** (the vcpkg baseline's; checked by `TcpTls.*` and `tests/fix/session/test_tls.py`, whose client is Python's `ssl` on Debian's OpenSSL 3.5): an `SSL` on two memory BIOs never touches the socket, so its writes cannot raise `SIGPIPE` (a socket BIO writes with `write`, not `send(MSG_NOSIGNAL)`); a write to a memory BIO takes all or nothing; `SSL_write` before the handshake is over fails wanting a read. `SSL_CTX_use_PrivateKey_file` itself refuses a key that is not the loaded certificate's (`key values mismatch`), so the certificate is loaded first. With `SSL_CTX_set_min_proto_version(TLS1_2_VERSION)` a client offering only TLS 1.1 is refused (the same client is taken by `openssl s_server` at security level 0, so the refusal is ours).
- **Quill** (the version of the vcpkg baseline): the backend thread wakes every 100 µs by default (`BackendOptions::sleep_duration`), measured at 
# Distributed Stock Exchange: architecture

A FIX 4.4 stock exchange split into three independently deployable C++ services that talk over Fast DDS, with a public web trading terminal: guests trade fictional stocks with play money against each other and against simulated market makers. It must behave like a real US equities venue, never allocate, lock or touch a string on the matching path, never lose an acknowledged order, and let each service deploy alone.

**This document describes what is built.** The exchange is being built in milestones ([`docs/milestones.md`](docs/milestones.md)); the full design, including what is not built yet, is the specification in [`docs/spec/`](docs/spec/README.md), which this document links into rather than repeats. Built today (M0 to M10): the toolchain and build, the shared service runtime, the messaging layer and its contracts, the matching engine and its process, the data service, the gateway with FIX and with the web API, the web terminal, the simulator, and the images and deployment. Not built: several data-service shards behind one gateway.

The rules for changing the code are in [CLAUDE.md](CLAUDE.md); the commands in [docs/development.md](docs/development.md).

## Contents

- [The system at a glance](#the-system-at-a-glance)
- [Repository and build](#repository-and-build)
- [The toolchain image](#the-toolchain-image)
- [The service runtime](#the-service-runtime)
- [Messaging](#messaging)
- [The matching engine](#the-matching-engine)
- [Market rules](#market-rules)
- [Journal, snapshots and recovery](#journal-snapshots-and-recovery)
- [The publisher and market data](#the-publisher-and-market-data)
- [The data service](#the-data-service)
- [The gateway](#the-gateway)
- [The gateway's HTTP listener](#the-gateways-http-listener)
- [The web terminal](#the-web-terminal)
- [The simulator](#the-simulator)
- [Images and the all-in-one](#images-and-the-all-in-one)
- [Performance](#performance)
- [Testing](#testing)
- [CI](#ci)
- [Decisions](#decisions)
- [What comes next](#what-comes-next)
- [Glossary](#glossary)

## The system at a glance

```
  browser ─ WebSocket ─┐                                   ┌─ dse.exec.v1, dse.md.v1 ─▶ gateways, data service
  FIX client ─ FIX ────┤                                   │
                       ▼                                   │
              ┌─────────────────┐  dse.orders.v1   ┌───────┴──────────┐   dse.ref.v1, dse.rpc.*
              │  dse-fix-gateway│ ───────────────▶ │dse-matching-engine│ ◀──────────────────────┐
              │  (any number)   │  partition m<id> │ (owns markets;    │                        │
              └────────┬────────┘                  │  any number)      │                ┌───────┴────────┐
                       │      dse.rpc.*, dse.account.v1                 │                │dse-data-service│
                       └──────────────────────────────────────────────────────────────▶ │ system of      │
                                                   Fast DDS, Discovery Server (unicast)  │ record; embeds │
                                                                                          │ the discovery  │
                                                                                          │ server         │
                                                                                          └────────────────┘
```

- **Matching engine** (`dse-matching-engine`): owns one or more *markets* (partitions of symbols). It sequences, journals and matches orders; runs auctions, bands and halts; publishes execution reports and market data. Spec 04, 05.
- **Data service** (`dse-data-service`): the system of record (accounts, instruments, executions, trades, candles); seeds engines at start. Spec 06.
- **FIX gateway** (`dse-fix-gateway`): the only public entry point (FIX 4.4, HTTP and WebSocket, the web UI's files, pre-trade risk, the market simulator). Spec 07–10.
- Orders reach only the engine that owns their symbol: **DDS partitions are named after markets**, so an engine receives only its own traffic. Discovery goes through a **Discovery Server**, not multicast, so it works on Docker overlay networks.

**Tech stack:** C++23 (clang, `-Wall -Wextra -Werror`, clang-tidy as errors), CMake with presets, vcpkg (pinned baseline, overlay ports), Fast DDS 3.6.2 and Fast CDR 2.3.6 with `fastddsgen` 4.3.0, quill for logging, GoogleTest, libFuzzer; Preact, Vite and TypeScript for `web/`; Docker for the toolchain and images.

## Repository and build

| Path              | What                                                                                                           |
| ----------------- | -------------------------------------------------------------------------------------------------------------- |
| `matching-engine/`| `dse_engine` (the matching library: `types`, `bitmap`, `book`, `market`, `bands`, `schedule`, `sequencer`, `journal`, `recovery`, `snapshot`, `publisher`, `view`, `outputs`, `wire`) and the binary |
| `common/`         | `dse_common` (config, logging, metrics, health server, HTTP, sockets, `run_service`) and `dse_dds` (participant, topic table, gap detection) |
| `idl/`            | The DDS contracts; generated C++ in `idl/generated/` is committed                                              |
| `data-service/`, `fix-gateway/` | The two other binaries: start, configuration, health                                              |
| `web/`            | The pnpm workspace for the terminal (skeleton)                                                                 |
| `deploy/`         | `toolchain.Dockerfile`, `toolchain.ref`, vcpkg overlay ports                                                   |
| `tests/`          | Every test, fake, fixture, benchmark and fuzz target                                                           |
| `reference/original/` | The pre-overhaul code, for porting only; deleted at release                                                |

**Presets** (`CMakePresets.json`): `dev` (optimized, assertions, debug info: the everyday build), `debug`, `release` (`-O3`, link-time optimization: what images ship), `asan` (AddressSanitizer + UBSan), `tsan`, and `fuzz` (libFuzzer targets only). Sanitizer findings abort, so they fail the test that hit them.

## The toolchain image

Everything compiles inside one image, `deploy/toolchain.Dockerfile`: the compiler, CMake, vcpkg with every dependency prebuilt from the pinned baseline (Fast DDS from overlay ports carrying two security patches, below), Node and pnpm. Its tag is a **hash of its inputs** (`scripts/build-toolchain.sh --print-hash`: the Dockerfile, the vcpkg manifest and configuration, the overlay ports, the Node, pnpm and vcpkg versions), so the same inputs always name the same image.

- `scripts/ci.sh` runs every stage inside it, starting the container itself from a plain checkout; Docker is the only thing a machine needs. It uses a locally built `dse-toolchain:<hash>` if there is one, otherwise the image `deploy/toolchain.ref` pins.
- `.github/workflows/toolchain.yml` runs when an input changes: if no image for the new hash is published, it builds it natively on an amd64 and an arm64 runner, publishes a multi-architecture image to GHCR, and **commits the new pin** (`image:<hash>@sha256:<digest>`) to the branch. A push with the workflow's token starts no workflow, so it then starts CI on the new commit itself.
- `static` runs `build-toolchain.sh --check-ref`, so a pin that doesn't match the inputs fails CI: the build can never silently use an image made from other inputs.

## The service runtime

All three binaries share one entry point, `dse::run_service` (`common/src/service.cpp`): arguments, configuration, logging, the health and metrics listener, and signal handling. A component adds only what is its own.

- **Configuration** (`common/src/config.cpp`) is one table of every environment variable, which also **generates `docs/configuration.md`** (a test fails when the committed file differs). Validation reports **every** error at once and exits with status 2.
- **Health and metrics**: an HTTP listener serves `/health` (stable health strings, held by golden tests: they are an interface) and `/metrics`. Each binary has a `healthcheck` subcommand for Docker's `HEALTHCHECK`.
- `SIGTERM` stops a service cleanly. A component that cannot start says why and with which exit status (`ServiceFailure`: 1, or 2 when its configuration cannot be right), and one that cannot go on once it runs ends the process the same way through `ServiceStop`.
- **The log** is written by Quill's thread, which is told to look for messages every 25 ms: its default of 100 µs was 6 % of a processor in a service with nothing to say.

## Messaging

The full design is spec 03; what is built:

- **Contracts in `idl/`** are the source of truth. `scripts/gen.sh` runs a pinned `fastddsgen` and writes `idl/generated/` (committed; CI fails if regeneration changes anything). Every type is `@appendable` (the script refuses one that isn't); fields are only added at the end, never removed or retyped; a union never gains a branch within a topic version, because a reader that doesn't know the branch drops the whole sample. Encoding is XCDR2.
- **Wire design**: integers for everything compared or summed (prices in ticks of 1/10,000 dollar as `int64`, quantities in shares), fixed-size symbols, bounded text, no floating point. Messages whose relative order matters share one topic: new, cancel, replace and mass cancel are one union on `dse.orders.v1`, because DDS orders samples per writer and topic, and a cancel must never overtake its order (`OrderStream.ACancelNeverOvertakesItsOrder`, on real Fast DDS over a lossy loopback).
- **`dse_dds`** (`common/`): `topics.hpp` is the topic table (names, QoS, partitions); `participant.hpp` makes the participant, the embedded discovery server and typed writers and readers **only from that table**; `sequence.hpp` detects gaps by sequence number. Discovery Server clients resolve DNS names, re-resolve every second once a server is lost (so a replaced Swarm task is found again), look up `tasks.<service>` first in a Swarm, and announce only the interfaces that route to the discovery server. Shared memory within a host, UDP between containers, optional TCP. A gateway's reader of execution reports carries a content filter on its `gateway_id`, applied at the writer.
- **Hostile input**: two bugs in Fast CDR 2.3.6 (a sequence sized from its encoded length before checking it, and a padding count that can put the buffer's end before the read position) were found by the `wire_decode` fuzz target and are patched in the overlay port. A `Reader` hands out only samples whose unions are well formed (`well_formed`), and a writer refuses to send one.

## The matching engine

The library `dse_engine` (`matching-engine/include/dse/engine/`) knows nothing of messaging or the clock; spec 04 describes it fully. The parts that make it fast:

**Threads and rings** (spec 04 "Threads and data flow"): DDS listener → SPSC ring → sequencer/journal → SPSC ring → engine thread → SPSC ring → publisher → DDS. **One engine thread owns a set of markets**, so a market's books are touched by exactly one thread and matching takes no locks. Rings are bounded single-producer single-consumer arrays of fixed-size records, allocated once, with the two positions on cache lines of their own. Back-pressure is explicit: a full input ring rejects new orders with `exchange busy` rather than block DDS. The idle strategy (`spin`, `adaptive`, `park`) lets an idle engine on a shared server cost nothing, or busy-poll on a dedicated core. **Timers are inputs**: session times, band windows, halt and GTD expiries are stamped by the sequencer, journaled and replayed like orders.

**Book** (`book.hpp`), per symbol:

- **Price ladder**: each side a dense array of price levels (the *window*, 4,096 levels by default) indexed by the price's position on the instrument's tick grid, centred on the reference price and re-centred at the end of a trading day. Prices outside the window live in sorted overflow lists.
- **Occupancy bitmap** per side, one bit per level plus a summary bit per 64 levels; the next occupied level is found in the level's word, then its summary word, then by scanning summary words with a scalar, AVX2 (x86-64) or NEON (arm64) kernel picked at start. SSE2 was measured slower than scalar on the CI runner and dropped.
- **Levels**: aggregate quantity, order count, and an intrusive doubly linked FIFO.
- **Orders** live in a pool of 128-byte records (what a sweep reads is in the first cache line), indexed by 32-bit handles: no heap allocation per order. The pool and its indexes are mapped at start as zeroed address space (`zeroed.hpp`) and a page becomes memory when an order first lands in it; a released order is the next one used, and one never used is taken only when there is none, so the engine holds the memory of its busiest moment and not of its limit (it held 144 MB for each million orders of room, used or not, until this was measured).
- **Indexes**: open-addressing hash tables of handles (half full at most, linear probing, deletion by shifting back) by exchange id, by gateway order id, and by account (a ring of the account's orders, for mass cancel). Ids count up and open orders are mostly recent, so the id tables hash by the number itself: open orders sit side by side, measured at 1.5× the throughput and half the median latency of a scattering hash.
- **Prefetching**: while a sweep reports one fill it asks the processor for the next resting order and the index slots and ring neighbours it will touch. Measured with two related changes: p99 from about 700 ns to about 500 ns.
- Stop orders wait on ladders keyed by stop price; all-or-none orders rest in their FIFO and are passed over by a sweep that can't fill them.

**Order identity**: an exchange order id is the market id in the high 16 bits and a per-market counter below, so ids are unique across engines and stable across replay.

## Market rules

`market.hpp` implements spec 05, modelled on a major US equities venue: price-time priority; limit, market, stop and stop-limit orders; IOC, FOK, Day, GTC, GTD and the auction time-in-forces; cancel and replace with the real priority rules (a replace keeps priority only when it reduces quantity at the same price); self-trade prevention in four modes; fixed rejection reasons. **The trading day** is a schedule (compressed, or real with a holiday calendar) of phases, with **opening and closing crosses** and their tie-breaks and indicative messages. **Price bands** follow Limit Up–Limit Down on a single venue: a reference price, tiers, doubling at the open and close, re-pricing, market-order collars, limit state, five-minute pauses that end in a reopening cross, and administrative halts. Operator commands (halt, resume, band changes, cancel an account's orders, end the day early) are journaled inputs like orders.

**Correct by test**: a **reference model** matcher (`tests/engine/model`), written for clarity rather than speed, runs beside the engine on random order streams across every phase (`Differential.EngineAndModelAgreeOnRandomStreams`); minimized failing streams are kept as regressions. The rule tables in `tests/engine/rules/*.toml` (95 cases in seven tables) give both an input and the exact outputs spec 05 requires. After every input, the market data published so far must rebuild the engine's own book.

**The process** (`process.hpp`, spec 04 "The process") is what `dse-matching-engine` adds to the library, handed to `run_service` as its start function:

- **It starts from the data service.** It has no copy of the markets: it waits on `dse.ref.v1` for the markets of `DSE_MARKETS` and all their instruments, checks that no other engine owns one of them (`dse.engine.v1`: it announces its claim, listens for 1.5 s, and exits with status 2 if a running engine has the market), and in an empty data directory asks for the last prices and writes what its markets then are as snapshot 0. Every later start is snapshot plus journal, never the prices of the day.
- **Four kinds of thread.** The listener takes order requests off DDS (one reader over the partitions of its markets), drops what it has seen by `gateway_seq`, and answers `exchange busy` when the ring to the sequencer is full. The sequencer journals. The matching threads (`DSE_ENGINE_THREADS`; the markets are dealt to them in turn) match. The publisher numbers and writes the outputs, publishes book snapshots, answers retransmission requests, and says `EngineStatus` once a second.
- **Sleeping without losing a wake** (`idle.hpp`). A thread announces its sleep, looks once more, then sleeps on a futex; whoever gives it work looks for the announcement after the work is there. With a full barrier on each side one of the two sees the other, so sleeps can be long (the sequencer's lasts until its next timer). An idle engine with three markets uses under 1 % of a processor, which `budgets.toml` holds it to (`engine.idle.cpu`).
- **A snapshot while it runs** is taken by the sequencer's thread at a moment it makes still: it hands on what it stamped and stops taking inputs, each matching thread reports when it has matched everything, then the publisher when it has numbered everything. The file holds the markets, the waiting timers and the numbers the outputs have reached, so a restart from it continues every stream where it was.

## Journal, snapshots and recovery

"Never lose an acknowledged order" is held here (spec 04 "Sequencer and journal"):

- The sequencer is the **only place that reads the clock**. Every input gets an `input_seq` and a session timestamp; the engine's output is a pure function of its journaled input.
- The journal is append-only 128-byte records (CRC32C with the processor's instructions, a magic number, the market, `journal_seq`, the input as in memory) in 256 MB segment files allocated whole, written with `pwrite` from one buffer.
- **Group commit**: each turn, everything that has arrived (up to 4,096 records) is written and made durable with one `fdatasync`. **An input reaches its market's thread only after its batch is durable**, so nothing can be reported for an input that isn't in the journal.
- **Snapshots** at the close of every market's trading day (and every 5,000,000 records, `DSE_SNAPSHOT_RECORDS`) hold every market's counters, phase, bands, pauses and open orders in queue order, and the waiting timers, written under a temporary name, synced and renamed. The two newest are kept; older journal segments are deleted.
- **Recovery** loads the newest valid snapshot and replays the journal after it, checking `journal_seq` and `input_seq` continuity. A torn final batch (none of which was acknowledged) is wiped; a bad record with intact records a batch further on means durable data was damaged, and start-up stops naming the file and offset.
- **Replay is exact**: the same outputs one for one, and a state that saves to the same bytes (`tests/engine/replay`). A kill -9 loop (`JournalRecovery.AfterEveryKillTheJournalHoldsAllThatWasSaidToBeDurable`) holds the durability claim against a real process.

## The publisher and market data

The engine thread puts outputs on a ring to the publisher and never drops one. The publisher numbers them (`market_seq`), keeps recent ones for retransmission (`Outbox`, memory touched only as it fills), converts them to wire types with reused objects (publishing allocates nothing), and writes them. The order of outputs is specified: a fill is the resting report, the incoming report and the trade print; a level update follows the event that changed it; statistics come last; triggered stops follow.

A consumer that missed outputs asks for them again, and the publisher answers from the `Outbox` **64 messages to a turn**, publishing what is new first each turn, so that one consumer far behind does not delay the others.

The publisher also keeps its own **view** of each book, built only from the market data it publishes (`view.hpp`), and writes **book snapshots** from that view: every symbol once per interval, spread across it. Because snapshots come from the published stream, not the matching thread, a snapshot and the stream can't disagree (`Publisher.ASnapshotAndTheUpdatesAfterItAreTheBookOfAConsumerThatSawEveryUpdate`).

## The data service

`dse-data-service` is the system of record (spec 06). What is built:

- **Storage** (`dse_data`, `data-service/include/dse/data/`). SQLite in WAL mode behind `Database` (errors as `std::expected`, transactions that join an open one). **Migrations** are the files of `data-service/migrations/`, built into the binary by a CMake script and applied in one transaction at start; a migration is taken to be additive unless its first lines say `-- runs-with: N`, and a binary that finds the database ahead of it starts only if everything added since allows its schema. The **store** gives one thread the writer's connection and commits queued writes in batches (50 ms or 10,000 rows), with a transaction of its own for a write someone waits for, and lends read-only connections to readers.
- **The seed** (`deploy/seed/*.toml`) is the markets and instruments an empty database starts with: 3 markets and 24 invented companies, validated as a whole with every mistake reported at once.
- **The process** (`service.cpp`) opens or creates the database, seeds it if it has no reference data, is itself the discovery server when it is to host one (its one participant is of the server kind, so that the others, who watch a server's lease and nobody else's, notice when it is gone), publishes every market and instrument on `dse.ref.v1` (keyed, kept for late joiners), answers requests on `dse.rpc.request.v1` in its shard's partition (the prices an engine starts from, accounts and their changes, credentials, leases, history in pages, the leaderboard), and records the engines' output.
- **The ledger** (`ledger.hpp`) is what is kept of that output: every execution report, each order's latest state, every print, last prices, and the balances and positions that follow from the trades. A market's reports are applied in the order of `report_seq` (their number among all the market's reports, whatever gateway they went to), each once, the report and its effects in one transaction. Balances and positions are derived: `dse-data-service rebuild` checks them against the executions and makes them again.
- **The recorder** (`recorder.hpp`) follows each market's reports and market data, keeps aside what arrives ahead of something missing, and asks the engine for the missing range; it also asks for whatever follows what it has when it starts and every few seconds. Killed six times under a thousand trades a second, the service ends with every report exactly once (`DataServiceRecovery.KilledAgainAndAgainUnderLoadItKeepsEveryExecutionExactlyOnce`).

Two things about messaging came out of building it and are in spec 03: an engine's outputs are keep-last, so that its publisher never waits for a reader; and a participant that dies together with its discovery server is never announced as gone, which is why the data service is the server it hosts.

- **Accounts** (`accounts.hpp`). Guests, GitHub sign-in, reset and merge are one request, `ACCOUNT_CHANGE`, each with a key chosen by its asker: the change and the key commit together, so a request asked again is answered and not repeated. Nothing is ever rewritten to make a change: a **reset** is rows of `adjustments`, and a **merge** points the guest at the GitHub account (`merged_into`), after which the guest's starting balance, executions and adjustments count for that account. Balances and positions therefore stay a sum over rows that only grow, and `rebuild` can always make them again. What gateways must know goes out as `AccountEvent`, written with the change and published after its commit.

- **Leases** (`leases.hpp`) are what makes risk in the gateway correct: one gateway at a time takes an account's orders. A lease is 15 s, renewed every 5; one that another gateway has asked for is not renewed, so the handover needs no cooperation from the holder, only time. `LEASE_KICK` makes it immediate when the holder hears it.
- **Credentials** (`credentials.hpp`). The gateway makes the secret and shows it once; the data service keeps an argon2id hash of a FIX password and the SHA-256 of a token. Verifying a password is slow on purpose, so a verified one is remembered for a minute by its hash, in memory.

- **Candles and history** (`ledger.hpp`, `history.hpp`). A print updates its four candles and its day's statistics in the transaction that records it, so they are never behind and never count a print twice. Which trading day a print is in comes from the market's schedule, with the engine's own code: the schedule lives in `common/` (`dse_schedule`) for that. History is read newest first with cursors that name a row, not an offset, so pages hold still while new rows arrive.

- **Retention** (`retention.hpp`): once an hour (first a minute after the start) the writer lets go of what the exchange no longer keeps: a session unused for 90 days is revoked; a guest with nothing newer than `DSE_GUEST_IDLE_DAYS` (no order open, no gateway holding it, not the kept half of a merge) goes with everything that names it; prints and candles older than `DSE_RETENTION_DAYS` go, one-second candles after a week. A guest's activity is the time of its executions as the engine stamped them, so the pass reads no clock but the one it is handed.
- **Leaderboard** (`leaderboard.hpp`): one SQL statement over balances, positions and last prices every 10 s, written to a table that requests read. The day's return is measured from a mark taken at the first working-out of the trading day.

## The gateway

`dse-fix-gateway` is the only way in (specs 07 and 08), over FIX and over the web API. **One thread, the core,** does everything that touches sessions, orders and market data (`process.cpp`); the HTTP listener's threads and the one that asks GitHub and Turnstile only hand it things (below): each turn it gives the FIX server the time, takes what the clients' sockets have, then what DDS has, and hands both to the same single-threaded sessions, so nothing in the gateway's core is locked. It sleeps in its sockets (`epoll`) and is woken by a client's bytes or, through an `eventfd`, by Fast DDS when anything has arrived on any of its readers (`Connection::wake`, `Participant::wake_on_data`); a turn that found something looks once more before it sleeps. Idle, it takes 1 % of a processor (it was 2.3 % while it polled). Told to stop, the same thread **drains** (spec 12) before it ends: it closes the listener, logs every FIX client out with `gateway restarting`, and goes on turning until they are gone and their leases released, eight seconds at most; the DDS readers are destroyed before the sockets, because Fast DDS wakes the sockets from a thread of its own for as long as a reader lives. **TCP** (`tcp.hpp`): an epoll listener; what a client does not take piles up to a megabyte and then it is let go; a connection being closed is first given what was sent to it, its own end shut, and a second to close its end, because closing a socket that has unread input would reset it and lose the logout just written. **TLS** is in the same file and changes nothing above it: given a certificate, each connection has an OpenSSL state that reads and writes memory, never the socket; what comes off the socket is fed to it and what it decrypts is what the owner is told, and what the owner sends is encrypted into the same buffer the socket is written from, so the pile-up limit, the flush and the lingering close are one code path with TLS and without. What is sent before the handshake is over waits, unencrypted and on our side, until it is. The core every way in shares (`dse_gateway`, `fix-gateway/include/dse/gateway/`):

- **Pre-trade risk** (`risk.hpp`). The gateway holds each account it has the lease of: cash, shares, and what every open order sets aside of them. An order is set aside for before it goes to the engine, so the engine never holds an order its account cannot pay for; a fill, a cancel or the engine's rejection frees it. The subtle case is a replacement on its way to the engine, during which the order can still fill on its old terms: it sets aside the worst of both outcomes. A property test drives random orders, fills, cancels and replacements against plain arithmetic.
- **FIX sessions** (`fix_server.hpp`, `fix::Server`): bytes in, bytes out, single-threaded like the sessions it sits on. QuickFIX's acceptors cannot take a client they were not configured with, so a connection is ours until it has logged on: the logon is held while the data service checks the credential and the account's session opens, and then a QuickFIX `Session` is made and given it. That session does the FIX session layer; its application messages become requests of the session API, numbered by the server, which keeps for each `ClOrdID` of an open order or unanswered request what a report about it must say. A link that is over is closed and forgotten at the end of the call in hand, never from within QuickFIX's callbacks.
- **Market data over FIX** (`fix_market_data.hpp`): a subscription keeps what its client was last sent of each book it watches, down to its depth, and an update is the difference between that and the book now. That one mechanism is the incremental refresh, the conflation for a client that does not keep up (nothing is queued for it but its trades; when it has caught up it is told the difference once), and the recovery when a book is made anew. The server is the books' listener and tells each watcher as an update comes.
- **FIX messages** (`fix_messages.hpp`, library `dse_gateway_fix`): FIX exists only here. A `D`, `F`, `G` or `q` that QuickFIX has checked against the dictionary (`fix-gateway/spec/FIX44.xml`, trimmed to what the exchange has and compiled into the binary) becomes the request a web connection would make, or a fault saying how to answer; an execution report becomes an `8`, a `9` or an `r`. Prices and quantities are read digit by digit, never through floating point.
- **Sessions** (`sessions.hpp`): the one interface a FIX session, a web connection and a simulated trader all go through. It takes an account's lease and loads the account when its first session opens, checks every order (rate, risk), sends it to the engine under an id of the gateway's own, and applies every execution report to the account before passing it on. It is a single-threaded state machine driven by calls (`submit`, `on_report`, `on_reply`, `tick`) with the engine and the data service behind an interface, so the tests drive it with stand-ins and a clock of their own. An order belongs to one gateway at a time in the engine, which sends its reports there; a gateway that loads an account with orders open tells their engines that they are its own now, so that a restart or a takeover does not leave their fills unheard.
- **The books** (`books.hpp`): every symbol's book as the engine has it, from a snapshot and the market-data stream since. `dds::Follower` (in `common/`, for any stream) puts a market's updates in order through their gaps; `Books` holds a symbol's updates until a snapshot that is not older than where the stream was joined makes the book whole, and makes the market's books anew when updates are lost for good. Sides are sorted vectors, best price first. Each later snapshot taken at the update the stream is at is compared with the book, so a wrong book would be counted, not served.
- **On DDS** (`connection.hpp`): `Connection` is the sessions' `Ports` made of Fast DDS readers and writers, one set per market as the reference data tells of them. Both of a market's streams go through a `dds::Follower` before anything acts on them: the market data into the books, the gateway's own execution reports into the sessions. `poll` takes what has arrived and hands it to the sessions; a test turns two of them against the real engine and data service.
- **Rate limits** (`rate_limit.hpp`): a token bucket per session.
- **The words of a refusal** (`reasons.hpp`): one fixed text per reason, the same over FIX and the web.

## The gateway's HTTP listener

`http.cpp` is the only file that sees uWebSockets (spec 08). `HttpServer::start` opens the listening socket itself, reads the terminal's files into memory, and starts `DSE_HTTP_THREADS` threads, each with a uWebSockets app and event loop of its own and the same routes; one more thread only accepts, and gives each connection to a loop in turn. A handler runs on its loop's thread and touches nothing that another thread writes: the files are read-only after the start, and the status is the process's `HealthState`, which is made for that. Stopping is the reverse: the listener is shut, then each loop is asked, from its own thread, to close what it has. What every client is told the same goes from the core to the loops as whole documents: the gateway's thread writes the markets and the instruments as JSON twice a second and, when one has changed, swaps it in (`HttpServer::publish`, an atomic shared pointer for each path), so a request for them never waits for the core and the core never waits for a request. A request about an account does need the core: the listener's thread reads its body and puts it, with a function that answers it, in an inbox under a mutex, and wakes the gateway's thread as a client's bytes or Fast DDS would; that thread gives it to `api::WebApi`, which is single-threaded like everything else in the core, asks the data service what it must, and calls the function when it knows, which carries the answer back to the request's own event loop (`Loop::defer`). The accounts' rules (who a cookie or a token is, CSRF, how many guests an address may make) are in `WebApi` and tested there without a socket. The history endpoints (candles, prints, an account's orders and executions, the leaderboard) are the same shape with nothing of their own: a query is read, one question is put to the data service, and its page is written as the endpoint's struct (`api/history.cpp`); the gateway keeps no history. An execution report is written the same way wherever it goes out as JSON (`exec_of`), on the WebSocket and in these pages.

**Who is running** is known from DDS alone. An engine has always said which markets it owns on `dse.engine.v1`; a gateway and a data service now say that they are there, how they are and how much they have done on `dse.node.v1` (`dds::NodeAnnouncer`, once a second, keyed by an id made at start, transient-local so that a newcomer hears everyone at once). A gateway keeps what it last heard of each and when, works a rate out of two successive counts, and publishes the list as `GET /api/v1/topology` beside the markets and the instruments. Nothing asks anything of anyone for it, and a program that stops being heard drops off the list by itself.

**Sign-in with GitHub** is the one thing the gateway asks of a server outside the exchange. `fetch.cpp` is a small HTTP/1.1 client (OpenSSL for TLS, non-blocking sockets held to one deadline for the whole request) with one thread that sends requests one after another; `WebApi` sees it as `Fetch`, an interface a test stands in for, and the process hands each answer to the gateway's thread through the same inbox as a browser's request, so the sign-in's steps (the code for a token, the token for a user, the user for an account, the account for a session) are a chain of continuations on the one thread like every other request. Nothing about a sign-in under way is kept in the gateway: the `state` and the PKCE verifier travel in a signed cookie, so a callback may arrive at another gateway than the one that began it.

The **WebSocket** is split the same way. The listener (`http.cpp`) has the connections: each lives on one event loop, which keeps who is subscribed to which topic in lists of its own (uWebSockets' topics would not say when a message missed a connection that had no room for it); what happens on a connection is handed to the core like a request, and the core's `send`, `subscribe` and `broadcast` are deferred onto the loops, in order. The core (`api/stream.cpp`, `WebSocketApi`) has what the connections mean: it listens to the books beside the FIX server, writes each change once as the contract's JSON, numbers a symbol's book updates, and broadcasts. A subscriber gets the book as it stands and is then subscribed, both through the same ordered path, which is what makes the snapshot and the updates that follow it fit. Level changes are not sent as they come: the core keeps what each book did until the gateway's thread has taken everything that had arrived (`flush`, once a turn) and then sends each book's changes as one message, a price once; under a burst that is one message a book instead of one a change, with nothing a client could tell apart from having read them all. The candle each symbol's prints are making is kept the same way and sent once a turn to whoever follows it.

**A browser's session is an API token in a signed cookie.** Making a guest or signing in makes a token at the data service (labelled `session`, so that no list shows it) and sets `dse_session` to the token and an HMAC of it under `DSE_SESSION_SECRET`: a cookie the exchange did not sign is refused without asking the data service, and gateways that share the secret take each other's. Whose a request is comes from that credential alone, a cookie's or a bearer token's; no request names an account. A cookie is believed only from the exchange's own pages: an `Origin` that is listed, or, with none listed, the origin of the address the request was sent to (`origin_allowed`).

A connection whose upgrade request showed a session cookie or an API token is also a **session of its account**, opened at the same `Sessions` a FIX logon opens one at, as kind `web` or `guest`: `WebSocketApi` asks the data service whose the credential is and what kind of account it has, opens the session, and from `ready` on turns `order.*` messages into the session API's calls and the session's execution reports into `exec`. It keeps, per connection, what `fix::Server` keeps per FIX session: the client's names for its orders against the numbers `Sessions` knows them by. Nothing about risk, leases or rates is decided there. The `account` message is read out of the account's `AccountRisk` after every report the connection is given, and sent when it is not what was last sent. What a client sends about its account before the data service has answered waits (sixteen messages at most), so a client need not know when it has been recognised. `Sessions` ending the session (the lease taken by another gateway, the account merged, the rate exceeded) becomes `kick` and a close; the gateway draining becomes `kick` with `reconnect`.

## The web terminal

`web/` is a pnpm workspace: `packages/api` (the API's types, generated), `packages/tokens` (the design tokens, one CSS file) and `app` (Preact, signals, Vite). It is built to static files, each text file with Brotli and gzip variants beside it (a small Vite plugin), which the gateway's image carries and the gateway serves; it uses the public API of spec 08 and nothing else.

**Two threads.** A worker (`data/worker.ts`) holds the WebSocket. Its logic is `data/feed.ts`, which takes the exchange's messages and gives frames and knows nothing of sockets or timers: it keeps each book from its snapshot and numbered updates, gives a book up and subscribes again when a number is missing, reconciles the channels the page wants with those it has, and collects what changed. The worker posts a frame at most every 16 ms; the page (`data/store.ts`) queues frames and applies them in an animation frame inside one `batch`, into signals that the screens read. So a screen redraws at most once a frame however fast the market is, and the thread that draws never parses a message. A request (an order, a cancel) is a promise that the frame with its `ack` or `error` settles.

**Screens are functions of signals.** The address bar is a signal (`router.ts`), the routes a table. A screen says which channels it needs while it is shown (`want`, which returns the function that stops wanting). Prices stay the decimal strings the exchange sent until they are drawn (`format.ts`).

**The look is the tokens.** `packages/tokens/src/tokens.css` names every colour, size, width and gap; components are CSS modules that use only those names. The direction and why it was chosen are in spec 09.

**Tested** by Vitest for what is pure (`tests/web`: the feed, the figures, the routes, the ticket's rules) and by Playwright for the rest (`tests/e2e`), in Chromium, Firefox and WebKit at a desk and as phones: against `tests/fakes/exchange`, a small real server that serves the built terminal with the gateway's headers and speaks the API with a market that never changes (its screenshots are the approved look), and against `dse-all-in-one` for what only the whole shows. Every screen is checked by axe; the first visit's JavaScript is held to 150 KB and the trade screen to its paint and frame budgets with the processor slowed.

**Screens**: trade (`screens/trade`: header with the search and the session's clock, ticket, chart, book, tape, blotter), markets, portfolio, leaderboard, and the reading pages (`screens/developers`: Developers, How it works, Rules). The ticket's knowledge of spec 05 is `rules.ts`, a courtesy that saves a round trip: the exchange decides.


## The simulator

`dse_gateway_sim` (`fix-gateway/include/dse/gateway/sim/simulator.hpp`) is the model and the bots, and knows nothing else: it is told the time, what each symbol shows (best bid and offer, last price, bands, limit state, phase) and what became of its orders, and it says what to send through a `Desk`. Its randomness is its own split of a 64-bit Mersenne twister from the seed, so the same seed and the same calls give the same orders on any machine (`Simulator.TheSameSeedAndTheSameCallsGiveTheSameOrders`).

In a gateway, `dse_gateway_bots` (`sim::Bots`) is the desk: on the core thread, it asks the data service for the five bots' accounts (`CREATE_BOT`), opens a session of kind `bot` for each (its own rate tier, the same risk checks as anyone), and then each turn shows the simulator the gateway's books and lets it think ten times a second. A report of a bot's order becomes the simulator's event; a session that ends (the lease went elsewhere, the gateway drains) stops the bots and starts them again five seconds later. Their orders are cancelled when their sessions end.

In the simulated-week test the desk is the matching engine itself, in process, with a `MarketView` of its outputs for what the bots are shown: five compressed days of six symbols in about a second and a half.

The numbers and the decisions are in spec 10.

## Images and the all-in-one

Each component has a Dockerfile of its own (spec 12) that builds the `release` preset in the pinned toolchain image and copies one program into Debian with `tini` and a user that is not root; the program's `healthcheck` subcommand is the container's health check. `scripts/check-image.sh` (the `images` stage) builds the three and holds them to that, and to the size budgets.

The gateway's image holds all three programs and **`dse-all-in-one`** (`deploy/all-in-one/all_in_one.cpp`), its entry point. It is a supervisor and nothing else: no code of the services, no DDS, no configuration table. It picks a DDS domain at random and a free loopback port for discovery, starts the three with an environment that makes them an exchange of their own on loopback, and waits in `sigwait` for a signal or a child's end; whichever comes, the rest are stopped, and its exit status says whether that was asked for. With `DSE_MODE=gateway` it `exec`s the gateway and is gone. That one image is the gateway of a deployment, a preview of a pull request, and the exchange of someone who only has `docker run`.

## Performance

`budgets.toml` holds the numbers; `scripts/bench.sh` runs the benchmarks (`dse-bench-engine`, `dse-bench-bitmap`, and through the three real binaries `tests/bench/e2e_latency.sh`, `idle_memory.sh` and `ws_fanout.sh`) and the `budgets` stage fails when one is exceeded. The rows cover the engine's latency per operation, throughput in process without and with the journal, and replay speed; orders end to end through a gateway; each service's idle memory; and the gateway with 10,000 WebSocket clients on a book (`gateway.ws.*`: memory, and the time for one update to reach all of them). The hot path (gateway decode → engine match → report encode) does not allocate, lock, throw, log synchronously, or use `std::string`, `std::map`, `std::function` or `shared_ptr`; a no-allocation check holds it.

## Testing

| Layer          | Where                                                     | What it proves                                                                                   |
| -------------- | --------------------------------------------------------- | ------------------------------------------------------------------------------------------------ |
| Unit           | `tests/unit/` (GoogleTest, label `unit`)                  | Config, health strings, HTTP, metrics, sockets, the topic table, wire round trips and 37 golden CDR samples, the engine's data structures |
| Engine         | `tests/engine/`                                           | The rule tables, the differential test against the model, the journal, replay, the sequencer      |
| Property       | `tests/property/`                                         | A cancel never overtakes its order, on real Fast DDS over a lossy network                        |
| Data           | `tests/data/`                                             | SQLite as the service uses it, migrations, the seed, the store, the ledger, accounts, credentials, leases, history, the leaderboard, retention |
| Gateway        | `tests/gateway/`                                          | Risk, sessions, FIX messages and server, the HTTP listener, the web API's messages, endpoints and WebSocket, each single-threaded against stand-ins |
| Exchange       | `tests/fix/` (pytest; the `fix` stage)                    | The three real binaries together, driven over FIX (a raw client, and QuickFIX/J), over HTTP and over the WebSocket: sessions, orders, market data, accounts, sign-in against `tests/fakes/github`, credentials, authorization between two accounts |
| Contract       | `tests/contract/`                                         | Every WebSocket message and HTTP body as an example, read by the C++ structures and by the generated TypeScript types |
| Integration    | `tests/integration/`, `tests/recovery/`                   | Real binaries as processes (15 scenarios × 3 binaries), real DDS topologies, the publisher, the data service and its recorder, the kill -9 loops of the journal and of the data service |
| Sanitizers     | the `asan` and `tsan` presets                             | The unit, property and integration tests under ASan, UBSan and TSan                              |
| Fuzz           | `tests/fuzz/` (libFuzzer)                                 | Wire decoding, HTTP requests, TOML configuration, FIX messages, the web API's messages, a WebSocket conversation and HTTP requests of the API, from a committed corpus |
| Compatibility  | `tests/compat/run.sh`                                     | Any two builds against each other (this build against itself until a release exists)             |
| Deployment     | `tests/deploy/discovery-test.sh`                          | Discovery on a Docker bridge and a single-node Swarm overlay, by virtual address and by DNS round robin |
| Benchmarks     | `tests/bench/`                                            | The numbers of `budgets.toml`                                                                    |
| Scripts        | `tests/scripts/`                                          | The hygiene, test-location and link checks against fixture repositories                          |
| Web            | `tests/web/` (Vitest), `tests/e2e/` (Playwright)          | The terminal's data layer and figures; the terminal in a browser against the fake exchange, with screenshots as visual baselines |

**What an outside program does is checked against that program** and recorded in CLAUDE.md §5 with its version (Fast DDS's behaviour in-process versus over a transport, its drop simulation, Docker Swarm's routing).

## CI

CI is the shared pipeline ([prabhask5/standards](https://github.com/prabhask5/standards)). Its stages, in `tests/ci.toml`, are the stages of `scripts/ci.sh`, so CI runs exactly what a developer runs: `static` (clang-format, cmake-format, shellcheck, hygiene, test locations, links, generated files, clang-tidy on the files changed since `main`, the web checks), `build`, `unit`, `sanitizers`, `fuzz` (60 s per target), `integration`, `compat`, `fix` (the three binaries over FIX, HTTP and the WebSocket), `budgets`, and the host stages `e2e` and `images`, which drive Docker themselves. Nightly: clang-tidy on every file, and 100 minutes of fuzzing shared equally by the targets (`DSE_FUZZ_BUDGET`, so that adding a target never pushes the run past its two-hour limit). Each stage pulls the pinned toolchain image from GHCR. `ci / required` gates merges into `main`, which takes squash-merged pull requests only.

## Decisions

The full list with reasons is in CLAUDE.md §4. The ones that shape what is built:

- **Fast DDS stays**, with a Discovery Server instead of multicast: measured cheaper than adding a broker, and it keeps any-topology configuration.
- **IDL hand-written for the wire**, not generated from the FIX dictionary: internal messages are compact, integer-keyed and fixed-size; FIX exists only at the gateway edge.
- **One thread per set of markets** instead of locks; back-pressure by bounded rings and `exchange busy`, never unbounded queues.
- **Acknowledged means journaled**: group commit makes durability follow the disk, not the load.
- **A reference model and rule tables** as the specification of matching, rather than trusting the optimized code.
- **The toolchain is an image named by its inputs**, so every build, local or CI, uses the same compiler and libraries.

## What comes next

In order ([`docs/milestones.md`](docs/milestones.md)): a performance pass (M11), and hardening and release (M12). This document gains a section for each as it ships.

## Glossary

- **Market**: a partition of symbols owned by one engine; also a DDS partition (`m<id>`).
- **Input / output**: what the sequencer stamps and journals; what the engine emits (execution reports, market data).
- **`input_seq`, `journal_seq`, `market_seq`**: a market's input count, the journal's record count, a market's output count.
- **Group commit**: one `fdatasync` for a batch of journal records.
- **Window**: the dense part of a price ladder around the reference price.
- **Cross**: an auction (opening, closing, reopening) that matches at one price.
- **Limit state, pause, halt**: the stages of Limit Up–Limit Down protection, and an operator's stop.
- **Toolchain image**: the build environment
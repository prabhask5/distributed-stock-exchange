# Distributed Stock Exchange

Context for anyone, person or AI, who works on this code. What the exchange does for its users is in `README.md` and `docs/`; how each part behaves and works, and why, is in [`ARCHITECTURE.md`](ARCHITECTURE.md) and its pages in `docs/architecture/`; this file is the map, the rules, and the decisions behind them. [`docs/development.md`](docs/development.md) has the commands. A comment that says `§ Market rules` means the page of that title in `docs/architecture/`. When the code and a document disagree, fix one of them in the same change.

## 1. What it is

A FIX 4.4 stock exchange split into three independently deployable C++ services that talk over Fast DDS, plus a public web trading terminal. Anyone can open the public instance, get a guest account with play money, and trade fictional stocks against other people and against simulated market makers, through the browser, a WebSocket API, or a real FIX session. The topology is configurable: any number of gateways and matching engines (each owning a set of symbols) and a data service with any number of live copies, discovered over DDS.

The pillars, used to break ties:

1. **Behaves like a real exchange.** Price-time priority, real order types and time-in-force, cancel/replace priority rules, auctions, price bands and halts, self-trade prevention, sequenced and recoverable market data. When unsure how something should work, do what a major US equities venue does and write it down in [Market rules](docs/architecture/market-rules.md).
2. **Fast.** The matching path never allocates, never locks, never touches a string, and is measured in CI against `budgets.toml`. Efficiency beats elegance; measurement beats intuition.
3. **Never lose an acknowledged order or fill.** Every accepted input is journaled before it is acknowledged; a restarted engine replays to the identical state; every consumer detects gaps by sequence number and recovers.
4. **Correct by test, not by hope.** The engine is checked against a reference model on random order streams, every message type has round-trip and compatibility tests, every UI feature has an end-to-end test. A feature without its tests is not done.
5. **Each component deploys alone.** Any one service can be deployed or rolled back without the others: the wire contracts are backward and forward compatible, and nothing assumes the peers run the same commit.
6. **Safe to leave open to the internet.** Anonymous visitors are expected, including hostile ones. Every public input is rate-limited, size-limited and fuzzed; nothing internal is reachable from outside.

Not in scope: real money, real securities or real market data; clearing and settlement; options, futures or other asset classes; multiple currencies; Windows or macOS as a server platform; Kubernetes manifests.

## 2. Components

| Component | Binary | What it does | Pages |
|---|---|---|---|
| Matching engine | `dse-matching-engine` | Owns one or more *markets* (partitions of symbols). Sequences, journals and matches orders; runs auctions, bands and halts; publishes execution reports and market data | [Matching engine](docs/architecture/matching-engine.md), [Market rules](docs/architecture/market-rules.md) |
| Data service | `dse-data-service` | System of record: accounts and credentials, instruments and markets, executions, trades, candles, last prices, headlines, what everybody made over time. Settles the night between two trading days: fees, interest, dividends, splits, companies and firms that come and go. Watches the index and who owes too much. Serves reference data, history and order status; seeds engines at start | [Data service](docs/architecture/data-service.md) |
| FIX gateway | `dse-fix-gateway` | The only public entry point: FIX 4.4 acceptor, the HTTP/WebSocket API, the web UI's static files, pre-trade risk, session leases, market-data fan-out, and the market simulator | [Gateway](docs/architecture/gateway.md), [Web API](docs/architecture/web-api.md), [Simulator](docs/architecture/simulator.md), [News](docs/architecture/news.md) |
| Web UI | `web/` | Preact + TypeScript terminal, built to static files the gateway serves | [Website](docs/architecture/website.md) |

The three services exchange typed messages over Fast DDS ([Messaging](docs/architecture/messaging.md)). DDS discovery uses a Discovery Server, not multicast, so it works on Docker overlay networks. Orders are routed to the engine that owns the symbol with DDS partitions named after markets, so an engine only receives its own traffic.

```
fix-gateway/       gateway sources, its Dockerfile, its README
matching-engine/   engine sources, its Dockerfile, its README
data-service/      data service sources, its Dockerfile, its README
common/            code shared by the three: config, logging, metrics, health server, time, pools (`dse_common`); the trading day's schedule (`dse_schedule`); DDS participant, topic table and gap detection (`dse_dds`)
idl/               DDS message contracts (source of truth); generated C++ under idl/generated/ is committed
web/               pnpm workspace: the web app and its generated API types
deploy/            all-in-one entrypoint, local compose topologies, Traefik example, seed data
tests/             every test, fake, fixture, benchmark and fuzz target
scripts/           the generators: what is committed and made from the code
docs/              guides for users and operators
```

One CMake project (presets in `CMakePresets.json`, dependencies through the vcpkg manifest), one pnpm workspace under `web/`. Toolchains are pinned: the compiler image in `deploy/toolchain.Dockerfile`, `vcpkg.json` baseline, `.node-version`, `packageManager`.

The three binaries share one entry point, `dse::run_service` in `common/src/service.cpp`: arguments, configuration (`common/src/config.cpp`, one table that also generates `docs/configuration.md`), logging, the health and metrics listener, and signal handling. A component adds what is its own on top; it does not grow a second `main`: it hands `run_service` a function that starts its part (`StartService`, as `dse::data::start_data_service` and `dse::engine::start_engine` do) and returns an object whose destruction stops it, and its options are rows of the same table marked as its own. A start that waits for other services (the engine's) does its waiting on a thread of its own and ends the process through `ServiceContext::stop` if it fails, or begins it again with `ServiceStop::again` when something it only reads at the start has changed.

## 3. Working on it

```bash
deploy/toolchain.sh              # once per change of dependencies: the image everything builds in
cmake --preset dev && cmake --build --preset dev    # inside the image; one test: ctest --preset dev -R '^Suite.Name$'
standards run budgets            # benchmarks, against budgets.toml (tests/bench/run.sh)
scripts/gen.sh                   # after changing idl/ or the web API structs: regenerates what is committed
docker compose -f deploy/compose.yml up --build   # the whole exchange locally
```

How a change goes:

1. Read the page of the behaviour you touch. Decide what the behaviour should be before writing code.
2. Write the test first, in `tests/`. Then make it pass.
3. Update `README.md` and `docs/` for what a user can see, `docs/architecture/` for behaviour and how it works, and this file for what the next developer must know. Comments and documents say what the code does and why, for any reader, in the present tense: not how it came to be, who asked for it, or when it was measured (the `hygiene` suite holds the words).

Rules:

- **The hot path** (gateway decode → engine match → report encode) does not allocate, lock, throw, log synchronously, or use `std::string`, `std::map`, `std::function` or `shared_ptr`. Objects come from pools; ids are integers; symbols are fixed-size. `tests/bench` holds it to `budgets.toml`.
- **Determinism.** The engine's output is a pure function of its journaled input. No wall-clock reads, randomness or iteration over unordered containers inside matching; time comes from the sequencer stamp. Replay tests enforce it.
- **Contracts change only through `idl/` and `scripts/gen.sh`.** Every type is `@appendable`; fields are only added at the end of a whole message, never of a struct inside one, and never removed or retyped; a union never gains a branch within a topic version (older readers drop the whole sample); an execution report inside another message is a `ReportRow`, with what is newer in a `ReportMore` at the end; version 1 is what the first release ships. The compatibility job runs the previous release's binaries against the new ones ([Messaging](docs/architecture/messaging.md)).
- **Public interfaces do not change casually:** the FIX dictionary and behaviour ([Gateway](docs/architecture/gateway.md)), the WebSocket and REST API ([Web API](docs/architecture/web-api.md)), health strings, environment variables, and journal format. Golden tests hold each; changing one is a versioned, documented change.
- **Never weaken a test to make it pass** without saying why in the pull request. A flaky test is a bug until shown otherwise.
- **The look of the UI is fixed** by the visual baselines once approved ([Website](docs/architecture/website.md)). Changing them is a design change and is called out in the pull request.
- **What an outside program does is checked against that program** (QuickFIX, Fast DDS, Docker, Traefik, browsers) and written down in ARCHITECTURE.md § Outside programs with its version. "The tests pass" is a claim about the fakes.
- Never commit secrets or personal data; fixtures use `FAKE…` values and `example.com`.
- C++23, `clang-format`, `clang-tidy` (config in `.clang-tidy`, warnings are errors), `-Wall -Wextra -Werror` plus the project warning set, no exceptions across module boundaries (`std::expected` for errors). TypeScript strict, `eslint`, `prettier`, `knip`.

## 4. Key decisions

- **Fast DDS stays**, with a Discovery Server (unicast) instead of multicast, and UDP everywhere (shared memory only for measuring: a killed process leaves it locked). Measured cheaper than adding a broker, and it keeps any-topology configuration. [Messaging](docs/architecture/messaging.md).
- **IDL is hand-written for the wire, not generated from the FIX dictionary.** FIX-shaped messages would carry strings and headers on every hop; internal messages are compact, integer-keyed and fixed-size. FIX exists only at the gateway edge.
- **Risk lives in the gateway**, like exchange pre-trade risk controls, and an account is on one gateway at a time (a lease held by the data service), to which any other gateway passes the account's clients on. This keeps the order path to one hop, gateway → engine, for all but those clients, and lets a load balancer send anyone anywhere. [Gateway](docs/architecture/gateway.md).
- **The data service has one writer, and live copies** instead of a cluster of writers: orders do not wait for it, so a second writer would buy nothing, and what a disk or a deployment can take away is on another one. One leads and sends its commits as SQLite patchsets; the others follow, answer what is only read, and take its place. [Data service](docs/architecture/data-service.md).
- **The simulator runs inside the gateway** as in-process clients using the same session API as people, so bots obey every rule and the deployment stays three services.
- **Nobody sets a price, and no headline does.** There is no hidden value: the funds have opinions, the makers learn from who trades with them. A headline changes what the simulated traders want, and their orders do the rest through the same gateway, engine and record as anyone's. How large its effect is thought to be is in no public answer. [News](docs/architecture/news.md).
- **The market is held to being like a real one.** Seven figures that real markets have in common are measured each day and in the `budgets` suite. A change to the simulator is judged by `dse-realism`, not by eye. [Simulator](docs/architecture/simulator.md#how-real-it-is).
- **Companies, firms and traders are invented; rules and behaviour are real.** What a venue, a market maker, a fund or a central bank does is modelled on what real ones do; whom it is about never is.
- **What changes the list of companies happens in the night, once, in one transaction**, and the engine takes it up by starting itself again: matching never has to handle a symbol that appears or goes. [Data service](docs/architecture/data-service.md).
- **What the pages show of the world is pushed** by the data service and answered from the gateway's memory, however many look. [Data service](docs/architecture/data-service.md).
- **One image per component**, each built from the same repository with its own Dockerfile and deployable alone: one app per component on a host that builds from the repository (watch paths, previews on the gateway, which runs all three from the pull request in one container with a private DDS domain), or `deploy/compose.yml`. Nothing in the repository names the host: it is interchangeable. [Deployment](docs/architecture/deployment.md).
- **No setting is in a compose file.** What makes the parts one exchange is (`DSE_MODE`, `DSE_DISCOVERY`, a node's name and markets); everything somebody may want otherwise goes into `.env` beside it, which every component is given whole.

## 5. Outside programs

What Fast DDS, uWebSockets, Docker and Traefik, glaze, QuickFIX, QuickFIX/J, OpenSSL and Quill do, each with the version it was checked against, is in [ARCHITECTURE.md § Outside programs](ARCHITECTURE.md#outside-programs). Read what it says of a program before you change what depends on it; what you find out goes there too.

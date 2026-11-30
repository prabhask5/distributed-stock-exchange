# Distributed Stock Exchange

Context for anyone, person or AI, who works on this code. What the exchange does for its users is in `README.md` and `docs/`; how it must behave is in `docs/spec/`; this file is the architecture, the rules, and the reasons that are not visible in the code. When the code and a document disagree, fix one of them in the same change.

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
common/            code shared by the three: DDS participant and QoS profiles, config, logging, metrics, health server, time, pools
idl/               DDS message contracts (source of truth); generated C++ under idl/generated/ is committed
web/               pnpm workspace: the web app and its generated API types
deploy/            all-in-one entrypoint, local compose topologies, Traefik example, seed data
tests/             every test, fake, fixture, benchmark and fuzz target
scripts/           ci.sh and its checks; what the workflows call
docs/              guides for users and operators
reference/original/  the pre-overhaul code, for porting only; deleted at release (spec 16)
```

One CMake project (presets in `CMakePresets.json`, dependencies through the vcpkg manifest), one pnpm workspace under `web/`. Toolchains are pinned: the compiler image in `deploy/toolchain.Dockerfile`, `vcpkg.json` baseline, `.node-version`, `packageManager`.

The three binaries share one entry point, `dse::run_service` in `common/src/service.cpp`: arguments, configuration (`common/src/config.cpp`, one table that also generates `docs/configuration.md`), logging, the health and metrics listener, and signal handling. A component adds what is its own on top; it does not grow a second `main`.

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
4. Update `README.md` and `docs/` for what a user can see, the spec for behaviour, and this file for what the next developer must know. One focused pull request, squash-merged when the `required` check is green.

Rules:

- **The hot path** (gateway decode → engine match → report encode) does not allocate, lock, throw, log synchronously, or use `std::string`, `std::map`, `std::function` or `shared_ptr`. Objects come from pools; ids are integers; symbols are fixed-size. `tests/bench` holds it to `budgets.toml`.
- **Determinism.** The engine's output is a pure function of its journaled input. No wall-clock reads, randomness or iteration over unordered containers inside matching; time comes from the sequencer stamp. Replay tests enforce it.
- **Contracts change only through `idl/` and `scripts/gen.sh`.** Every type is `@appendable`; fields are only added at the end, never removed or retyped. The compatibility job runs the previous release's binaries against the new ones (spec 03).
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

Filled in as behaviour is verified: FastDDS, QuickFIX, uWebSockets, SQLite, Dokploy, Traefik, Chromium/Firefox/WebKit for the UI.

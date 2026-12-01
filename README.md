# Distributed Stock Exchange

A FIX 4.4 stock exchange built as three independently deployable C++ services that talk over FastDDS, with a public web trading terminal: a matching engine, a data service and a FIX gateway, in any topology.

**The exchange is being rebuilt from a written specification, and most of it does not exist yet.** This page describes what is in the repository today; [docs/spec/](docs/spec/README.md) describes what it is becoming.

## What exists

- Three services that start, read their configuration, report their health and stop cleanly. They do not trade yet.

  | Service | Binary | What it will do |
  |---|---|---|
  | [Matching engine](matching-engine/README.md) | `dse-matching-engine` | Sequence, journal and match orders; run auctions, price bands and halts; publish execution reports and market data |
  | [Data service](data-service/README.md) | `dse-data-service` | Keep accounts, instruments, executions, trades and candles; serve reference data and history |
  | [FIX gateway](fix-gateway/README.md) | `dse-fix-gateway` | The public entry point: FIX 4.4, the web API and terminal, pre-trade risk |

- The messages the services will exchange ([idl/](idl/)) and the messaging layer under them: Fast DDS with a Discovery Server instead of multicast, so it works on Docker bridge and Swarm overlay networks, with every topic's quality of service set in code.
- The matching core: price-time priority books with limit, market, stop and stop-limit orders, time in force, all-or-none, cancel/replace and self-trade prevention ([the rules](docs/spec/05-market-rules.md)), checked against a reference model on over a million random inputs and held to performance budgets. It is not connected to the services yet.
- A pinned toolchain image and one command that runs everything CI runs.
- The skeleton of the web terminal under [web/](web/).

## Build and run

Docker is the only requirement. The compiler, build tools and every dependency live in a toolchain image.

```bash
scripts/build-toolchain.sh   # once, and again when the dependencies change
scripts/ci.sh                # format, lint, build, tests, sanitizers, fuzzing
scripts/ci.sh unit           # or only some stages
scripts/ci.sh budgets        # the benchmarks, against budgets.toml
```

The binaries land in `build/<preset>/`. To build by hand, start a shell in the toolchain image and use the CMake presets:

```bash
docker run --rm -it -v "$PWD":/src -w /src "dse-toolchain:$(scripts/build-toolchain.sh --print-hash)" bash
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
```

Run a service and ask for its health:

```bash
DSE_HEALTH_ADDR=127.0.0.1:8081 build/dev/matching-engine/dse-matching-engine &
DSE_HEALTH_ADDR=127.0.0.1:8081 build/dev/matching-engine/dse-matching-engine healthcheck   # prints "ok"
```

Each service is configured by environment variables, optionally overlaid on a TOML file; [docs/configuration.md](docs/configuration.md) lists them. A service given an invalid configuration prints every error and exits with status 2.

| Endpoint (on `DSE_HEALTH_ADDR`) | Answer |
|---|---|
| `GET /health` | `200 ok` when ready, otherwise `503 starting: <what>` or `503 degraded: <why>` |
| `GET /metrics` | Prometheus text |

## Repository

```
fix-gateway/  matching-engine/  data-service/   the three services
common/       code they share: configuration, logging, metrics, the health listener, DDS messaging
idl/          the messages between the services, and the C++ generated from them
web/          the web terminal (pnpm workspace)
deploy/       the toolchain image
tests/        every test and fuzz target
scripts/      ci.sh and its checks
docs/         the specification and guides
reference/    the previous implementation, kept while it is ported
```

## Development

[docs/development.md](docs/development.md) has every command; [ARCHITECTURE.md](ARCHITECTURE.md) explains how what is built works; [CLAUDE.md](CLAUDE.md) holds the rules; [docs/spec/](docs/spec/README.md) is the required behaviour, and [docs/milestones.md](docs/milestones.md) the order of work. Every change comes with its tests, and `scripts/ci.sh` is green before it is pushed.

Vulnerabilities: see [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE) © 2024–2026 Prabhas Kurapati

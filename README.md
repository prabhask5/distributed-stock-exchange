# Distributed Stock Exchange

A FIX 4.4 stock exchange built as three independently deployable C++ services that talk over FastDDS, with a public web trading terminal: a matching engine, a data service and a FIX gateway, in any topology.

**The exchange is being rebuilt from a written specification. The three services run, can be traded on over FIX, over the web API and from the web terminal, and simulated traders make a market in every symbol.** This page describes what is in the repository today; [docs/spec/](docs/spec/README.md) describes what it is becoming.

## What exists

- **The matching engine** ([matching-engine/](matching-engine/README.md), `dse-matching-engine`): price-time priority books with limit, market, stop and stop-limit orders, time in force, all-or-none, cancel/replace and self-trade prevention; a trading day with opening and closing crosses; price bands, pauses and halts ([the rules](docs/spec/05-market-rules.md)). Every order is journaled before it is acknowledged, and a restarted engine replays to the same state. It is checked against a reference model on over a million random inputs and held to performance budgets. It takes orders and publishes execution reports and market data over DDS.
- **The data service** ([data-service/](data-service/README.md), `dse-data-service`): the system of record, on SQLite. Markets and instruments (24 invented companies in three markets), every execution, order and trade with the balances and positions that follow, candles and day statistics, guest and GitHub accounts with reset and merge, FIX credentials and API tokens, the lease that gives an account to one gateway at a time, and a leaderboard.
- **The FIX gateway** ([fix-gateway/](fix-gateway/README.md), `dse-fix-gateway`) is the way in. It takes FIX 4.4 clients on `DSE_FIX_ADDR`: they log on with a credential of their account, and their orders are checked against the account's cash and shares and matched by the engine; they can ask for the security list and for market data. On `DSE_HTTP_ADDR` it serves the web API: guest accounts with play money, sign-in with GitHub, FIX credentials and API tokens, the markets, candles, prints, an account's orders and executions, a leaderboard ([docs/http-api.md](docs/http-api.md)), and a WebSocket with the books, the tape and the account as they change, over which orders are placed, replaced and cancelled ([docs/websocket-api.md](docs/websocket-api.md)).
- **The simulator**, in the gateway (`DSE_SIM=on`, and on in the single container): market makers, noise traders and momentum traders around a hidden fair value per symbol, as accounts of their own trading under the same rules as people, so every symbol has a live two-sided market ([spec 10](docs/spec/10-simulator.md)).
- The messages between the services ([idl/](idl/)) and the messaging layer under them: Fast DDS with a Discovery Server instead of multicast, so it works on Docker bridge and Swarm overlay networks, with every topic's quality of service set in code.
- A pinned toolchain image and one command that runs everything CI runs.
- **The web terminal** ([web/](web/)): a guest account in one press, or sign-in with GitHub; the trade screen (the book, the tape, candles from a second to a day, a ticket for every order type and time in force, open orders to change or cancel, fills, history, positions), the markets, the portfolio, a leaderboard, a Developers page that makes FIX credentials and API tokens, how the exchange works and its rules. At a desk and on a phone; tested in Chromium, Firefox and WebKit. The gateway's image serves it on port 8080.

## Build and run

To run the exchange itself, in one container or one for each component, see [docs/deploy-docker.md](docs/deploy-docker.md), and [docs/security.md](docs/security.md) before it faces the internet:

```bash
docker build -f fix-gateway/Dockerfile -t dse-fix-gateway . && docker run --rm -p 8080:8080 -p 9878:9878 dse-fix-gateway
```

Then open `http://localhost:8080`. A FIX credential is made on the terminal's Developers page, or by hand (the secret is shown once):

```bash
json=(-H 'Origin: http://localhost:8080' -H 'Content-Type: application/json')
session=$(curl -si -X POST "${json[@]}" -d '{}' http://localhost:8080/api/v1/auth/guest | sed -n 's/^[Ss]et-[Cc]ookie: \([^;]*\).*/\1/p')
curl -s -X POST "${json[@]}" -H "Cookie: $session" -d '{"label":"my bot"}' http://localhost:8080/api/v1/credentials/fix
curl -s http://localhost:8080/api/v1/instruments
```

To work on it:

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

Run the data service and an engine beside it, and ask for their health:

```bash
export DSE_DISCOVERY=127.0.0.1:11811
DSE_DATA_DIR=/tmp/dse/data DSE_SEED_DIR="$PWD/deploy/seed" DSE_DISCOVERY_SERVER=$DSE_DISCOVERY \
  DSE_HEALTH_ADDR=127.0.0.1:8081 build/dev/data-service/dse-data-service &
DSE_DATA_DIR=/tmp/dse/engine DSE_HEALTH_ADDR=127.0.0.1:8082 build/dev/matching-engine/dse-matching-engine &
DSE_HEALTH_ADDR=127.0.0.1:8082 build/dev/matching-engine/dse-matching-engine healthcheck   # "ok" once it has its markets
```

The data service seeds its database and hosts the discovery server; the engine waits for the markets, starts them from the last prices, and from then on keeps its own journal in its data directory.

Each service is configured by environment variables, optionally overlaid on a TOML file; [docs/configuration.md](docs/configuration.md) lists them. A service given an invalid configuration prints every error and exits with status 2.

| Endpoint (on `DSE_HEALTH_ADDR`) | Answer |
|---|---|
| `GET /health` | `200 ok` when ready, otherwise `503 starting: <what>` or `503 degraded: <why>` |
| `GET /metrics` | Prometheus text |

## Repository

```
fix-gateway/  matching-engine/  data-service/   the three services
common/       code they share: configuration, logging, metrics, the health listener, the trading schedule, DDS messaging
idl/          the messages between the services, and the C++ generated from them
web/          the web terminal (pnpm workspace)
deploy/       the toolchain image, the all-in-one entrypoint, compose and Traefik examples, the seed data
tests/        every test, benchmark and fuzz target
scripts/      ci.sh and its checks
docs/         the specification and guides
reference/    the previous implementation, kept while it is ported
```

## Development

[docs/development.md](docs/development.md) has every command; [docs/performance.md](docs/performance.md) what the exchange measures and how to measure it; [ARCHITECTURE.md](ARCHITECTURE.md) explains how what is built works; [CLAUDE.md](CLAUDE.md) holds the rules; [docs/spec/](docs/spec/README.md) is the required behaviour, and [docs/milestones.md](docs/milestones.md) the order of work. Every change comes with its tests, and `scripts/ci.sh` is green before it is pushed.

Vulnerabilities: see [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE) © 2024–2026 Claude Code

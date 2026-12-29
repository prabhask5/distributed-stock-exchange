# Distributed Stock Exchange

A stock exchange you can play. It is a real FIX 4.4 exchange with an order book, auctions, price bands and halts, built as three C++ services that talk over Fast DDS, and a website where anyone gets $100,000 of play money and trades invented companies against other visitors and simulated traders.

![The big board: every company, as large as it is worth, and what is happening beside it](docs/images/board.png)

<p>
  <img src="docs/images/floor.png" width="49%" alt="The floor: firms at their desks, small traders on foot, and a line for each trade" />
  <img src="docs/images/trade.png" width="49%" alt="The trade screen: the order form, the chart, the book and the tape" />
</p>

<p>
  <img src="docs/images/phone-chart.png" width="32%" alt="On a phone: the chart" />
  <img src="docs/images/phone-floor.png" width="32%" alt="On a phone: the floor" />
  <img src="docs/images/phone-board.png" width="32%" alt="On a phone: the big board" />
</p>

## What it does

- **Trades like a US exchange.** Price-time priority; limit, market, stop and stop-limit orders; day, GTC, GTD, IOC, FOK, at the open and at the close; all or none; cancel/replace; no trading with yourself. A trading day with opening and closing auctions, price bands, pauses, halts and circuit breakers for the whole market ([the rules](docs/market-rules.md)).
- **Never loses an accepted order.** Every order is written to a journal before it is acknowledged. A service that is killed starts again in the state it was in, and whoever missed a message asks for it by number.
- **A website for people** ([web/](web/)): one press for an account, or sign-in with GitHub. A quick tour, live charts and books, every order type, short selling, a portfolio, a leaderboard, and a page that shows the exchange as it runs. At a desk and on a phone.
- **Interfaces for programs**: [FIX 4.4](docs/fix-api.md), a [WebSocket](docs/websocket-api.md) and an [HTTP API](docs/http-api.md), which is described as [OpenAPI](docs/openapi.json) too.
- **Always someone to trade with, and someone to beat.** 24 simulated firms and 120 small traders make some 500 trades a second under the same rules as people ([how](docs/architecture/simulator.md)): market makers, a news desk, a short seller, one that lives on borrowed money, one that panics at the first red number. Each has a page with how it decides and what it has made since it began.
- **A world that moves it.** Companies say what they earned, ports close, a fund has to sell ([how](docs/architecture/news.md)). No headline sets a price: the traders read it and trade. The Big board, the Floor, the Wire and the Control room show it as it happens, and who moved what.
- **Any topology.** One container, one for each service, or several gateways, engines and live copies of the data service, found over DDS.

## How it is built

```mermaid
flowchart LR
  people["Browsers"] -- "HTTP, WebSocket" --> gateway
  bots["FIX clients"] -- "FIX 4.4" --> gateway
  gateway["FIX gateway<br/>accounts, risk, website, simulator"]
  engine["Matching engine<br/>books, auctions, journal"]
  data["Data service<br/>accounts, history, prices"]
  gateway -- "orders" --> engine
  engine -- "reports, market data" --> gateway
  engine -- "reports, trades" --> data
  gateway <-- "accounts, history" --> data
```

| Service | What it owns |
|---|---|
| [FIX gateway](fix-gateway/README.md) | The only way in: FIX, the web API, the website, the checks before an order is sent, and the simulated traders |
| [Matching engine](matching-engine/README.md) | One or more markets: puts orders in sequence, journals them, matches them |
| [Data service](data-service/README.md) | The record: accounts, executions, trades, candles, in SQLite |

[ARCHITECTURE.md](ARCHITECTURE.md) explains how each part works and why, with a page for each area in [docs/architecture/](docs/architecture/).

## How fast it is

| What | Measured |
|---|---|
| Matching one order, in the engine | 40 to 100 ns, median |
| Orders one engine thread matches | 6 to 12 million a second |
| Order to acknowledgement through gateway and engine, 10,000 a second | 70 to 175 µs, median |
| The same from a FIX client | 0.2 to 0.5 ms, median |
| The whole exchange with its simulated traders, 550 trades a second | a fifth to a half of a processor, 370 MB |

Measured by CI on GitHub's four-processor runners, and held there by [`budgets.toml`](budgets.toml). [docs/performance.md](docs/performance.md) has every number and how to measure it.

## Run it

```bash
docker run --rm -p 8080:8080 -p 9878:9878 ghcr.io/prabhask5/dse-fix-gateway
```

That is the whole exchange in one container. Open `http://localhost:8080`. For one container for each service, with the [compose file](deploy/compose.yml) of the newest release:

```bash
curl -fLO https://github.com/prabhask5/distributed-stock-exchange/releases/latest/download/compose.yml
docker compose -f compose.yml up -d
```

From source, in a clone of this repository (the compiler comes as an image; about four minutes the first time):

```bash
docker compose -f deploy/compose.yml up -d --build
```

[docs/deploy-docker.md](docs/deploy-docker.md) covers all of these, several gateways and engines, and a reverse proxy with TLS. Read [docs/security.md](docs/security.md) before it faces the internet. [docs/configuration.md](docs/configuration.md) lists every setting.

### A FIX credential

Made over the web API; the secret is shown once:

```bash
json=(-H 'Origin: http://localhost:8080' -H 'Content-Type: application/json')
session=$(curl -si -X POST "${json[@]}" -d '{}' http://localhost:8080/api/v1/auth/guest | sed -n 's/^[Ss]et-[Cc]ookie: \([^;]*\).*/\1/p')
curl -s -X POST "${json[@]}" -H "Cookie: $session" -d '{"label":"my bot"}' http://localhost:8080/api/v1/credentials/fix
```

## Development

Docker and [the `standards` command](https://github.com/prabhask5/standards#on-your-computer) are the only requirements. The compiler, build tools and every dependency live in a toolchain image.

```bash
standards check              # what a change can affect: format, lint, tests
standards run cmake-unit     # one suite as CI runs it; `standards suites` lists them
standards run budgets        # the benchmarks, against budgets.toml
```

The binaries land in `build/<preset>/`. To build by hand, start a shell in the toolchain image and use the CMake presets:

```bash
docker run --rm -it -v "$PWD":/src -w /src "$(cat deploy/toolchain.ref)" bash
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

[docs/development.md](docs/development.md) has every command; [ARCHITECTURE.md](ARCHITECTURE.md) explains how it works; [CLAUDE.md](CLAUDE.md) holds the rules. [CONTRIBUTING.md](CONTRIBUTING.md) says how to send a change.

## Repository

```
fix-gateway/  matching-engine/  data-service/   the three services
common/       code they share: configuration, logging, metrics, the health listener, the trading schedule, DDS messaging
idl/          the messages between the services, and the C++ generated from them
web/          the web terminal (pnpm workspace)
deploy/       the toolchain image, the all-in-one entrypoint, compose and Traefik examples, the seed data
tests/        every test, benchmark and fuzz target
scripts/      the generators of what is committed
docs/         the guides, and docs/architecture/: how each area works
```

Vulnerabilities: see [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE) © 2024–2026 Claude Code

# DSE: a stock exchange you can play

DSE (Distributed Stock Exchange) is a whole stock exchange in software: order books, opening and closing auctions, price bands and halts, news that moves the market, and a website where anyone gets $100,000 of play money to trade invented companies. Behind it are three C++ services you can run yourself, on a laptop with one command or on a server for everybody.

**[Play it → exchange.prabhas.io](https://exchange.prabhas.io)** No sign-up: one press makes your account. Nothing in it is real, not the money and not the companies.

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

- **Trades like a US exchange.** The best price goes first, then whoever came first. Limit, market, stop and stop-limit orders, for the day, until cancelled, or for an auction only. Opening and closing auctions, price bands, pauses, and circuit breakers for the whole market. [The rules](docs/market-rules.md).
- **Somebody to trade with, and to beat.** 24 simulated firms and 120 small traders make some 500 trades a second, under the same rules as you: market makers, a news desk, a short seller, one that lives on borrowed money, one that panics at the first red number. Each has a page with how it decides and what it has made. [How they work](docs/architecture/simulator.md).
- **A world that moves it.** Companies report results, ports close, a fund has to sell. A headline never sets a price: the traders read it, and their orders do. [How news works](docs/architecture/news.md).
- **Borrowing and short selling**, with positions closed for you when you owe too much.
- **A trading day in eight hours**, so there are three a day, whatever your time zone.
- **Nothing accepted is lost.** Every order is written to disk before it is acknowledged. A service that is killed comes back in the state it was in, and whoever missed a message asks for it by number.

### On the website

| Page | What is there |
|---|---|
| **Big board** | Every company, as large as it is worth, and what the traders are doing |
| **Trade** | The order form, chart, order book and tape of one company |
| **Markets** | Every company with its price, change and volume, and the biggest movers |
| **Portfolio** | What you hold, what you have made, and every trade of yours |
| **Leaderboard** | The people, and the people against the simulated firms |
| **Traders** | Every simulated trader: how it decides, its diary, what it has made |
| **Floor** | The trades as they happen, between desks and people on foot |
| **Wire** | Headlines, who moved which price, company results, the last day, the records |
| **Control room**, **How it works** | The exchange itself, live: its services, its speed, and the path of an order |

## Run your own

With [Docker](https://docs.docker.com/get-docker/), this is the whole exchange, traders and website included:

```bash
docker run --rm -p 8080:8080 ghcr.io/prabhask5/dse-fix-gateway
```

Open <http://localhost:8080>. It is gone when you stop it. To keep one:

```bash
mkdir dse && cd dse
curl -fLO https://raw.githubusercontent.com/prabhask5/distributed-stock-exchange/main/deploy/compose.yml
docker compose up -d
```

It needs about half a processor, 500 MB of memory and 10 GB of disk, on `amd64` or `arm64`. **[Running your own](docs/deploy-docker.md)** goes on from there:

- [a public exchange on your own domain](docs/deploy-docker.md#a-public-exchange-step-by-step), step by step, with HTTPS;
- [updates and backups](docs/deploy-docker.md#updating);
- [your own companies and hours](docs/deploy-docker.md#your-own-companies-and-hours);
- [sign-in with GitHub](docs/deploy-docker.md#sign-in-with-github);
- [several gateways, engines and data services](docs/deploy-docker.md#more-gateways).

Every setting is in [Configuration](docs/configuration.md).

## Trade with a program

An exchange of your own takes orders from programs too: over [FIX 4.4](docs/fix-api.md), the protocol real exchanges speak, over a [WebSocket](docs/websocket-api.md), or read it over the [HTTP API](docs/http-api.md) ([OpenAPI](docs/openapi.json)). The public one is for people at its website, and takes no FIX.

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

They are C++23 and talk over [Fast DDS](https://github.com/eProsima/Fast-DDS); the website is Preact and TypeScript. All three can run in one container or on machines of their own, and there can be several of each.

### How fast it is

| What | Measured |
|---|---|
| Matching one order, in the engine | 40 to 100 ns, median |
| Orders one engine thread matches | 6 to 12 million a second |
| Order to acknowledgement through gateway and engine, 10,000 a second | 70 to 175 µs, median |
| The same from a FIX client | 0.2 to 0.5 ms, median |
| The whole exchange with its simulated traders, 550 trades a second | a fifth to a half of a processor, 370 MB |

Every change is measured on GitHub's four-processor runners and held to [`budgets.toml`](budgets.toml). [Performance](docs/performance.md) has every number and how to measure it.

## Documentation

| For | Read |
|---|---|
| Playing | [The market's rules](docs/market-rules.md) |
| Running your own | [Running your own](docs/deploy-docker.md), [Running it safely](docs/security.md), [Configuration](docs/configuration.md) |
| Writing a trading program | [FIX](docs/fix-api.md), [WebSocket](docs/websocket-api.md), [HTTP](docs/http-api.md) |
| Knowing how it works | [ARCHITECTURE.md](ARCHITECTURE.md), and [a page for each area](docs/architecture/) |
| Changing it | [Development](docs/development.md), [CONTRIBUTING.md](CONTRIBUTING.md), [the rules of the code](CLAUDE.md) |

A question or a bug: [open an issue](https://github.com/prabhask5/distributed-stock-exchange/issues). A vulnerability: [SECURITY.md](SECURITY.md).

## License

[MIT](LICENSE) © 2024–2026 Claude Code

# Changelog

Notable changes to the exchange. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## 1.0.0

The first release.

### The exchange

- **Three services**, `dse-matching-engine`, `dse-data-service` and `dse-fix-gateway`, that find one another over Fast DDS and can be deployed, restarted and rolled back one at a time. Any number of gateways behind one address, each of which serves any account, an engine for each market if you like, and live copies of the data service, one of which takes over when the one that leads is gone; or all of it in one container.
- **Orders** as on a US exchange: limit, market, stop and stop-limit; day, GTC, GTD, IOC, FOK, at the open and at the close; all or none; cancel, replace and mass cancel; four ways to keep an account from trading with itself. [The rules](docs/market-rules.md).
- **A trading day** on a compressed or a real schedule, with opening and closing auctions, price bands, pauses and halts, in 24 invented companies on three markets.
- **Nothing acknowledged is lost.** Every order is journaled before it is acknowledged, an engine that is killed starts again in the state it was in, and whoever misses a message asks for it by its number.
- **Simulated traders**: market makers and others who trade at every hour, under the same rules as people (`DSE_SIM`).
- **Accounts with play money**: guests with one press, sign-in with GitHub, reset, a leaderboard. The data service keeps their history within bounds, so that an exchange can be left running.

### Ways in

- **The website**, at a desk and on a phone: a quick tour, live charts, books and tape, every order type, a portfolio, the markets, the leaderboard, and a page that draws the exchange as it runs.
- **FIX 4.4** ([docs/fix-api.md](docs/fix-api.md)), over TLS too: orders, market data, the security list and order status, checked against QuickFIX and QuickFIX/J.
- **A WebSocket** ([docs/websocket-api.md](docs/websocket-api.md)) and **an HTTP API** ([docs/http-api.md](docs/http-api.md)), with keys to make on the website.

### Running it

- Images for amd64 and arm64, a [compose file](deploy/compose.yml), and guides to one container, one host, several apps and a reverse proxy ([docs/deploy-docker.md](docs/deploy-docker.md)); every setting is in [docs/configuration.md](docs/configuration.md).
- Limits for every address and account, signed sessions, a content security policy, and containers that run without privileges ([docs/security.md](docs/security.md)).
- Health checks that say what is wrong, and Prometheus metrics.

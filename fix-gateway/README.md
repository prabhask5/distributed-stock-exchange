# FIX gateway

`dse-fix-gateway`. The only public entry point: it accepts FIX 4.4 sessions, checks pre-trade risk, shows market data over FIX, and serves the web API (HTTP and a WebSocket) and the web terminal's files. In full in [docs/architecture/gateway.md](../docs/architecture/gateway.md) and [docs/architecture/web-api.md](../docs/architecture/web-api.md).

The core every way in shares is the library `dse_gateway` under `include/dse/gateway/`: the session API that FIX, the web and the simulator go through (an account's lease, its orders to the engine and their reports back), pre-trade risk (what each open order sets aside of its account's cash and shares, and the limits per order and per account), the rate limit of a session, and the fixed words of a refusal. Beside it, `dse_gateway_fix` turns FIX 4.4 messages into the exchange's own and back (`fix_messages.hpp`), against the dictionary in `spec/FIX44.xml`, keeps the FIX sessions (`fix_server.hpp`: logon with a credential, then QuickFIX's session for each client), and shows the books over FIX (`fix_market_data.hpp`). `dse_gateway_io` is the gateway's end of the exchange on DDS (`connection.hpp`), its clients' TCP connections (`tcp.hpp`), the HTTP and WebSocket listener (`http.hpp`, on uWebSockets: the terminal's files, the security headers, the limits of size and idleness) and a small HTTPS client for what the gateway asks of GitHub and Turnstile (`fetch.hpp`). `dse_gateway_api` under `include/dse/gateway/api/` is the web API of [Web API](../docs/architecture/web-api.md): the messages of the WebSocket and the bodies of the HTTP API as structures (`messages.hpp`, `history.hpp`, `reference.hpp`; the JSON Schema, the TypeScript types and `docs/http-api.md`, `docs/websocket-api.md` are generated from them by `scripts/gen.sh`), the WebSocket's connections, subscriptions and sessions (`stream.hpp`), and the HTTP endpoints with accounts, sign-in and credentials (`web.hpp`).

The binary reads its configuration ([docs/configuration.md](../docs/configuration.md)), joins the exchange through `DSE_DISCOVERY`, takes FIX clients on `DSE_FIX_ADDR` (plain TCP for a reverse proxy to put TLS before, or TLS itself with `DSE_FIX_TLS_CERT` and `DSE_FIX_TLS_KEY`) as `DSE_FIX_COMP_ID`, serves the web API and, from `DSE_WEB_DIR`, the terminal on `DSE_HTTP_ADDR`, serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`. `/health` is ready once the gateway has heard of a market from the data service. One thread, the core, does everything that touches sessions, orders and market data (`process.cpp`); the HTTP listener's event loops (`DSE_HTTP_THREADS`) and the thread that asks GitHub and Turnstile hand it what they take and are handed its answers. A FIX session's orders are cancelled when it ends, and when the gateway stops, if its credential says so.

```
dse-fix-gateway               run until stopped
dse-fix-gateway healthcheck   exit 0 if the running instance answers /health with 200
dse-fix-gateway config-doc    print docs/configuration.md
dse-fix-gateway api-schema    print the web API's JSON Schema (what scripts/gen.sh generates from)
dse-fix-gateway version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

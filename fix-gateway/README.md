# FIX gateway

`dse-fix-gateway`. The only public entry point: it accepts FIX 4.4 sessions, checks pre-trade risk and shows market data over FIX; it will also serve the web API and the terminal. Specified in [docs/spec/07-fix-gateway.md](../docs/spec/07-fix-gateway.md) and [docs/spec/08-web-api.md](../docs/spec/08-web-api.md).

The core every way in shares is the library `dse_gateway` under `include/dse/gateway/`: the session API that FIX, the web and the simulator will all go through (an account's lease, its orders to the engine and their reports back), pre-trade risk (what each open order sets aside of its account's cash and shares, and the limits per order and per account), the rate limit of a session, and the fixed words of a refusal. Beside it, `dse_gateway_fix` turns FIX 4.4 messages into the exchange's own and back (`fix_messages.hpp`), against the dictionary in `spec/FIX44.xml`, keeps the FIX sessions (`fix_server.hpp`: logon with a credential, then QuickFIX's session for each client), and shows the books over FIX (`fix_market_data.hpp`). `dse_gateway_io` is the gateway's end of the exchange on DDS (`connection.hpp`) and its clients' TCP connections (`tcp.hpp`).

The binary reads its configuration ([docs/configuration.md](../docs/configuration.md)), joins the exchange through `DSE_DISCOVERY`, takes FIX clients on `DSE_FIX_ADDR` (plain TCP for a reverse proxy to put TLS before, or TLS itself with `DSE_FIX_TLS_CERT` and `DSE_FIX_TLS_KEY`) as `DSE_FIX_COMP_ID`, serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`. `/health` is ready once the gateway has heard of a market from the data service. One thread does all of it (`process.cpp`). A FIX session's orders are cancelled when it ends, and when the gateway stops, if its credential says so.

```
dse-fix-gateway               run until stopped
dse-fix-gateway healthcheck   exit 0 if the running instance answers /health with 200
dse-fix-gateway config-doc    print docs/configuration.md
dse-fix-gateway version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

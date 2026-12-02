# FIX gateway

`dse-fix-gateway`. The only public entry point: it will accept FIX 4.4 sessions, serve the web API and the terminal, check pre-trade risk and fan out market data. Specified in [docs/spec/07-fix-gateway.md](../docs/spec/07-fix-gateway.md) and [docs/spec/08-web-api.md](../docs/spec/08-web-api.md).

The core every way in will share is the library `dse_gateway` under `include/dse/gateway/`: the session API that FIX, the web and the simulator will all go through (an account's lease, its orders to the engine and their reports back), pre-trade risk (what each open order sets aside of its account's cash and shares, and the limits per order and per account), the rate limit of a session, and the fixed words of a refusal. Beside it, `dse_gateway_fix` turns FIX 4.4 messages into the exchange's own and back (`fix_messages.hpp`), against the dictionary in `spec/FIX44.xml`, and keeps the FIX sessions (`fix_server.hpp`: logon with a credential, then QuickFIX's session for each client). Both are tested by themselves (`tests/gateway/`) and not yet used by the binary.

Today the binary is a process skeleton: it reads its configuration ([docs/configuration.md](../docs/configuration.md)), serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`.

```
dse-fix-gateway               run until stopped
dse-fix-gateway healthcheck   exit 0 if the running instance answers /health with 200
dse-fix-gateway config-doc    print docs/configuration.md
dse-fix-gateway version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

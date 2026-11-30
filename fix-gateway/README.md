# FIX gateway

`dse-fix-gateway`. The only public entry point: it will accept FIX 4.4 sessions, serve the web API and the terminal, check pre-trade risk and fan out market data. Specified in [docs/spec/07-fix-gateway.md](../docs/spec/07-fix-gateway.md) and [docs/spec/08-web-api.md](../docs/spec/08-web-api.md).

Today the binary is a process skeleton: it reads its configuration ([docs/configuration.md](../docs/configuration.md)), serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`.

```
dse-fix-gateway               run until stopped
dse-fix-gateway healthcheck   exit 0 if the running instance answers /health with 200
dse-fix-gateway config-doc    print docs/configuration.md
dse-fix-gateway version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

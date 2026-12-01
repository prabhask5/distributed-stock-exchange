# Data service

`dse-data-service`. The system of record: it will keep accounts and credentials, instruments and markets, executions, trades, candles and last prices, and serve reference data, history and order status. Specified in [docs/spec/06-data-service.md](../docs/spec/06-data-service.md).

Its storage is the library `dse_data` under `include/dse/data/`: SQLite in WAL mode with errors as values, the schema migrations of `migrations/` built into the binary and applied at start, the seed of `deploy/seed/` (the markets and instruments an empty database starts with), and the store, in which one thread writes in batched transactions and readers have connections of their own. It is tested in `tests/data/` and not yet wired into the binary.

Today the binary is a process skeleton: it reads its configuration ([docs/configuration.md](../docs/configuration.md)), serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`.

```
dse-data-service               run until stopped
dse-data-service healthcheck   exit 0 if the running instance answers /health with 200
dse-data-service config-doc    print docs/configuration.md
dse-data-service version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

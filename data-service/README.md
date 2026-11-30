# Data service

`dse-data-service`. The system of record: it will keep accounts and credentials, instruments and markets, executions, trades, candles and last prices, and serve reference data, history and order status. Specified in [docs/spec/06-data-service.md](../docs/spec/06-data-service.md).

Today the binary is a process skeleton: it reads its configuration ([docs/configuration.md](../docs/configuration.md)), serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`.

```
dse-data-service               run until stopped
dse-data-service healthcheck   exit 0 if the running instance answers /health with 200
dse-data-service config-doc    print docs/configuration.md
dse-data-service version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

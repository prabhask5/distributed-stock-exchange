# Data service

`dse-data-service`. The system of record: it keeps instruments and markets and serves them as reference data; it will keep accounts and credentials, executions, trades, candles and last prices, and serve history and order status. Specified in [docs/spec/06-data-service.md](../docs/spec/06-data-service.md).

At start it opens (or creates) `dse.db` in `DSE_DATA_DIR`, brings its schema up to date, loads the seed from `DSE_SEED_DIR` if the database has no reference data, runs the embedded discovery server unless `DSE_DISCOVERY_SERVER` is `off`, publishes every market and instrument on `dse.ref.v1`, and answers requests on `dse.rpc.request.v1`. `/health` is `ok` when all of that is up. `DSE_SEED=reset` starts from an empty database every time.

Its storage is the library `dse_data` under `include/dse/data/`: SQLite in WAL mode with errors as values, the schema migrations of `migrations/` built into the binary, the seed of `deploy/seed/` (the markets and instruments an empty database starts with), and the store, in which one thread writes in batched transactions and readers have connections of their own. `dse_data_service` is the service around it: reference data, the answers to requests, and the process. Tests are in `tests/data/` and `tests/integration/data_service_test.cpp`.

The configuration is in [docs/configuration.md](../docs/configuration.md).

```
dse-data-service               run until stopped
dse-data-service healthcheck   exit 0 if the running instance answers /health with 200
dse-data-service config-doc    print docs/configuration.md
dse-data-service version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (the health address is in use, the data directory cannot be used, an empty database has no usable seed), 2 for invalid arguments or configuration.

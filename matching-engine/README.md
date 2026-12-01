# Matching engine

`dse-matching-engine`. Owns one or more markets: it will sequence, journal and match their orders, run auctions, price bands and halts, and publish execution reports and market data. Specified in [docs/spec/04-matching-engine.md](../docs/spec/04-matching-engine.md) and [docs/spec/05-market-rules.md](../docs/spec/05-market-rules.md).

The matching core is the library `dse_engine` under `include/dse/engine/`: books, order types and the rules of spec 05 (price-time matching, the trading day with its opening, closing and reopening crosses, price bands, limit state, pauses, halts and the operator's commands), with no messaging and no clock. Around it, also in the library: the sequencer that stamps inputs and journals them in group commits, the journal with its snapshots and recovery, the rings between threads and the idle strategy, and the publisher that numbers the outputs, writes them to DDS, retransmits what a consumer missed and publishes each book's snapshot. All of it is tested against a reference model and by replay and kill tests (`tests/engine/`, `tests/recovery/`), benchmarked (`scripts/bench.sh`), and not yet wired into the binary.

Today the binary is a process skeleton: it reads its configuration ([docs/configuration.md](../docs/configuration.md)), serves `/health` and `/metrics` on `DSE_HEALTH_ADDR`, and stops cleanly on `SIGTERM` or `SIGINT`.

```
dse-matching-engine               run until stopped
dse-matching-engine healthcheck   exit 0 if the running instance answers /health with 200
dse-matching-engine config-doc    print docs/configuration.md
dse-matching-engine version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use), 2 for invalid arguments or configuration.

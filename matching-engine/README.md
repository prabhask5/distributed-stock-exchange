# Matching engine

`dse-matching-engine`. Owns one or more markets: it sequences, journals and matches their orders, runs auctions, price bands and halts, and publishes execution reports and market data. In full in [docs/architecture/matching-engine.md](../docs/architecture/matching-engine.md) and [docs/architecture/market-rules.md](../docs/architecture/market-rules.md).

The matching core is the library `dse_engine` under `include/dse/engine/`: books, order types and the rules of [Market rules](../docs/architecture/market-rules.md) (price-time matching, the trading day with its opening, closing and reopening crosses, price bands, limit state, pauses, halts and the operator's commands), with no messaging and no clock. Around it, also in the library: the sequencer that stamps inputs and journals them in group commits, the journal with its snapshots and recovery, the rings between threads and the idle strategy, and the publisher that numbers the outputs, writes them to DDS, retransmits what a consumer missed and publishes each book's snapshot. All of it is tested against a reference model and by replay and kill tests (`tests/engine/`, `tests/recovery/`) and benchmarked (`tests/bench/run.sh`).

The binary (`src/process.cpp`) runs those parts on their threads. It needs a data service to start: it waits for the reference data of its markets (`DSE_MARKETS`, by name, or every market), refuses to start if another engine already owns one of them, and in an empty `DSE_DATA_DIR` begins from the data service's last prices. After that its state is its own: `journal/` and `snapshots/` in the data directory, from which every later start recovers, so the directory must be a volume that outlives the container. `/health` says `starting: reference data`, `starting: market ownership`, `starting: prices`, `starting: recovery`, then `ok`. Its options are in [docs/configuration.md](../docs/configuration.md): threads, idle strategy, processor pinning, journal and snapshot settings.

```
dse-matching-engine               run until stopped
dse-matching-engine healthcheck   exit 0 if the running instance answers /health with 200
dse-matching-engine config-doc    print docs/configuration.md
dse-matching-engine version       print the version
```

Exit status: 0 after a clean stop, 1 for a failure at run time (for example the health address is in use, or the journal can no longer be written), 2 for invalid arguments or configuration, which includes a market that another engine owns.

# Reference: the previous implementation

`original/` is the exchange as it was before the rebuild, kept only so that its features can be ported. It shows which features existed, not how they must behave; the specification decides that. Nothing here is built or tested, and each part is deleted when the specification section that replaces it is implemented. The whole directory is gone at release.

Already ported and deleted: the FIX-shaped DDS message types and the DDS participant set-up (spec [03](../docs/spec/03-messaging.md): `idl/`, `common/` `dse_dds`); the engine's order book, orders, matching, and its publishing of execution reports and market data (specs [04](../docs/spec/04-matching-engine.md) and [05](../docs/spec/05-market-rules.md): `matching-engine/include/dse/engine/`); the engine's process with its DDS listeners and writers (spec [04](../docs/spec/04-matching-engine.md), `matching-engine/src/process.cpp`); the data service with its schema and seed (spec [06](../docs/spec/06-data-service.md): `data-service/`, `deploy/seed/`); the FIX gateway (its QuickFIX acceptor, FIX-to-DDS translation and file logs), its FIX 4.4 dictionary, the shared helpers (logging, an LRU cache, a locked queue, FIX/DDS conversions), the logging configuration, and the old build and documentation (spec [07](../docs/spec/07-fix-gateway.md): `fix-gateway/`, `common/`).

Not kept: the generated FastDDS C++ (regenerated from the new IDL), the Python generator that produced the old IDL from the FIX dictionary, the committed SQLite database, the script that built every dependency from tarballs, and the start and stop scripts that depended on it.

| In `original/` | What it was | Replaced by |
|---|---|---|
| `mock-stock-exchange/config/` | INI files of a 3-gateway, 3-engine, 2-data-service topology | Specs [02](../docs/spec/02-architecture.md), [12](../docs/spec/12-deployment.md) (`deploy/compose.topology.yml`) |

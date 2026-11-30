# Reference: the previous implementation

`original/` is the exchange as it was before the rebuild, kept only so that its features can be ported. It shows which features existed, not how they must behave; the specification decides that. Nothing here is built or tested, and each part is deleted when the specification section that replaces it is implemented. The whole directory is gone at release.

Not kept: the generated FastDDS C++ (regenerated from the new IDL), the Python generator that produced the old IDL from the FIX dictionary, the committed SQLite database, the script that built every dependency from tarballs, and the start and stop scripts that depended on it.

| In `original/` | What it was | Replaced by |
|---|---|---|
| `matching-engine/src/` | Order book, matching, market-data and execution-report publishing | Specs [04](../docs/spec/04-matching-engine.md), [05](../docs/spec/05-market-rules.md) |
| `data-service/src/` | In-memory SQLite, authentication, security list, market-data snapshots, order mass status | Spec [06](../docs/spec/06-data-service.md) |
| `fix-gateway/src/` | QuickFIX acceptor, FIX-to-DDS translation, file logs | Specs [07](../docs/spec/07-fix-gateway.md), [08](../docs/spec/08-web-api.md) |
| `fix-gateway/spec/Fix44.xml` | The FIX 4.4 dictionary the gateway loaded | Spec [07](../docs/spec/07-fix-gateway.md) |
| `library/dds/idl/*.idl`, `library/dds/specs/` | FIX-shaped DDS message types and the requirements they were generated from | Spec [03](../docs/spec/03-messaging.md) |
| `library/*.hpp` | DDS participant set-up, logging helpers, an LRU cache, a locked queue, FIX/DDS conversions | `common/`; specs [02](../docs/spec/02-architecture.md), [03](../docs/spec/03-messaging.md) |
| `schema-and-seed.sql` | The database schema and the mock users and instruments | Spec [06](../docs/spec/06-data-service.md) (`deploy/seed/`) |
| `mock-stock-exchange/config/`, `config/log4cxx.xml` | INI files of a 3-gateway, 3-engine, 2-data-service topology; logging configuration | Specs [02](../docs/spec/02-architecture.md), [12](../docs/spec/12-deployment.md) (`deploy/compose.topology.yml`) |
| `CMakeLists.txt`, `README.md`, component `README.md` files | The old build and documentation | The top-level build and documentation |

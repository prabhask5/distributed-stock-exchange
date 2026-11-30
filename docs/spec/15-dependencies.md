# 15 — Dependencies

Every dependency has a line here saying why; adding one means adding its line in the same pull request. C++ dependencies come from the vcpkg manifest (`vcpkg.json`, baseline pinned) and are baked into the toolchain image.

## C++

| Dependency | Why | Replaces |
|---|---|---|
| Fast DDS 3.x, Fast CDR, `fastddsgen` | Inter-node messaging (spec 03) | same, upgraded and configured for Discovery Server |
| QuickFIX (C++) | FIX 4.4 session layer (spec 07) | same; file logs and stores replaced |
| uWebSockets (+ uSockets) | HTTP and WebSocket server on an event loop, among the fastest available | new |
| glaze | JSON (de)serialization and JSON Schema from C++ structs | new |
| SQLite 3 | Data service storage, WAL mode | same, used on disk instead of in memory |
| quill | Asynchronous low-latency logging; the hot path only enqueues | log4cxx (and APR) |
| toml++ | Optional configuration file | Boost.PropertyTree INI files |
| ankerl::unordered_dense | Fast hash maps outside the engine's custom id map | `std::unordered_map` |
| mimalloc | Allocator for the services | glibc malloc |
| libsodium or Argon2 reference library | argon2id hashing | plaintext passwords |
| OpenSSL | TLS for the optional built-in FIX TLS and the OAuth client | new |
| HdrHistogram_c | Latency histograms for metrics and benchmarks | new |
| GoogleTest, RapidCheck, Google Benchmark | Tests and benchmarks | none existed |

Removed: Boost (program options and property tree no longer needed), log4cxx, APR and APR-util, the Python IDL generator (`library/dds/gentools`), the committed SQLite database and the hand-rolled build script that compiled every dependency from tarballs.

## Web (`web/`)

Preact, `@preact/signals`, Vite, TypeScript, TradingView Lightweight Charts, Vitest, Playwright, `@axe-core/playwright`, eslint, prettier, knip, `json-schema-to-typescript` (generation only). Nothing else without a line here.

## Test-only

Python 3 with `simplefix` and `pytest` (FIX tests); QuickFIX/J (FIX client compatibility, in a test container).

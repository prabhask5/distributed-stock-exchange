# 15 — Dependencies

Every dependency has a line here saying why; adding one means adding its line in the same pull request. C++ dependencies come from the vcpkg manifest (`vcpkg.json`, baseline pinned) and are baked into the toolchain image. A dependency enters `vcpkg.json` in the change that first uses it, so the manifest never lists one that nothing links.

## C++

| Dependency | Why | Replaces |
|---|---|---|
| Fast DDS 3.x, Fast CDR, `fastddsgen` | Inter-node messaging (spec 03). Both come from overlay ports in `deploy/vcpkg-ports`, the vcpkg ports plus our patches: one for Fast CDR (spec 03, hostile padding), which is also a release ahead of vcpkg's (hostile lengths), two for Fast DDS (spec 03, the port of a killed process, and what a skipped reader is told), each to be dropped when a release contains its fix | same, upgraded and configured for Discovery Server |
| QuickFIX (C++) 1.16.0 | FIX 4.4 session layer (spec 07) | same; file logs and stores replaced |
| uWebSockets 20.81.0 (+ uSockets 0.8.8) | HTTP and WebSocket server on an event loop, among the fastest available | new |
| glaze 9.1.0 | JSON (de)serialization and JSON Schema from C++ structs | new |
| SQLite 3 | Data service storage, WAL mode | same, used on disk instead of in memory |
| quill | Asynchronous low-latency logging; the hot path only enqueues | log4cxx (and APR) |
| toml++ | Optional configuration file | Boost.PropertyTree INI files |
| ankerl::unordered_dense | Fast hash maps outside the engine's custom id map | `std::unordered_map` |
| mimalloc 3.6.1 | Allocator for the services | glibc malloc |
| libsodium | argon2id hashing of credentials (`crypto_pwhash`), and random tokens | plaintext passwords |
| OpenSSL | TLS for the optional built-in FIX TLS and the OAuth client | new |
| HdrHistogram_c | Latency histograms for metrics and benchmarks | new |
| GoogleTest, RapidCheck, Google Benchmark | Tests and benchmarks | none existed |

Removed: Boost (program options and property tree no longer needed), log4cxx, APR and APR-util, the Python IDL generator (`library/dds/gentools`), the committed SQLite database and the hand-rolled build script that compiled every dependency from tarballs.

## Web (`web/`)

Preact, `@preact/signals`, Vite with `@preact/preset-vite` (JSX transform and fast refresh for Preact), TypeScript, TradingView Lightweight Charts, Vitest, Playwright, `@axe-core/playwright`, eslint with `@eslint/js` and `typescript-eslint` (its rule sets and the TypeScript parser), prettier, knip, `@types/node` (the browser tests start a process), `@fontsource/ibm-plex-sans` (the terminal's one typeface, OFL-1.1, served from the gateway like every other file: nothing is fetched from anyone else). The API's TypeScript types are written by `scripts/gen-api.py` from the gateway's JSON Schema, with no package for it. Nothing else without a line here.

## Toolchain image

Tools, not linked into anything: clang, lld, clang-tidy and clang-format 19; CMake, Ninja, ccache; vcpkg; cmake-format; shellcheck (the scripts are code too); Python 3 (the link check, the generators, the FIX and web API tests); Node and pnpm. Versions are pinned by the image (spec 12).

## Test-only

Python 3 with `simplefix` (1.0.17, from PyPI: Debian has no package of it) and `pytest` (8.3.5, Debian's) for the FIX tests; QuickFIX/J 3.0.2 with Apache MINA 2.2.9 and SLF4J 2.0.18 (the FIX client the gateway is tested against, spec 07; jars from Maven Central held to their checksums, in the toolchain image under `/opt/quickfixj`), and a JDK (Debian's default, OpenJDK 21) to build that client.

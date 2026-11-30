# Changelog

Notable changes to the exchange. The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and versions follow [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## Unreleased

### Added

- The three services (`dse-matching-engine`, `dse-data-service`, `dse-fix-gateway`) as processes that read their configuration from the environment and an optional TOML file, serve `/health` and `/metrics`, answer a `healthcheck` subcommand and stop cleanly on `SIGTERM`.
- A pinned toolchain image, CMake presets, the vcpkg manifest, and `scripts/ci.sh`, which runs every CI stage with only Docker installed.
- The web workspace skeleton under `web/`.

### Changed

- The project is being rebuilt from the specification in `docs/spec/`. The previous implementation is kept under `reference/original/` until its parts are ported.

# 14 — Testing and CI

The original project had no tests. Every behaviour in this specification has one, and all tests live under `tests/` (enforced by `scripts/check-tests-location.sh`).

## Layers

| Layer | Where | Tools | What |
|---|---|---|---|
| Unit | `tests/unit/<component>/`, `tests/web/`, `tests/scripts/` | GoogleTest; Vitest for the web app; shell for the repository's own check scripts, each run against a fixture repository | Pure functions and single classes |
| Property and model-based | `tests/engine/`, `tests/property/` | RapidCheck; the reference matcher (`tests/engine/model`) on seeded random streams, with failing streams cut down and kept in `tests/engine/regressions/` | Engine vs model, risk invariants, idempotency, candles, leases |
| Rules | `tests/engine/rules/*.toml` | data-driven GoogleTest; the cases are lines of the text form in `tests/engine/support/outputs.hpp` | Spec 05, one case per rule |
| Replay and recovery | `tests/engine/replay/`, `tests/recovery/` | GoogleTest + process harness | Byte-identical replay; kill -9 loops for the engine and data service |
| Integration | `tests/integration/` | GoogleTest + a process harness that starts real binaries on real FastDDS (loopback) | Topologies, discovery orders, gaps, leases, compatibility |
| FIX | `tests/fix/` | Python (`simplefix`, `pytest`) and QuickFIX/J | Session and application conformance, golden messages |
| Web API | `tests/api/` | Vitest over a running gateway | HTTP and WebSocket contracts, auth with the fake GitHub, authorization |
| End to end | `tests/e2e/` | Playwright (Chromium, Firefox, WebKit) against `deploy/compose.yml` | Every UI feature, visual baselines, accessibility, performance traces |
| Fuzz | `tests/fuzz/` | libFuzzer | FIX decoding, JSON messages, WebSocket frames, journal records, IDL decoding (`wire_decode`), the health listener's HTTP parser (`http_request`), the configuration file (`config_toml`); corpora committed (minimized) |
| Benchmarks | `tests/bench/` | Google Benchmark, `dse-loadgen` | Spec 11 |
| Deployment | `tests/deploy/` | shell + Docker | Image checks, single-node Swarm, rollback, port scan |

Fakes: `tests/fakes/github` (OAuth), a fake clock injected through the sequencer and the gateway's timers, a fake data service for engine tests, and a DDS loopback harness (`tests/fakes/dds_loopback`: a private discovery server on a free loopback port for each test, with Fast DDS's delivery inside one process turned off so that everything crosses a transport). `tests/probe` builds `dse-dds-probe`, a stand-in for the services on the DDS domain that the Docker network tests and the compatibility harness run as processes. No test touches the network outside the machine or the real system of the machine (no host Docker daemon except in the `images` and `e2e` jobs, which run on throwaway CI runners). Starting the toolchain container to build and test inside it is not a test touching the daemon: it is how `scripts/ci.sh` runs anywhere.

C++ tests are registered with CTest and labelled by layer (`unit`, `integration`, …); a stage runs its labels. The web tests live in `tests/web/`, outside the pnpm workspace, so Vitest runs with the repository as its root and its API as globals. A skipped or focused test carries `reason: …` on the same line (`check-hygiene.sh`).

Coverage is reported (llvm-cov) on every pull request; the engine and the gateway's risk code must stay at or above 90 % line coverage.

## CI (`.github/workflows/ci.yml`)

Modelled on the owner's other public projects: one workflow, small focused jobs, and a final **`required`** job that the branch ruleset requires.

| Job | Runs |
|---|---|
| `static` | clang-format, clang-tidy (on changed files; full nightly), cmake-format, eslint, prettier, knip, `check-generated.sh` (IDL, API types, configuration doc), `check-tests-location.sh`, `check-hygiene.sh`, docs link check, Actions pinned |
| `build` | toolchain image pull, `release` and `debug` presets, uploads binaries for later jobs |
| `unit` | unit, property, rules, replay |
| `sanitizers` | ASan+UBSan build running unit, property and integration; TSan build running the threaded tests |
| `fuzz` | each fuzz target for 60 s from the committed corpus |
| `integration` | real FastDDS topologies, recovery loops |
| `compat` | N-1 ↔ N (when `idl/`, the journal or migrations change, and nightly) |
| `fix` | FIX conformance against the built gateway |
| `api` | web API tests |
| `e2e` | matrix of browsers, Playwright against docker compose; uploads traces and the HTML report |
| `images` | discovery on a Docker bridge and a Swarm overlay network (`tests/deploy/discovery-test.sh`); builds the three images, `check-image.sh`, all-in-one smoke, single-node Swarm deployment and rollback tests |
| `budgets` | benchmarks against `budgets.toml`; posts the comparison comment |
| `required` | succeeds only if every job above succeeded or was legitimately skipped |

Other workflows: `toolchain.yml` (build, push and pin the toolchain image when its inputs change), `nightly.yml` (soak, long fuzzing, full clang-tidy, full compatibility), `release.yml` (on `v*`: multi-arch images, attestations, GitHub release with notes from the changelog), Dependabot.

`scripts/ci.sh [stage…]` runs the same stages locally; each CI job runs one stage. The stages that compile or run the code execute inside the toolchain image (the script starts the container itself when it is not already inside one); `e2e` and `images` drive Docker themselves and run on the host, building what they test in the toolchain image first. A stage whose subject does not exist yet says so and passes.

CMake presets: `dev` (optimized, assertions on, debug information; the everyday build and the one the `unit` and `integration` stages test), `debug` (unoptimized), `release` (what the images ship: `-O3`, link-time optimization), `asan` (AddressSanitizer and UndefinedBehaviorSanitizer), `tsan`, and `fuzz` (libFuzzer targets only). Sanitizer findings abort, so they fail the test that hit them.

clang-tidy runs with warnings as errors on the files changed since `main` (every file nightly, or with `DSE_TIDY=full`). The check set is in `.clang-tidy`: the `bugprone`, `clang-analyzer`, `concurrency`, `cppcoreguidelines`, `misc`, `modernize`, `performance`, `portability` and `readability` groups, minus the checks listed there with the reason (aliases, checks that fight POSIX socket code or test macros, and checks that take minutes per file).

## Acceptance criteria

- [ ] All jobs exist and the `required` job gates merges (verified on the first pull request after the ruleset is set).
- [ ] A deliberately broken change for each category (format, generated drift, failing rule, sanitizer error, fuzz crash, budget overrun, image too large) fails the matching job (checked once with throwaway branches, recorded in the pull request).
- [ ] CI wall time for a typical pull request ≤ 20 minutes with caches warm.

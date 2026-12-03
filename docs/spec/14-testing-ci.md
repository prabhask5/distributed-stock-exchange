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
| Web API | `tests/fix/` (with FIX), `tests/contract/`, `tests/web/` | The same Python harness that starts the three binaries, with a small WebSocket client; the examples of the contract read by GoogleTest and by Vitest | HTTP and WebSocket contracts, auth with the fake GitHub (`tests/fakes/github`), authorization. One harness that starts an exchange is enough: a browser-side runner comes with the terminal's end-to-end tests |
| End to end | `tests/e2e/` | Playwright (Chromium, Firefox, WebKit; the browsers are in the toolchain image) | Every UI feature, visual baselines, accessibility, performance traces. Two kinds: against **the fake exchange** (`tests/fakes/exchange`: a real HTTP and WebSocket server in Node that serves the built terminal with the gateway's headers and speaks spec 08 with a market that is always the same), which is what the screenshots and the terminal's own behaviour are tested with; and against **the three real services** of `dse-all-in-one` serving the built terminal (`real.spec.ts`), for what is only true end to end. Five projects: Chromium, Firefox and WebKit at a desk, Chromium and WebKit as phones; screenshots are Chromium's. Two tests run at a time, each with a browser and an exchange of its own; more, and on a 4-processor runner what is right comes late. The fake is a server and not routes installed in the page: the terminal's WebSocket lives in a worker, and a server answers it whatever opens it. Every test fails if the browser reports an error, a refusal under the content security policy included |
| Fuzz | `tests/fuzz/` | libFuzzer | FIX decoding, JSON messages, WebSocket frames, journal records, IDL decoding (`wire_decode`), the health listener's HTTP parser (`http_request`), the configuration file (`config_toml`); corpora committed (minimized) |
| Benchmarks | `tests/bench/` | Google Benchmark, `dse-loadgen` | Spec 11 |
| Deployment | `tests/deploy/` | shell + Docker | Image checks, single-node Swarm, rollback, port scan |

Fakes: `tests/fakes/github` (OAuth), a fake clock injected through the sequencer and the gateway's timers, a fake data service for engine tests, and a DDS loopback harness (`tests/fakes/dds_loopback`: a private discovery server on a free loopback port for each test, with Fast DDS's delivery inside one process turned off so that everything crosses a transport). `tests/probe` builds `dse-dds-probe`, a stand-in for the services on the DDS domain that the Docker network tests and the compatibility harness run as processes. No test touches the network outside the machine or the real system of the machine (no host Docker daemon except in the `images` and `e2e` jobs, which run on throwaway CI runners). Starting the toolchain container to build and test inside it is not a test touching the daemon: it is how `scripts/ci.sh` runs anywhere.

C++ tests are registered with CTest and labelled by layer (`unit`, `integration`, …); a stage runs its labels. The web tests live in `tests/web/`, outside the pnpm workspace, so Vitest runs with the repository as its root and its API as globals. A skipped or focused test carries `reason: …` on the same line (`check-hygiene.sh`).

Coverage is reported (llvm-cov) on every pull request; the engine and the gateway's risk code must stay at or above 90 % line coverage.

## CI (the shared pipeline, `tests/ci.toml`)

CI is the owner's shared pipeline ([prabhask5/standards](https://github.com/prabhask5/standards)), called by `.github/workflows/ci.yml` on pull requests and pushes to `main`. Its stages are in `tests/ci.toml`, one per stage of `scripts/ci.sh`, and its **`ci / required`** check, which fails unless every stage succeeded, is the one check the branch ruleset requires. The pipeline also fails when a test file is outside `tests/` or no stage covers it (`[sync]` names what counts as a test here: `*_test.cpp`, `*-test.sh`, `*.test.ts(x)`, `*_fuzz.cpp`), reports a stage that passed on its retry as flaky, and notifies the owner.

| Stage | Runs |
|---|---|
| `static` | clang-format, clang-tidy (on changed files; full nightly), cmake-format, eslint, prettier, knip, `check-generated.sh` (IDL, API types, configuration doc), `check-tests-location.sh`, `check-hygiene.sh`, docs link check, Actions pinned, the toolchain pin |
| `build` | the `release` and `debug` presets |
| `unit` | unit, property, rules, replay |
| `sanitizers` | ASan+UBSan build running unit, property and integration; TSan build running the threaded tests. Races that ThreadSanitizer reports inside an outside library, with no frame of ours, are listed one function to an entry in `tests/tsan.supp`, each with the test it was seen in |
| `fuzz` | each fuzz target for 60 s from the committed corpus; new crashes uploaded |
| `integration` | real FastDDS topologies, recovery loops |
| `compat` | N-1 ↔ N |
| `fix` | FIX conformance against the built gateway, and the web API against the same three binaries |
| `e2e` | `scripts/e2e.sh`: builds the terminal and runs the browser tests, in the toolchain image |
| `images` | discovery on a Docker bridge and a Swarm overlay network (`tests/deploy/discovery-test.sh`); builds the three images and holds them to spec 12 and their size budgets (`scripts/check-image.sh`, which also runs the gateway's image as the whole exchange); `deploy/compose.yml` brought up (`tests/deploy/compose-test.sh`); three Swarm services with a failed update rolled back and the gateway replaced under load (`tests/deploy/swarm-test.sh`); FIX over TLS through Traefik (`tests/deploy/traefik-test.sh`) |
| `budgets` | benchmarks against `budgets.toml` |
| nightly | clang-tidy on every file (`static-full`), 100 minutes of fuzzing shared equally by the targets (`fuzz-long`, `DSE_FUZZ_BUDGET`), the soak, and the full compatibility run |

Other workflows: `toolchain.yml` (when an input of the toolchain image changes: build, push and pin it, then run CI on the new commit), `release.yml` (on `v*`: multi-arch images, attestations, GitHub release with notes from the changelog), Dependabot. Each stage pulls the toolchain image `deploy/toolchain.ref` pins from GHCR.

`scripts/ci.sh [stage…]` runs the same stages locally; each CI job runs one stage. The stages that compile or run the code execute inside the toolchain image (the script starts the container itself when it is not already inside one); `e2e` and `images` drive Docker themselves and run on the host, building what they test in the toolchain image first. A stage whose subject does not exist yet says so and passes.

CMake presets: `dev` (optimized, assertions on, debug information; the everyday build and the one the `unit` and `integration` stages test), `debug` (unoptimized), `release` (what the images ship: `-O3`, link-time optimization), `asan` (AddressSanitizer and UndefinedBehaviorSanitizer), `tsan`, and `fuzz` (libFuzzer targets only). Sanitizer findings abort, so they fail the test that hit them.

clang-tidy runs with warnings as errors on the files changed since `main` (every file nightly, or with `DSE_TIDY=full`). The check set is in `.clang-tidy`: the `bugprone`, `clang-analyzer`, `concurrency`, `cppcoreguidelines`, `misc`, `modernize`, `performance`, `portability` and `readability` groups, minus the checks listed there with the reason (aliases, checks that fight POSIX socket code or test macros, and checks that take minutes per file).

## Acceptance criteria

- [ ] All stages exist and `ci / required` gates merges (verified on the first pull request after the ruleset is set).
- [ ] A deliberately broken change for each category (format, generated drift, failing rule, sanitizer error, fuzz crash, budget overrun, image too large) fails the matching job (checked once with throwaway branches, recorded in the pull request).
- [ ] CI wall time for a typical pull request ≤ 20 minutes with caches warm.

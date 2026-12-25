# 14 — Testing and CI

The original project had no tests. Every behaviour in this specification has one, and all tests live under `tests/` (CI fails on one that no suite runs).

## Layers

| Layer | Where | Tools | What |
|---|---|---|---|
| Unit | `tests/unit/<component>/`, `tests/web/` | GoogleTest; Vitest for the web app | Pure functions and single classes |
| Property and model-based | `tests/engine/`, `tests/property/` | RapidCheck; the reference matcher (`tests/engine/model`) on seeded random streams, with failing streams cut down and kept in `tests/engine/regressions/` | Engine vs model, risk invariants, idempotency, candles, leases |
| Rules | `tests/engine/rules/*.toml` | data-driven GoogleTest; the cases are lines of the text form in `tests/engine/support/outputs.hpp` | Spec 05, one case per rule |
| Replay and recovery | `tests/engine/replay/`, `tests/recovery/` | GoogleTest + process harness | Byte-identical replay; kill -9 loops for the engine and data service |
| Integration | `tests/integration/` | GoogleTest + a process harness that starts real binaries on real FastDDS (loopback) | Topologies, discovery orders, gaps, leases, compatibility |
| FIX | `tests/fix/` | Python (`simplefix`, `pytest`) and QuickFIX/J | Session and application conformance, golden messages |
| Web API | `tests/fix/` (with FIX), `tests/contract/`, `tests/web/` | The same Python harness that starts the three binaries, with a small WebSocket client; the examples of the contract read by GoogleTest and by Vitest | HTTP and WebSocket contracts, auth with the fake GitHub (`tests/fakes/github`), authorization. One harness that starts an exchange is enough: a browser-side runner comes with the terminal's end-to-end tests |
| End to end | `tests/e2e/` | Playwright (Chromium, Firefox, WebKit; standards installs them) | Every UI feature, visual baselines, accessibility, performance traces. Two kinds: against **the fake exchange** (`tests/fakes/exchange`: a real HTTP and WebSocket server in Node that serves the built terminal with the gateway's headers and speaks spec 08 with a market that is always the same), which is what the screenshots and the terminal's own behaviour are tested with; and against **the three real services** of `dse-all-in-one` serving the built terminal (`real.spec.ts`), for what is only true end to end. Five projects: Chromium, Firefox and WebKit at a desk, Chromium and WebKit as phones; screenshots are Chromium's. Two tests run at a time, each with a browser and an exchange of its own; more, and on a 4-processor runner what is right comes late. The fake is a server and not routes installed in the page: the terminal's WebSocket lives in a worker, and a server answers it whatever opens it. Every test fails if the browser reports an error, a refusal under the content security policy included |
| Fuzz | `tests/fuzz/` | libFuzzer | FIX decoding, JSON messages, WebSocket frames, journal records, IDL decoding (`wire_decode`), the health listener's HTTP parser (`http_request`), the configuration file (`config_toml`); corpora committed (minimized) |
| Benchmarks | `tests/bench/` | Google Benchmark, `dse-loadgen` | Spec 11 |
| Deployment | `tests/deploy/` | shell + Docker | Image checks, single-node Swarm, rollback, port scan |

Fakes: `tests/fakes/github` (OAuth), a fake clock injected through the sequencer and the gateway's timers, a fake data service for engine tests, and a DDS loopback harness (`tests/fakes/dds_loopback`: a private discovery server on a free loopback port for each test, with Fast DDS's delivery inside one process turned off so that everything crosses a transport). `tests/probe` builds `dse-dds-probe`, a stand-in for the services on the DDS domain that the Docker network tests and the compatibility harness run as processes. No test touches the network outside the machine or the real system of the machine (no host Docker daemon except in the `deploy` suite and the image checks, which run on throwaway CI runners). Starting the toolchain container to build and test inside it is not a test touching the daemon: it is how the `standards` command runs a suite anywhere.

C++ tests are registered with CTest and labelled by layer (`unit`, `integration`, …); a suite runs its labels. The web tests live in `tests/web/`, outside the pnpm workspace, so Vitest runs with the repository as its root and its API as globals. A skipped or focused test carries `reason: …` on the same line.

Coverage is reported (llvm-cov) on every pull request; the engine and the gateway's risk code must stay at or above 90 % line coverage.

## CI (standards, `tests/ci.toml`)

CI is [standards](https://github.com/prabhask5/standards), called by `.github/workflows/ci.yml` on pull requests, pushes to `main` and every night. It owns everything around the tests: runners, the toolchain container, caches, retries, reports and hygiene. This repository holds its tests and, in `tests/ci.toml`, what standards cannot see for itself. Its check **`ci / required`** is the one the branch ruleset requires.

| Suite | Runs |
|---|---|
| `cmake-lint`, `js-lint-web` (found) | clang-format, cmake-format, clang-tidy (on changed files; every file at night), eslint, prettier, knip, the TypeScript compiler, the web build |
| `hygiene`, `secrets`, `sync` (found) | leftovers, links, pinned Actions, shell scripts, the words of `[hygiene]`, committed secrets, test files that no suite runs |
| `generated` | `scripts/gen.sh` changes nothing (IDL, API types, configuration doc) |
| `cmake-unit`, `js-unit-web` | unit, property, rules, replay; the web app's |
| `asan`, `tsan` | every C++ test under AddressSanitizer with UndefinedBehaviorSanitizer, and under ThreadSanitizer. Races that ThreadSanitizer reports inside an outside library, with no frame of ours, are listed one function to an entry in `tests/tsan.supp`, each with the test it was seen in |
| `fuzz` | every fuzz target from its committed corpus, 4 minutes shared by all of them (40 at night); an input that breaks one is in the job's artifact |
| `integration` | real FastDDS topologies, recovery loops |
| `compat` | this build ↔ the last release's |
| `fix` | FIX conformance against the built gateway, the web API against the same three binaries, the all-in-one supervisor |
| `e2e-web` (found) | builds the terminal, holds the size of a first visit, and runs the browser tests |
| `image-*` (found) | each component's image against its `image.toml`: spec 12, its size (spec 11), and the gateway's as the whole exchange |
| `deploy` | `tests/deploy/run.sh`: discovery on a Docker bridge and a Swarm overlay network, `deploy/compose.yml`, three Swarm services with a failed update rolled back and the gateway replaced under load, FIX over TLS through Traefik |
| `budgets` | `tests/bench/run.sh` against `budgets.toml`. A number over its budget fails only when the commit the change starts from does better on the same machine: a shared runner's speed is not the change's doing |
| `toolchain-pin` | `deploy/toolchain.ref` and the Dockerfiles name the image of the current inputs |

A test that fails runs once more by itself; one that passes then is reported as flaky, and one that keeps doing so is quarantined until it has passed twenty times.

Two other workflows: `toolchain.yml` builds, pushes and pins the toolchain image when an input of it changes, then runs CI on the new commit; `images.yml` makes the images of a release once its run of CI has passed (spec 12).

`standards check` runs what a change can affect, `standards run <suite> [<test>]` one suite or test as CI does, in the container when it needs it ([docs/development.md](../development.md)).

CMake presets: `dev` (optimized, assertions on, debug information; the everyday build and the one `cmake-unit` and `integration` test), `debug` (unoptimized), `release` (what the images ship: `-O3`, link-time optimization), `asan` (AddressSanitizer and UndefinedBehaviorSanitizer), `tsan`, and `fuzz` (libFuzzer targets only). Sanitizer findings abort, so they fail the test that hit them.

clang-tidy runs with warnings as errors on the files changed since `main` (every file nightly). The check set is in `.clang-tidy`: the `bugprone`, `clang-analyzer`, `concurrency`, `cppcoreguidelines`, `misc`, `modernize`, `performance`, `portability` and `readability` groups, minus the checks listed there with the reason (aliases, checks that fight POSIX socket code or test macros, and checks that take minutes per file).

## Acceptance criteria

- [x] All suites exist and `ci / required` gates merges.
- [x] A deliberately broken change for each category (format, generated drift, failing rule, sanitizer error, fuzz crash, budget overrun, image too large) fails the matching job. Checked once, before 1.0.0, with one pull request that broke all seven (#106, closed): each job said its own.
- [x] CI wall time for a typical pull request ≤ 20 minutes with caches warm: the suites run side by side, the longest of them (`deploy`, then `budgets`) 15 and 11 minutes, when GitHub has a machine free for each. A number over its budget is measured again on the base commit, which adds about 20.

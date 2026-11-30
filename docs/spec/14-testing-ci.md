# 14 — Testing and CI

The original project had no tests. Every behaviour in this specification has one, and all tests live under `tests/` (enforced by `scripts/check-tests-location.sh`).

## Layers

| Layer | Where | Tools | What |
|---|---|---|---|
| Unit | `tests/unit/<component>/` | GoogleTest | Pure functions and single classes |
| Property and model-based | `tests/engine/`, `tests/property/` | RapidCheck + the reference matcher | Engine vs model, risk invariants, idempotency, candles, leases |
| Rules | `tests/engine/rules/*.yaml` | data-driven GoogleTest | Spec 05, one case per rule |
| Replay and recovery | `tests/engine/replay/`, `tests/recovery/` | GoogleTest + process harness | Byte-identical replay; kill -9 loops for the engine and data service |
| Integration | `tests/integration/` | GoogleTest + a process harness that starts real binaries on real FastDDS (loopback) | Topologies, discovery orders, gaps, leases, compatibility |
| FIX | `tests/fix/` | Python (`simplefix`, `pytest`) and QuickFIX/J | Session and application conformance, golden messages |
| Web API | `tests/api/` | Vitest over a running gateway | HTTP and WebSocket contracts, auth with the fake GitHub, authorization |
| End to end | `tests/e2e/` | Playwright (Chromium, Firefox, WebKit) against `deploy/compose.yml` | Every UI feature, visual baselines, accessibility, performance traces |
| Fuzz | `tests/fuzz/` | libFuzzer | FIX decoding, JSON messages, WebSocket frames, journal records, IDL decoding; corpora committed (minimized) |
| Benchmarks | `tests/bench/` | Google Benchmark, `dse-loadgen` | Spec 11 |
| Deployment | `tests/deploy/` | shell + Docker | Image checks, single-node Swarm, rollback, port scan |

Fakes: `tests/fakes/github` (OAuth), a fake clock injected through the sequencer and the gateway's timers, a fake data service for engine tests, and a DDS loopback harness. No test touches the network outside the machine or the real system of the machine (no host Docker daemon except in the `deploy` and `e2e` jobs, which run on throwaway CI runners).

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
| `images` | builds the three images, `check-image.sh`, all-in-one smoke, single-node Swarm deployment and rollback tests |
| `budgets` | benchmarks against `budgets.toml`; posts the comparison comment |
| `required` | succeeds only if every job above succeeded or was legitimately skipped |

Other workflows: `toolchain.yml` (build, push and pin the toolchain image when its inputs change), `nightly.yml` (soak, long fuzzing, full clang-tidy, full compatibility), `release.yml` (on `v*`: multi-arch images, attestations, GitHub release with notes from the changelog), Dependabot.

`scripts/ci.sh [stage…]` runs the same stages locally inside the toolchain image.

## Acceptance criteria

- [ ] All jobs exist and the `required` job gates merges (verified on the first pull request after the ruleset is set).
- [ ] A deliberately broken change for each category (format, generated drift, failing rule, sanitizer error, fuzz crash, budget overrun, image too large) fails the matching job (checked once with throwaway branches, recorded in the pull request).
- [ ] CI wall time for a typical pull request ≤ 20 minutes with caches warm.

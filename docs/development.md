# Development

How to build, test and change the exchange. How what is built works is in [ARCHITECTURE.md](../ARCHITECTURE.md), the rules in [CLAUDE.md](../CLAUDE.md), and the required behaviour in [the spec](spec/README.md). This page lists only commands that exist today; it grows with each milestone.

## Setup

Docker is the only thing a machine needs. Everything that compiles or runs the code does so inside the toolchain image (compiler, CMake, vcpkg with every dependency prebuilt, Node and pnpm); `scripts/ci.sh` starts the container itself.

```bash
git config core.hooksPath .githooks   # hygiene, test locations and links before every push
scripts/ci.sh static unit             # pulls the pinned toolchain image and runs two stages in it
```

The image `scripts/ci.sh` uses is a local `dse-toolchain:<hash>` if you built one, otherwise the one `deploy/toolchain.ref` pins (pulled from GHCR). After changing an input of the image (`deploy/toolchain.Dockerfile`, `vcpkg.json`, `vcpkg-configuration.json`, `deploy/vcpkg-ports/`, `.node-version`, `web/package.json`'s pnpm), build it locally with `scripts/build-toolchain.sh`; on a pull request, the toolchain workflow builds, publishes and pins it for you.

## Commands

| Command                                     | What it does                                                                                   |
| ------------------------------------------- | ---------------------------------------------------------------------------------------------- |
| `scripts/ci.sh`                             | Every stage CI runs, in the toolchain image                                                    |
| `scripts/ci.sh <stage>…`                    | Some stages: `static build unit sanitizers fuzz integration compat fix budgets e2e images` |
| `scripts/build-toolchain.sh`                | Build the toolchain image for the current inputs (`--print-hash`, `--check-ref`)               |
| `scripts/bench.sh`                          | The benchmarks, compared with `budgets.toml`                                                   |
| `scripts/gen.sh`                            | Regenerate what is committed after changing `idl/` (and the configuration doc)                 |
| `scripts/check-hygiene.sh [--release]`      | Repository hygiene (`--release`: the end state of spec 16)                                     |
| `scripts/check-tests-location.sh`           | Every test lives under `tests/`                                                                |
| `scripts/check-links.py`                    | The relative links in the Markdown files resolve                                               |

Inside the image (`docker run` it, or work in a dev container from it), the CMake presets build and test directly:

```bash
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
ctest --preset dev -L unit            # or -L integration
python3 -m pytest tests/fix           # the FIX suites, against build/dev (DSE_BUILD_DIR for another)
cmake --preset asan && cmake --build --preset asan && ctest --preset asan
pnpm -C web install && pnpm -C web test && pnpm -C web lint
scripts/e2e.sh                          # the terminal in a browser, against tests/fakes/exchange
scripts/e2e.sh --update-snapshots=all   # after a change of the design: the screenshots anew
```

Environment for `scripts/ci.sh`: `DSE_TOOLCHAIN_IMAGE` (use this image), `DSE_TIDY=full` (clang-tidy on every file, not only those changed since `main`), `DSE_FUZZ_SECONDS` (per fuzz target, default 60), `DSE_FUZZ_BUDGET` (seconds for all fuzz targets together, shared equally; the nightly run uses 6000).

## CI

CI is the shared pipeline ([prabhask5/standards](https://github.com/prabhask5/standards)); its stages are in [`tests/ci.toml`](../tests/ci.toml), one per stage of `scripts/ci.sh`, so what CI runs is what you run. Nightly: `static-full` and `fuzz-long`. [Spec 14](spec/14-testing-ci.md) says what each stage proves. Every test file must be covered by a stage; the pre-push hook runs the `[quick]` list (`git push --no-verify` skips it once).

When a pull request changes an input of the toolchain image, `static` fails its pin check until the toolchain workflow has committed the new pin to the branch; that workflow then runs CI on the new commit.

## Making a change

Follow CLAUDE.md §3: read the spec section, write the test first, `scripts/ci.sh` green (with the sanitizer and benchmark stages for engine changes), update the docs, one focused pull request. Merge (squash) when `ci / required` is green.

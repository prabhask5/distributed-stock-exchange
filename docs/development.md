# Development

How to build, test and change the exchange. How it works is in [ARCHITECTURE.md](../ARCHITECTURE.md) and its pages in [docs/architecture/](architecture/), the rules for changing it in [CLAUDE.md](../CLAUDE.md).

## Setup

A machine needs Docker and [the `standards` command](https://github.com/prabhask5/standards#on-your-computer) (Python 3.11). Everything that compiles or runs the code does so inside the toolchain image (compiler, CMake, vcpkg with every dependency prebuilt, Node and pnpm), which `deploy/toolchain.ref` pins; `standards` starts it.

```bash
git config core.hooksPath .githooks   # standards' quick checks before every push
standards run cmake-unit              # pulls the image, builds the `dev` preset in it and runs the unit tests
```

After changing an input of the image (`deploy/toolchain.Dockerfile`, `vcpkg.json`, `vcpkg-configuration.json`, `deploy/vcpkg-ports/`, `.node-version`, `web/package.json`'s pnpm), build it locally with `deploy/toolchain.sh`; on a pull request, the toolchain workflow builds, publishes and pins it for you.

## Commands

| Command                                  | What it does                                                                  |
| ---------------------------------------- | ----------------------------------------------------------------------------- |
| `standards check`                        | What a change can affect, before a push                                       |
| `standards suites`                       | Every suite; [Testing](architecture/testing.md) says what each proves           |
| `standards run <suite> [<test>]`         | One suite, or one test of it, as CI runs it (`asan`, `fuzz`, `fix`, `budgets`…) |
| `standards run generated`                | Regenerate what is committed after changing `idl/` or the API structs (`scripts/gen.sh`) |
| `deploy/toolchain.sh`                    | Build the toolchain image for the current inputs (`--print-hash`, `--check`, `--pin`) |

Inside the image (`docker run` it, or work in a dev container from it), the CMake presets build and test directly:

```bash
cmake --preset dev && cmake --build --preset dev && ctest --preset dev
ctest --preset dev -L unit            # or -L integration
python3 -m pytest tests/fix           # the FIX suites, against build/dev (DSE_BUILD_DIR for another)
pnpm -C web install && pnpm -C web test && pnpm -C web lint
```

The binaries land in `build/<preset>/`. A data service and an engine beside each other, by hand:

```bash
export DSE_DISCOVERY=127.0.0.1:11811
DSE_DATA_DIR=/tmp/dse/data DSE_SEED_DIR="$PWD/deploy/seed" DSE_DISCOVERY_SERVER=$DSE_DISCOVERY \
  DSE_HEALTH_ADDR=127.0.0.1:8081 build/dev/data-service/dse-data-service &
DSE_DATA_DIR=/tmp/dse/engine DSE_HEALTH_ADDR=127.0.0.1:8082 build/dev/matching-engine/dse-matching-engine &
DSE_HEALTH_ADDR=127.0.0.1:8082 build/dev/matching-engine/dse-matching-engine healthcheck   # "ok" once it has its markets
```

`GET /health` on that address says `ok`, `starting: <what>` or `degraded: <why>`; `GET /metrics` is Prometheus text. A service given a configuration with mistakes prints every one and exits with status 2.

The terminal's browser tests run beside the image, on a machine with Node and the browsers (`npx playwright install` in `web/`):

```bash
pnpm -C web e2e                          # against tests/fakes/exchange, and build/dev's services
pnpm -C web e2e --update-snapshots=all   # after a change of the design: the screenshots anew
#   made on Ubuntu 24.04 with fonts-dejavu-core, as CI draws them: another system has other arrows
```

## CI

CI is [standards](https://github.com/prabhask5/standards), which finds this repository's suites; what it cannot see is in [`tests/ci.toml`](../tests/ci.toml). After a push, `standards wait` prints each failure as soon as it is known, with the command that runs it alone.

When a pull request changes an input of the toolchain image, `toolchain-pin` fails until the toolchain workflow has committed the new pin to the branch; that workflow then runs CI on the new commit. GitHub does not let a pull request merge on the checks of a commit its own bot made: push one more commit of yours on top, or have its waiting runs approved on the pull request's page.

## Making a change

Follow [CLAUDE.md](../CLAUDE.md), section 3: read the page of what you touch, write the test first, update the docs. The pull request runs every suite, the sanitizers and benchmarks included.

## Making a release

1. Move the libraries forward: the newest commit of vcpkg as `builtin-baseline` in `vcpkg.json`, and the overlay ports in `deploy/vcpkg-ports` to match. A pull request with that gets its new toolchain image by itself; it is ready when every suite is green.
2. Run the exchange for five hours (`tests/soak`, [Performance](architecture/performance.md)).
3. Make it: `standards release patch` (or `minor`, `major`), the same on the dashboard, or push a tag `v1.2.3`. Every suite runs and the images are built for both architectures beside them. When all of it has passed, the images are put on GHCR and the release is out with the compose file: from then on it can be deployed.

Nothing is changed in the repository for a version: the images are told theirs. The version in `CMakeLists.txt` is what a build from source says, with `+source` behind it.

## Where things are

```
fix-gateway/  matching-engine/  data-service/   the three services
common/       code they share: configuration, logging, metrics, the health listener, the trading schedule, DDS messaging
idl/          the messages between the services, and the C++ generated from them
web/          the website (pnpm workspace)
deploy/       the toolchain image, the all-in-one entrypoint, compose and Traefik examples, the seed data
tests/        every test, benchmark and fuzz target
scripts/      the generators of what is committed
docs/         the guides, and docs/architecture/: how each area works
```

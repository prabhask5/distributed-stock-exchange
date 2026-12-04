#!/usr/bin/env bash
# Builds the web terminal and runs its browser tests (tests/e2e, spec 14) against the fake
# exchange of tests/fakes/exchange.
#
#   scripts/e2e.sh                      run them
#   scripts/e2e.sh --update-snapshots=all   and write every screenshot anew: a design change
#                                           (without `=all` one that differs by less than
#                                           the tests allow is left as it was)
#
# Run it inside the toolchain image (`scripts/ci.sh e2e` does), whose browsers are those of
# the Playwright that web/package.json names. Arguments go to `playwright test`.
set -euo pipefail
cd "$(dirname "$0")/.."

wanted=$(sed -n 's/.*"@playwright\/test": *"\([^"]*\)".*/\1/p' web/package.json)
if [[ "${DSE_PLAYWRIGHT_VERSION:-}" != "$wanted" ]]; then
  echo "e2e: web/package.json names Playwright $wanted and this image has the browsers of" \
    "${DSE_PLAYWRIGHT_VERSION:-none}; change PLAYWRIGHT_VERSION in deploy/toolchain.Dockerfile with it" >&2
  exit 1
fi

pnpm -C web install --frozen-lockfile
pnpm -C web build
# The tests live outside the workspace (spec 14): its packages are found through NODE_PATH.
NODE_PATH="$PWD/web/node_modules" web/node_modules/.bin/playwright test \
  --config tests/e2e/playwright.config.ts "$@"

#!/usr/bin/env bash
# The `continuous_seconds` of a market that is open for as long as a test runs.
#
# A compressed trading day is counted from the epoch (§ Market rules), so one of 24 hours is closed for some
# seconds of each, at a time of day that moves: a test that happened to run then found the market
# closed. This day is a little shorter, and chosen so that it is half over now: it closes in about ten
# hours. For a market with a second each of closed, pre-open and closing call.
#
# The same is in open_day.hpp and in tests/fix/fixclient.py, and in tests/e2e/real.spec.ts.
set -euo pipefail
now=$(date +%s)
echo $((2 * now / (2 * (now / 86000) + 1) - 3))

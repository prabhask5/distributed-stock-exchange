#!/usr/bin/env bash
# Fails when a committed generated file differs from what scripts/gen.sh writes.
set -euo pipefail
exec "$(dirname "$0")/gen.sh" --check

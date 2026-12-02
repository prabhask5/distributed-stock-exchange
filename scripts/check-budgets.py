#!/usr/bin/env python3
"""Holds benchmark results to budgets.toml (docs/spec/11-performance.md).

    scripts/check-budgets.py [--only <prefix> | --except <prefix>] <results file>...

`--only image.` holds the results to the budgets whose names begin so and
`--except image.` to all the others: the images are measured by another stage
than the benchmarks.

A results file has one measurement per line, `<name> <value> <unit>`; the same
name may appear several times (several runs), and its median is what counts.
Prints the comparison and exits 1 when a budget is exceeded or has no
measurement. A latency is known no more finely than the clock that measured
it: the benchmarks print that clock's step as `clock.resolution`, and a
nanosecond budget is exceeded only by more than that step (a fraction of a
nanosecond on the CI runner, some 40 ns in a virtual machine on a laptop).
"""

import statistics
import sys
import tomllib
from pathlib import Path


def main() -> int:
    root = Path(__file__).resolve().parent.parent
    budgets = tomllib.loads((root / "budgets.toml").read_text())["budget"]

    arguments = sys.argv[1:]
    if arguments[:1] == ["--only"]:
        budgets = [budget for budget in budgets if budget["name"].startswith(arguments[1])]
        arguments = arguments[2:]
    elif arguments[:1] == ["--except"]:
        budgets = [budget for budget in budgets if not budget["name"].startswith(arguments[1])]
        arguments = arguments[2:]

    measured: dict[str, list[float]] = {}
    for path in arguments:
        for line in Path(path).read_text().splitlines():
            parts = line.split()
            if len(parts) == 3:
                measured.setdefault(parts[0], []).append(float(parts[1]))

    resolution = statistics.median(measured.pop("clock.resolution", [0.0]))

    failed = False
    print(f"{'measure':<28}{'median':>14}  {'budget':<16}{'runs':>5}")
    for budget in budgets:
        name = budget["name"]
        limit = f"<= {budget['max']:,}" if "max" in budget else f">= {budget['min']:,}"
        values = measured.pop(name, [])
        if not values:
            print(f"{name:<28}{'-':>14}  {limit:<16}{0:>5}  NOT MEASURED")
            failed = True
            continue
        median = statistics.median(values)
        slack = resolution if budget["unit"] == "ns" else 0.0
        within = median <= budget["max"] + slack if "max" in budget else median >= budget["min"]
        verdict = "" if within else "  OVER BUDGET"
        print(f"{name:<28}{median:>14,.0f}  {limit:<16}{len(values):>5}{verdict}  {budget['unit']}")
        failed = failed or not within
    if resolution >= 1:
        print(f"the clock steps by {resolution:.0f} ns; nanosecond budgets allow for one step")
    for name, values in sorted(measured.items()):
        print(f"{name:<28}{statistics.median(values):>14,.0f}  {'(no budget)':<16}{len(values):>5}")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())

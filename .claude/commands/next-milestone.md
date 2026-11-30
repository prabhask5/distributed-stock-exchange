Read CLAUDE.md, docs/milestones.md and docs/agent-workflow.md. Then start the first unchecked milestone (or the next unchecked item of the current one).

Before writing code:
1. List the acceptance criteria (from the spec files the milestone names) that you will turn into tests.
2. List spec ambiguities with the decision you propose; write accepted decisions into the spec.

Then, on a branch named m<N>-<short-name>: write the tests first in tests/, implement until they pass, keep the benchmarks within budgets.toml, extend the end-to-end suite with this milestone's scenarios, do the cleanup pass (scripts/check-hygiene.sh green), keep scripts/ci.sh green, tick the boxes in docs/milestones.md with the test names, and open a pull request describing the criteria covered, measured numbers, spec changes, owner actions, and anything deferred.

Never touch this machine's real system beyond building and testing. Market behaviour follows spec 05; when it is silent, do what a major US equities venue does and write it into the spec. Never commit secrets.

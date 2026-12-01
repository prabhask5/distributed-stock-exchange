# Working on the exchange with an AI agent

The overhaul is built milestone by milestone by an AI coding agent (Claude Code), reviewed by the owner. This file is the contract.

## Every session

1. Read `CLAUDE.md`, `docs/milestones.md`, and the spec files the current milestone names. Read `reference/original/` only for the parts you are porting; it shows which features existed, not how they must behave (the spec decides that).
2. Work on **one milestone (or one coherent part of it) per branch**: `m<N>-<short-name>`.
3. **Tests first:** turn the acceptance criteria into failing tests in `tests/`, then implement until they pass. Keep the end-to-end and benchmark suites growing with each milestone.
4. Run `scripts/ci.sh` before every push; never push red. Merges need the `ci / required` check.
5. If the spec is wrong, ambiguous or missing something: decide, then update the spec (and `CLAUDE.md` if architecture changes) **in the same pull request**, and say so in its description. For market behaviour, follow what a major US equities venue does and cite it in the spec.
6. **Cleanup pass** before the pull request (top of `docs/milestones.md`); `scripts/check-hygiene.sh` green. The repository must be publishable after every pull request.
7. Open a pull request: what changed, which acceptance criteria are covered (with test names), measured budget numbers when performance-relevant, anything deferred (as unchecked boxes in `docs/milestones.md`), spec changes. Tick the boxes you completed. Add the `preview` label when the change is visible in the browser (from M6 on).

## Hard rules

- Never run anything against the real system of the machine you are on beyond the build and tests: no host Docker daemon outside the `images`/`e2e` stages (building the toolchain image and running `scripts/ci.sh` in its container are the build), no system services, no writes outside the repository and temp directories.
- Correctness of the engine is proven by the model-based differential test; never change the model and the engine in the same commit to make them agree without explaining which one was wrong.
- The hot path rules in `CLAUDE.md` §3 are not negotiable; when in doubt, benchmark.
- Contracts change only through `idl/`, the API structs and `scripts/gen.sh`; never hand-edit generated code.
- The UI follows the approved design (spec 09); visual changes need the owner's approval in the pull request.
- Never weaken a test, budget or golden file to make it pass without saying why in the pull request.
- Never add secrets; fixtures use `FAKE…` values.
- Never add a dependency without a line in spec 15.
- Keep `README.md` user-facing and current for shipped behaviour only.
- Leave nothing behind: no commented-out code, scratch directories, notes files, unexplained skipped tests, unused code or dependencies.
- **The repository ends with no artifacts of how it was built** (spec 16). Never add personal data or host-specific details (examples use `example.com`); when you settle a decision, write the spec sentence as fact; do not create files that only serve the build process beyond those spec 16 lists as removed at release.
- Things only the owner can do (Dokploy, DNS, GitHub settings, design choice) are listed in the pull request under **Owner actions**, with exact steps.

## Kickoff prompt (paste into Claude Code at the repository root)

> Read CLAUDE.md, docs/milestones.md and docs/agent-workflow.md. Then start the first unchecked milestone. Before writing code, list the acceptance criteria you will turn into tests and any spec ambiguities with the decision you propose. Then implement on a branch, keep `scripts/ci.sh` green, and open a pull request when the milestone (or a coherent part of it) is done.

## Continuing

> Continue with the next unchecked item in docs/milestones.md. Same rules as before.

## Slash command

`.claude/commands/next-milestone.md` contains the kickoff prompt so it can be run as `/next-milestone`.

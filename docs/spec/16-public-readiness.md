# 16 — Public readiness

The repository ends as a public, solo-maintained open-source project that a stranger can understand, run and trust in a few minutes, and that shows no artifacts of how it was built.

## End state

- **Top level:** `README.md`, `CLAUDE.md`, `LICENSE` (MIT), `SECURITY.md`, `CHANGELOG.md`, `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `vcpkg-configuration.json`, `budgets.toml`, `.clang-format`, `.clang-tidy`, `.github/`, `common/`, `idl/`, `fix-gateway/`, `matching-engine/`, `data-service/`, `web/`, `deploy/`, `docs/`, `scripts/`, `tests/`, and the usual dotfiles. `check-hygiene.sh --release` fails on anything else.
- **README** (in the style of the owner's other public projects): one-paragraph pitch, link to the live instance, screenshots (desktop and phone), feature list, an architecture diagram, performance headline numbers with a link to `docs/performance.md`, quick start (`docker run`, `docker compose up`, build from source), deploying with Dokploy, links to every guide, development and testing in brief, license.
- **`ARCHITECTURE.md`** at the top level: how every part works, in depth.
- **docs/**: `market-rules.md`, `fix-api.md`, `websocket-api.md` (generated tables plus prose), `configuration.md` (generated), `deploy-dokploy.md`, `deploy-docker.md`, `performance.md`, `security.md`, `development.md`, and each component's `README.md`.
- **Gone at release:** `reference/`, `docs/milestones.md`, `docs/agent-workflow.md`, `.claude/`, the `docs/spec/` milestone wording (specs stay, in the present tense, with every acceptance box ticked and naming the test that holds it), every to-do marker.
- No personal data or host-specific detail anywhere: examples use `exchange.example.com`; the real domain appears only in the README's link to the live instance.

## Hygiene rules (`scripts/check-hygiene.sh`)

Checked on the tracked files of every commit, each violation printed as `<rule>: <path>[:<line>]: <detail>`. `reference/` is exempt from the content rules until it is deleted.

| Rule | Fails on |
|---|---|
| `top-level` | A top-level path not in the list above (before release, `reference/` and `.claude/` are also allowed) |
| `stray-file` | Editor, merge and run leftovers (`.DS_Store`, `*.orig`, `*.rej`, `*.swp`, `*~`, `*.bak`, `*.tmp`, `*.log`), `node_modules`, `__pycache__`, `build/` |
| `large-file` | A file over 512 KB (the pnpm lock file excepted) |
| `binary` | Databases, objects, libraries and executables by extension anywhere; any other non-text file except images (`.png`, `.ico`), fonts (`.woff2`) and fuzz corpora |
| `debug-output` | C++ that writes to a standard stream (`std::cout`, `printf`, `stderr`, …) outside `common/src/service.cpp`, which prints command output and configuration errors; `console.log`/`debug`/`trace` and `debugger` in TypeScript |
| `todo-marker` | The upper-case to-do, fix-me, triple-X and hack markers, except a to-do that names in parentheses the milestone that removes it (`TODO(M3)`) |
| `commented-out-code` | A whole-line `//` comment ending in `;`, `{` or `}` in C++ or TypeScript |
| `skipped-test` | A disabled, skipped or focused test without `reason: …` on the same line |
| `unpinned-action` | A `uses:` in `.github/` that is neither local nor pinned by a 40-digit commit |
| `personal-data` | An address not at `example.com` (or `.org`, `.net`), or a path inside a home directory |

`--release` adds: `reference/`, `.claude/`, `docs/milestones.md` and `docs/agent-workflow.md` are gone; no to-do marker of any form; every file of the end state above exists; no unticked acceptance box in `docs/spec/`; the word "milestone" appears nowhere but the changelog.

## Repository settings (owner)

Squash merge only, delete branches on merge, a ruleset on `main` requiring the `required` check and linear history, private vulnerability reporting, the `preview` label, topics and description.

## Before each release

The vcpkg baseline is moved forward to the newest that passes `scripts/ci.sh` (vcpkg has no advisory database, spec 13), and the toolchain image rebuilt with it.

## Acceptance criteria

- [ ] `check-hygiene.sh --release` implements every rule above and is tested against a fixture repository that breaks each rule once; it passes on the release commit.
- [x] Every link in the docs resolves (link check in `static`): links between tracked Markdown files and to their headings; other sites are not fetched. Tests: `scripts/check-links.py` in the `static` stage, itself tested by `scripts.check_links`.
- [ ] A fresh clone builds and passes `scripts/ci.sh` with only Docker installed.
- [ ] `v1.0.0` tagged, images published, release notes written.

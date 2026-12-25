# 16 — Public readiness

The repository ends as a public, solo-maintained open-source project that a stranger can understand, run and trust in a few minutes, and that shows no artifacts of how it was built.

## End state

- **Top level:** `README.md`, `CLAUDE.md`, `LICENSE` (MIT), `SECURITY.md`, `CHANGELOG.md`, `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `vcpkg-configuration.json`, `budgets.toml`, `.clang-format`, `.clang-tidy`, `.github/`, `common/`, `idl/`, `fix-gateway/`, `matching-engine/`, `data-service/`, `web/`, `deploy/`, `docs/`, `scripts/`, `tests/`, and the usual dotfiles. Nothing else.
- **README** (in the style of the owner's other public projects): one-paragraph pitch, link to the live instance, screenshots (desktop and phone), feature list, an architecture diagram, performance headline numbers with a link to `docs/performance.md`, quick start (`docker run`, `docker compose up`, build from source), deploying with the compose file, links to every guide, development and testing in brief, license.
- **`ARCHITECTURE.md`** at the top level: how every part works, in depth.
- **docs/**: `market-rules.md`, `fix-api.md`, `websocket-api.md` (generated tables plus prose), `configuration.md` (generated), `deploy-docker.md`, `performance.md`, `security.md`, `development.md`, and each component's `README.md`.
- **No trace of how it was built:** no plan of the work, no instructions for agents but `CLAUDE.md`, no to-do marker. The specs stay, in the present tense, with every acceptance box ticked and naming the test that holds it.
- No personal data or host-specific detail anywhere: examples use `exchange.example.com`; the real domain appears only in the README's link to the live instance.

## Hygiene rules

The `hygiene` suite looks at the tracked files of every commit. Standards brings the first group for every repository; the second is this one's own, in `[hygiene]` of `tests/ci.toml`.

| Held by | Fails on |
|---|---|
| standards | Leftovers of editors, merges and runs; a merge conflict; a file over 2 MB |
| standards | Work marked in the code as left to do |
| standards | A skipped test that does not say why (`reason: …`); a test file that no suite runs |
| standards | An Action in `.github/` that is not pinned by its commit; an invalid workflow or shell script |
| standards | A link to a file or a heading that is not there; a guide's section the code names that is not there |
| `[hygiene]` | C++ that writes to a standard stream outside `common/src/service.cpp` (which prints a command's output and configuration errors), and `console.log` and its like in the terminal |
| `[hygiene]` | A focused test (`.only`), which leaves all the others out |
| `[hygiene]` | An address that is not at `example.com` (or `.org`, `.net`), or a path inside a home directory |

## Repository settings (owner)

Squash merge only, delete branches on merge, a ruleset on `main` requiring the `required` check and linear history, private vulnerability reporting, the `preview` label, topics and description.

## Before each release

The vcpkg baseline is moved forward to the newest that passes every suite (vcpkg has no advisory database, spec 13), and the toolchain image rebuilt with it.

## Acceptance criteria

- [x] Every rule above is held by the `hygiene` suite, in every CI run.
- [x] Every link in the docs resolves (the `hygiene` suite): links between tracked Markdown files and to their headings; other sites are not fetched.
- [x] A fresh clone is enough: every CI run builds and tests one, on a machine with nothing but Docker and Python; and before 1.0.0 one was built and run with the README's commands alone (spec 12).
- [x] A release is one step: a tag, or the shared pipeline's button, gives the notes, the compose file and the images of both architectures (spec 12).

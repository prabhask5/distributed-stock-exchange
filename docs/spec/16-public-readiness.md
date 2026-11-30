# 16 — Public readiness

The repository ends as a public, solo-maintained open-source project that a stranger can understand, run and trust in a few minutes, and that shows no artifacts of how it was built.

## End state

- **Top level:** `README.md`, `CLAUDE.md`, `LICENSE` (MIT), `SECURITY.md`, `CHANGELOG.md`, `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `budgets.toml`, `.clang-format`, `.clang-tidy`, `.github/`, `common/`, `idl/`, `fix-gateway/`, `matching-engine/`, `data-service/`, `web/`, `deploy/`, `docs/`, `scripts/`, `tests/`, and the usual dotfiles. `check-hygiene.sh --release` fails on anything else.
- **README** (in the style of the owner's other public projects): one-paragraph pitch, link to the live instance, screenshots (desktop and phone), feature list, an architecture diagram, performance headline numbers with a link to `docs/performance.md`, quick start (`docker run`, `docker compose up`, build from source), deploying with Dokploy, links to every guide, development and testing in brief, license.
- **docs/**: `architecture.md`, `market-rules.md`, `fix-api.md`, `websocket-api.md` (generated tables plus prose), `configuration.md` (generated), `deploy-dokploy.md`, `deploy-docker.md`, `performance.md`, `security.md`, `development.md`, and each component's `README.md`.
- **Gone at release:** `reference/`, `docs/milestones.md`, `docs/agent-workflow.md`, `.claude/`, the `docs/spec/` milestone wording (specs stay, in the present tense, with every acceptance box ticked and naming the test that holds it), every to-do marker.
- No personal data or host-specific detail anywhere: examples use `exchange.example.com`; the real domain appears only in the README's link to the live instance.

## Repository settings (owner)

Squash merge only, delete branches on merge, a ruleset on `main` requiring the `required` check and linear history, private vulnerability reporting, the `preview` label, topics and description.

## Acceptance criteria

- [ ] `check-hygiene.sh --release` implements every rule above and is tested against a fixture repository that breaks each rule once; it passes on the release commit.
- [ ] Every link in the docs resolves (link check in `static`).
- [ ] A fresh clone builds and passes `scripts/ci.sh` with only Docker installed.
- [ ] `v1.0.0` tagged, images published, release notes written.

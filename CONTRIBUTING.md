# Contributing

Changes are welcome: a bug, a doc that is wrong, a small feature. For something larger, open an issue first so we can agree on what it should do.

- **A bug or an idea:** open an issue. For a bug, say what you did, what happened, and what `/health` and the logs of the service say. A vulnerability goes through [SECURITY.md](SECURITY.md) instead.
- **A change:** [docs/development.md](docs/development.md) has the setup and every command. [CLAUDE.md](CLAUDE.md) holds the rules a change follows (for people as much as for AI assistants), and [ARCHITECTURE.md](ARCHITECTURE.md) explains how each part works and why.

Three things to know before you start:

1. A change comes with its test, in `tests/`. How the exchange behaves is written down in [docs/architecture/market-rules.md](docs/architecture/market-rules.md); a change of behaviour changes that page too.
2. The path of an order through the engine allocates nothing, takes no lock and reads no clock. `standards run budgets` says whether a change made it slower.
3. `standards check` runs what your change can affect. CI runs everything on the pull request, and `ci / required` must pass.

The exchange is released under the [MIT license](LICENSE); a contribution is made under the same terms.

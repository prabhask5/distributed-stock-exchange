# Security

## Reporting a vulnerability

Report it privately through GitHub: on this repository open **Security → Report a vulnerability**. Do not open a public issue for it.

Say what you found, how to reproduce it, and what an attacker gains. You will get an answer within a week. Fixes are released as soon as they are ready, and the report is credited in the release's notes unless you prefer otherwise.

## Scope

The exchange trades play money in fictional stocks, so there is nothing of monetary value to steal. What matters is the availability of a public instance, the integrity of the game (nobody trades on another account or escapes the market rules), the server it runs on, and the little personal data it holds. The threat model, limits and hardening are in [docs/architecture/security.md](docs/architecture/security.md).

Only the latest release is supported.

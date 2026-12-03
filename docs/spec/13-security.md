# 13 — Security

The public instance invites anonymous, possibly hostile visitors. There is no real money, so the assets are availability, the integrity of the game (nobody trades on another's account or escapes the rules), the owner's server, and the few personal data held (GitHub logins).

## Surfaces

- **Public:** HTTPS on the gateway (UI, API, WebSocket) and FIX over TLS. Nothing else. DDS, health and metrics ports bind to internal networks only, and the images expose only the gateway's 8080 and 9878.
- **Internal:** DDS traffic is unauthenticated inside the deployment's network (FastDDS security plugins are not used); this is acceptable because no outside party can reach it, and `docs/security.md` says so. Self-hosters on shared networks are told to enable DDS Security, which is supported by configuration but not by the default deployment.

## Authentication

- Session cookies and API tokens as in spec 08; FIX credentials as in spec 07. Every secret is stored only as a hash (argon2id for passwords and FIX credentials, SHA-256 for high-entropy tokens) and shown once; the parameters and lengths are in spec 06, "Credentials".
- GitHub OAuth with state and PKCE, no scopes, nothing stored beyond id, login and avatar URL.
- `DSE_SESSION_SECRET` is required where losing it matters: a gateway with GitHub sign-in (`DSE_GITHUB_CLIENT_ID`) does not start without it. Without sign-in (previews, the all-in-one image, a local exchange) the gateway makes an ephemeral one and says so in its log: guest sessions then end with the gateway.

## Abuse limits (defaults, all configurable)

| Limit | Default |
|---|---|
| Guest creation | 5 per source address per hour, 50 per /24 per hour; optional Turnstile |
| FIX logon attempts | 10 per address per minute, then 15-minute block |
| Messages per session | FIX 50/s (burst 100); web 20/s (burst 40); guests 10/s (burst 20). Beyond it a message is refused; a session that keeps at it is logged out (spec 07) |
| Open orders per account | 500 |
| WebSocket connections | 5 per account, 20 per source address (`DSE_WS_CONNECTIONS_PER_ADDRESS`) |
| HTTP API requests | 20 per second per source address (burst 40; `DSE_API_REQUESTS_PER_SECOND`, the burst twice it), of those the gateway's core answers (accounts, history); then `429` with `Retry-After`. The documents every client is told the same (markets, instruments, status) and the terminal's files are served from memory and are not counted |
| Message size | FIX 4 KB, WebSocket 16 KB, HTTP body 64 KB |
| Idle WebSocket | closed after 2 minutes without a ping |

Source addresses come from `X-Forwarded-For` only when the request comes from a trusted proxy (`DSE_TRUSTED_PROXIES`, the proxies' addresses), never otherwise; of the addresses in the header it is the last, the one the proxy itself saw. Display names are generated for guests; GitHub logins are shown as-is; there is no free-text user content anywhere, which removes most moderation and XSS risk.

## Hardening

- Security headers: strict CSP (no inline script, `connect-src` self), HSTS, `X-Content-Type-Options`, `Referrer-Policy`, `frame-ancestors 'none'`.
- Containers run as non-root with read-only root file systems where possible, no capabilities, `no-new-privileges`.
- Parsers facing the internet (FIX, JSON, WebSocket frames, HTTP) are fuzzed in CI (spec 14); sanitizers run on every pull request.
- Dependencies scanned (OSV for vcpkg ports via the SBOM, `pnpm audit --prod`), Dependabot for Actions, npm and Docker base images; Actions pinned by commit.
- `SECURITY.md` with private vulnerability reporting.

## Acceptance criteria

- [x] Every limit above has a test that crosses it. Guests: `ApiWeb.AnAddressMayMakeFiveGuestsAnHourAndItsNetworkFifty`. FIX logons: `FixServer.AnAddressThatTriesTooOftenIsShutOutForFifteenMinutes`. FIX messages: `FixServer.ASessionThatKeepsSendingBeyondItsRateIsLoggedOut`. Web and guest messages: `ApiStream.AConnectionThatSendsBeyondItsRateIsRefusedAndThenKicked`, `Sessions.ASessionBeyondItsRateIsRefusedAndOneThatKeepsAtItIsEnded`. Open orders: `Risk.TheFiveHundredAndFirstOpenOrderIsRefused`. Connections: `ApiStream.AnAccountMayHaveFiveConnections`, `…AnAddressMayHaveTwentyConnections`, `…BehindATrustedProxyTheAddressThatCountsIsTheOneItSays`. HTTP API: `ApiWeb.AnAddressThatAsksTooFastIsToldToWait`. Sizes: `FixServer.WhatIsNoMessageIsPassedOverAndTooMuchOfItClosesTheConnection`, `HttpWebSocket.AMessageLargerThanTheLimitEndsTheConnection`, `Http.ABodyLargerThanTheLimitIsRefusedAndNeverReachesTheApi`. Idle: `HttpWebSocket.AConnectionThatSaysNothingForItsTimeIsClosedAndOneThatSpeaksIsKept` (at eight seconds, the least the library takes; the gateway's two minutes are asserted as the default).
- [ ] Port scan test of the deployed Swarm test stack from outside its network: only 8080 and 9878 on the gateway answer.
- [x] Headers checked by an end-to-end test; CSP violations fail the browser tests. The first half is done: `tests/fix/session/test_http.py::test_a_page_of_the_terminal_and_every_answer_carry_the_security_headers` (the gateway process, a page, an asset and the API) and `Http.EveryAnswerCarriesTheSecurityHeadersAndAPageItsContentPolicy`. Every browser test fails when the browser reports an error, a refusal under the policy among them (`tests/e2e/exchange.ts`); it found the chart library's injected style.
- [x] A session cannot act on another account through any API (authorization tests over every endpoint and message type). `tests/fix/application/test_authorization.py` (6): two guests on the real exchange, each with an order, a FIX credential and a token; what each reads is its own, what each changes is its own, the other's order cannot be cancelled or replaced by its id, a token is whose it is whatever cookie comes with it, every endpoint of an account needs the account, and a connection without one is told so for every message that needs one. No request of the API names an account: whose it is comes from the credential alone.

# Security

The public instance invites anonymous, possibly hostile visitors. There is no real money, so the assets are availability, the integrity of the game (nobody trades on another's account or escapes the rules), the server it runs on, and the few personal data held (GitHub logins).

## Surfaces

- **Public:** HTTPS on the gateway (UI, API, WebSocket) and FIX over TLS. Nothing else. DDS, health and metrics ports bind to internal networks only, and the images expose only the gateway's 8080 and 9878.
- **Internal:** DDS traffic is unauthenticated inside the deployment's network (Fast DDS security plugins are not used); this is acceptable because no outside party can reach it, and `docs/security.md` says so. Self-hosters on shared networks are told to enable DDS Security, which is supported by configuration but not by the default deployment.

## Authentication

- Session cookies and API tokens as in [Web API](web-api.md); FIX credentials as in [Gateway](gateway.md). Every secret is stored only as a hash (argon2id for passwords and FIX credentials, SHA-256 for high-entropy tokens) and shown once; the parameters and lengths are in [Data service](data-service.md), "Credentials".
- GitHub OAuth with state and PKCE, no scopes, nothing stored beyond id, login and avatar URL.
- `DSE_SESSION_SECRET` is required where losing it matters: a gateway with GitHub sign-in (`DSE_GITHUB_CLIENT_ID`) does not start without it. Without sign-in (previews, the all-in-one image, a local exchange) the gateway makes an ephemeral one and says so in its log: guest sessions then end with the gateway.

## Abuse limits (defaults, all configurable)

| Limit | Default |
|---|---|
| Guest creation | 5 per source address per hour, 50 per /24 per hour, 1,000 per gateway per hour over all addresses (`DSE_GUESTS_PER_HOUR_TOTAL`); optional Turnstile |
| FIX logon attempts | 10 per address per minute, then 15-minute block |
| Messages per session | FIX 50/s (burst 100); web 20/s (burst 40); guests 10/s (burst 20). Beyond it a message is refused; a session that keeps at it is logged out ([Gateway](gateway.md)) |
| Orders of all guests together | 500/s per gateway (burst 1,000; `DSE_GUEST_ORDERS_PER_SECOND`). Beyond it an order is refused, and nobody is logged out for what the others do |
| Open orders per account | 500 |
| WebSocket connections | 5 per account, 20 per source address (`DSE_WS_CONNECTIONS_PER_ADDRESS`), 10,000 per gateway (`DSE_WS_CONNECTIONS_TOTAL`) |
| HTTP API requests | 20 per second per source address (burst 40; `DSE_API_REQUESTS_PER_SECOND`, the burst twice it), of those the gateway's core answers (accounts, history); then `429` with `Retry-After`. The documents every client is told the same (markets, instruments, status) and the terminal's files are served from memory and are not counted |
| Message size | FIX 4 KB, WebSocket 16 KB, HTTP body 64 KB |
| Idle WebSocket | closed after 2 minutes without a ping |

**A flood from many addresses** keeps within every limit of one address, so the totals are what hold it: new guests and their orders, because they are what fills the data service's disk, and connections, because a process that has no file left to open takes nobody. What the gateway remembers of an address it lets go of when it is no longer needed (a request's allowance after five seconds), and of an address it refuses a guest it remembers nothing, so that the number of addresses does not fill its memory.

**Whose address counts** (`source_address.hpp`). What a header says is believed only of a trusted proxy (`DSE_TRUSTED_PROXIES`: addresses and networks, for containers get other addresses when they restart). The header is `X-Forwarded-For` or the one that `DSE_CLIENT_ADDRESS_HEADER` names (`CF-Connecting-IP` behind a Cloudflare tunnel, whose container is all that the proxy after it sees). It is read from its end for as long as the speaker is trusted, so the first address that is no proxy of ours is the visitor's, through any number of proxies, and what a visitor wrote before it counts for nothing. An IPv6 visitor is counted by the /64, which is one customer's to choose addresses from, and its neighbourhood is the /48. The gateway says once in its log when a header comes from a proxy that is not trusted, and when trusted ones name no visitor: in both cases all visitors would share the limits of one address. Display names are generated for guests; GitHub logins are shown as-is; there is no free-text user content anywhere, which removes most moderation and XSS risk.

## Hardening

- Security headers: strict CSP (no inline script, `connect-src` self), HSTS, `X-Content-Type-Options`, `Referrer-Policy`, `frame-ancestors 'none'`.
- Containers run as non-root with read-only root file systems where possible, no capabilities, `no-new-privileges`.
- Parsers facing the internet (FIX, JSON, WebSocket frames, HTTP) are fuzzed in CI ([Testing](testing.md)); sanitizers run on every pull request.
- Dependencies scanned: `pnpm audit --prod` every night (the `audit` suite; at night because new advisories appear without a change here, and a pull request should not fail for them); Dependabot for Actions, npm and Docker base images; Actions pinned by commit. The C++ libraries come from the vcpkg baseline, and vcpkg has no advisory database (OSV knows no vcpkg ecosystem, and the ports' upstream versions are not in one form it reads): the baseline is moved forward before each release ([docs/development.md](../development.md)).
- Containers: `deploy/compose.yml` runs each service with a read-only root file system, a `tmpfs` on `/tmp`, every capability dropped and `no-new-privileges` (checked by `tests/deploy/compose-test.sh`); the Swarm test's services have the read-only root and no capabilities (`docker service create` has no `no-new-privileges`). `docs/security.md` says what a self-hoster must keep private and why.
- `SECURITY.md` with private vulnerability reporting.

## What the tests hold

- Every limit above has a test that crosses it. Guests: `ApiWeb.AnAddressMayMakeFiveGuestsAnHourAndItsNetworkFifty`. FIX logons: `FixServer.AnAddressThatTriesTooOftenIsShutOutForFifteenMinutes`. FIX messages: `FixServer.ASessionThatKeepsSendingBeyondItsRateIsLoggedOut`. Web and guest messages: `ApiStream.AConnectionThatSendsBeyondItsRateIsRefusedAndThenKicked`, `Sessions.ASessionBeyondItsRateIsRefusedAndOneThatKeepsAtItIsEnded`. All together: `ApiWeb.EverybodyTogetherMayMakeSoManyGuestsAnHour`, `Sessions.AllGuestsTogetherAreHeldToARateAndNoneIsLoggedOutForTheOthers`, `ApiStream.TheGatewayTakesSoManyConnectionsInAll`. Open orders: `Risk.TheFiveHundredAndFirstOpenOrderIsRefused`. Connections: `ApiStream.AnAccountMayHaveFiveConnections`, `…AnAddressMayHaveTwentyConnections`, `…BehindATrustedProxyTheAddressThatCountsIsTheOneItSays`. HTTP API: `ApiWeb.AnAddressThatAsksTooFastIsToldToWait`. Sizes: `FixServer.WhatIsNoMessageIsPassedOverAndTooMuchOfItClosesTheConnection`, `HttpWebSocket.AMessageLargerThanTheLimitEndsTheConnection`, `Http.ABodyLargerThanTheLimitIsRefusedAndNeverReachesTheApi`. Idle: `HttpWebSocket.AConnectionThatSaysNothingForItsTimeIsClosedAndOneThatSpeaksIsKept` (at eight seconds, the least the library takes; the gateway's two minutes are asserted as the default).
- Port scan test of the deployed Swarm test stack from outside its network: only 8080 and 9878 on the gateway answer. `tests/deploy/swarm-test.sh` (step 5, `tests/deploy/port_scan.py`): every TCP port of the host is tried before the stack is deployed and after, and the only ones it added are the two the gateway publishes, leaving aside the host's ephemeral range; the services' own ports (8081, 11811) do not answer at all. A UDP port cannot be told open by a scan; DDS's are on the overlay network only, which the stack never publishes.
- Headers checked by an end-to-end test; CSP violations fail the browser tests. `tests/fix/session/test_http.py::test_a_page_of_the_terminal_and_every_answer_carry_the_security_headers` (the gateway process, a page, an asset and the API) and `Http.EveryAnswerCarriesTheSecurityHeadersAndAPageItsContentPolicy`. Every browser test fails when the browser reports an error, a refusal under the policy among them (`tests/e2e/exchange.ts`).
- A session cannot act on another account through any API (authorization tests over every endpoint and message type). `tests/fix/application/test_authorization.py` (6): two guests on the real exchange, each with an order, a FIX credential and a token; what each reads is its own, what each changes is its own, the other's order cannot be cancelled or replaced by its id, a token is whose it is whatever cookie comes with it, every endpoint of an account needs the account, and a connection without one is told so for every message that needs one. No request of the API names an account: whose it is comes from the credential alone.

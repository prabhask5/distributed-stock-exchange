# 08 — Web API

The gateway serves the web UI and a public API from one HTTP listener, `DSE_HTTP_ADDR` (default `0.0.0.0:8080`), with **uWebSockets** (HTTP/1.1 and WebSocket on one event loop per thread, `DSE_HTTP_THREADS`, default 2). TLS is terminated by the reverse proxy. The UI uses exactly the public API; nothing is private to it.

## Encoding and contracts

- JSON, with **glaze** for (de)serialization from C++ structs in `fix-gateway/src/api/`. The same structs emit JSON Schema; `scripts/gen.sh` turns it into TypeScript types in `web/packages/api/` (committed, checked in CI) and into `docs/websocket-api.md` tables.
- Prices are decimal **strings** with up to 4 decimals (`"101.25"`), quantities integers, times RFC 3339 with microseconds plus session time. Strings avoid float rounding in JavaScript.
- Every message has `"v": 1`. Unknown fields are ignored; unknown types get an `error` reply. Requests carry a client-chosen `id` echoed in the reply.
- Limits: 16 KB per message, 64 subscriptions per connection, rate limits per spec 13.

## Accounts and authentication

- **Guest:** `POST /api/v1/auth/guest` creates an account (with optional Cloudflare Turnstile token when `DSE_TURNSTILE_SECRET` is set) and sets the session cookie. Guest display names are generated (`swift-otter-4821`).
- **GitHub:** `GET /api/v1/auth/github` → GitHub OAuth (state parameter + PKCE) → `GET /api/v1/auth/github/callback`. Scope: none beyond public profile. If a guest cookie is present, the callback offers merge or discard (the UI shows the choice; the API takes `POST /api/v1/auth/merge {keep: "guest"|"github"|"both"}`).
- **Session cookie:** `dse_session`, an opaque random id stored server-side (data service) with an HMAC-signed wrapper (`DSE_SESSION_SECRET`), `HttpOnly; Secure; SameSite=Lax`, 90-day sliding expiry for guests and GitHub accounts alike.
- **API tokens** (Developers page): `Authorization: Bearer dse_…` on HTTP and the WebSocket upgrade, scoped `read` or `trade`. Shown once, stored hashed.
- **CSRF:** state-changing HTTP requests require `Content-Type: application/json` and an `Origin` in `DSE_ALLOWED_ORIGINS`; the WebSocket upgrade checks `Origin` for cookie sessions (token sessions skip it).

## HTTP endpoints (`/api/v1`)

| Method and path | Purpose |
|---|---|
| `GET /markets`, `GET /instruments` | Reference data with phases and bands |
| `GET /candles?symbol&interval&from&to` | History (paged) |
| `GET /trades?symbol&before` | Recent prints |
| `GET /leaderboard?period=day|all` | Humans only |
| `GET /topology` | Nodes, markets owned, health, message rates (for the How it works page) |
| `GET /status` | Public liveness for monitors: `200 ok` or `503 <reason>` |
| `GET /account`, `POST /account/reset`, `PATCH /account/settings` | Own account |
| `GET /orders?status&symbol&before`, `GET /executions?before` | Own history |
| `GET/POST/DELETE /credentials/fix`, `/credentials/tokens` | Developers page |
| `POST /auth/guest`, `GET /auth/github`, `GET /auth/github/callback`, `POST /auth/merge`, `POST /auth/logout` | Accounts |

## WebSocket (`/api/v1/ws`)

Client → server: `subscribe` / `unsubscribe` (`book:SYM[:depth]`, `trades:SYM`, `stats:SYM`, `candles:SYM:interval`, `market:NAME`, `account`), `order.new`, `order.cancel`, `order.replace`, `order.mass_cancel`, `ping`.

Server → client: `ack` / `error` (with the spec 05 reason code and text), `book.snapshot` and `book.update` (with `seq`), `trade`, `stats`, `candle`, `phase`, `imbalance`, `exec` (every execution report, same fields as FIX), `account` (cash, buying power, positions, P&L), `kick` (lease moved to another device), `pong`.

Book subscriptions start with a snapshot and continue with sequenced updates; a client that sees a gap re-subscribes. Updates are batched per event-loop tick and conflated for slow clients (spec 07).

## Static files

The built UI (`web/app/dist`) is copied into the image at `/usr/share/dse/web` and served with precompressed Brotli and gzip variants, `Cache-Control: immutable` for hashed assets, `no-cache` for `index.html`, and strict security headers (spec 13). Unknown non-API paths serve `index.html` (client-side routing).

## Acceptance criteria

- [ ] Contract tests: every message type round-trips between the C++ structs and the generated TypeScript types; the generated schema is committed and current.
- [ ] Auth tests against a fake GitHub (OAuth server in `tests/fakes/github`): state and PKCE checks, merge choices, logout, token scopes, CSRF and Origin rejection.
- [ ] WebSocket session tests: every request type, every error code, gap and re-subscribe, kick on lease loss.
- [ ] JSON and WebSocket frame fuzzing in CI without findings.
- [ ] 10,000 concurrent WebSocket clients subscribed to books on one gateway within the memory budget (spec 11).

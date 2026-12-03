# 08 — Web API

The gateway serves the web UI and a public API from one HTTP listener, `DSE_HTTP_ADDR` (default `0.0.0.0:8080`; `off` for a gateway that takes FIX only), with **uWebSockets** (HTTP/1.1 and WebSocket on one event loop per thread, `DSE_HTTP_THREADS`, default 2). TLS is terminated by the reverse proxy. The UI uses exactly the public API; nothing is private to it.

The listening socket is the gateway's own (`http.cpp`): one thread accepts and gives each connection to one of the event loops in turn (`adoptSocket`). uSockets 0.8.8 does not let several loops listen on one port, and the hook uWebSockets 20.80 would hand connections between loops with is declared differently in that uSockets, so neither of uWebSockets' own ways of using several threads is to be had with the versions the toolchain pins.

## Encoding and contracts

- JSON, with **glaze** for (de)serialization from C++ structs in `fix-gateway/include/dse/gateway/api/` (`messages.hpp` is the WebSocket's messages; **that file is the contract**). The same structs emit JSON Schema (`dse-fix-gateway api-schema`); `scripts/gen.sh` turns it into `web/packages/api/schema.json`, TypeScript types in `web/packages/api/src/messages.ts` (committed, checked in CI) and the tables of `docs/websocket-api.md`. `tests/contract/ws-examples.json` has a message or more of every type as it is on the wire: the gateway's tests read each into its struct and write it back the same, the TypeScript compiler holds the same examples to the generated types, and `tests/web/api.test.ts` holds them to the schema.
- Prices are decimal **strings** with up to 4 decimals (`"101.25"`), quantities integers, times RFC 3339 in UTC with microseconds. Strings avoid float rounding in JavaScript; for the same reason the exchange's 64-bit ids (orders, executions, trades) are strings.
- Every message has `"v": 1` and a `"type"`. Unknown fields are ignored; unknown types get an `error` reply. Requests carry a client-chosen `id` echoed in the reply. A member that may be absent is left out, never `null`; every other member is always there, and a request without one is refused. What cannot be read is answered with an `error` whose `code` says which: `too_large`, `bad_message` (not JSON, a member of the wrong kind or missing), `unknown_type` (also a message without a type, and a server's message sent by a client), `unsupported_version`; the request's `id` is in the answer whenever it could be read.
- Limits: 16 KB per message, 64 subscriptions per connection, rate limits per spec 13.

## Accounts and authentication

- **Guest:** `POST /api/v1/auth/guest` creates an account (with optional Cloudflare Turnstile token when `DSE_TURNSTILE_SECRET` is set) and sets the session cookie. Guest display names are generated (`swift-otter-4821`). It answers with the account, as `GET /api/v1/account` does. One address may make `DSE_GUESTS_PER_HOUR` (5) in an hour and its /24 ten times that; one more is `429` with `Retry-After`.
- **GitHub:** `GET /api/v1/auth/github` → GitHub OAuth (state parameter + PKCE) → `GET /api/v1/auth/github/callback`. Scope: none beyond public profile. If a guest cookie is present, the callback offers merge or discard (the UI shows the choice; the API takes `POST /api/v1/auth/merge {keep: "guest"|"github"|"both"}`).
- **Session cookie:** `dse_session`, an opaque random id stored server-side (data service) with an HMAC-signed wrapper (`DSE_SESSION_SECRET`), `HttpOnly; Secure; SameSite=Lax`, 90-day sliding expiry for guests and GitHub accounts alike. The id is an API token of the account's (`dse_` and 43 characters from 32 random bytes, scope `trade`, label `session`), so the data service keeps its SHA-256 and nothing else, and ending a session is revoking that token. The cookie's value is the token, a dot, and the token's HMAC-SHA256 under the SHA-256 of the secret: a cookie that was not signed with the secret is turned away by the gateway without the data service being asked. `Max-Age` is 90 days; **the data service does not expire a session that is not used yet** (it keeps when a token was last used, and nothing acts on it). Without `DSE_SESSION_SECRET` a gateway makes a secret at start and says so in its log: its sessions end with it and are not another gateway's.
- **API tokens** (Developers page): `Authorization: Bearer dse_…` on HTTP and the WebSocket upgrade, scoped `read` or `trade`. Shown once, stored hashed.
- **CSRF:** state-changing HTTP requests require `Content-Type: application/json` (`415` otherwise) and an `Origin` in `DSE_ALLOWED_ORIGINS` (`403` otherwise; a request without an `Origin` is one otherwise); the WebSocket upgrade checks `Origin` for cookie sessions (token sessions skip it). A request with an `Authorization: Bearer` token is whose the token is, whatever cookie comes with it.

## HTTP endpoints (`/api/v1`)

| Method and path | Purpose |
|---|---|
| `GET /markets`, `GET /instruments` | Reference data with phases and bands (built: [docs/http-api.md](../http-api.md)) |
| `GET /candles?symbol&interval&from&to` | History (paged) |
| `GET /trades?symbol&before` | Recent prints |
| `GET /leaderboard?period=day|all` | Humans only |
| `GET /topology` | Nodes, markets owned, health, message rates (for the How it works page) |
| `GET /status` | Public liveness for monitors: `200 ok` or `503 <reason>` |
| `GET /account`, `POST /account/reset`, `PATCH /account/settings` | Own account |
| `GET /orders?status&symbol&before`, `GET /executions?before` | Own history |
| `GET/POST/DELETE /credentials/fix`, `/credentials/tokens` | Developers page |
| `POST /auth/guest`, `GET /auth/github`, `GET /auth/github/callback`, `POST /auth/merge`, `POST /auth/logout` | Accounts |

What everyone is told the same (the markets, the instruments) the gateway's one core thread writes as JSON twice a second and **publishes** to the HTTP listener when it has changed; a loop answers with the document that is current, without asking the core anything (`HttpServer::publish`). Such an endpoint is `503` with `{"v":1,"type":"error","error":"starting"}` until its first document, and `Cache-Control: no-store` after. The bodies are structs like the WebSocket's (`api/reference.hpp`), in the same schema under `http`, with TypeScript types in `web/packages/api/src/http.ts`, a generated page `docs/http-api.md`, and examples in `tests/contract/http-examples.json` held the same three ways.

- `GET /markets`: by name; a market's phase is that of its symbols that are not paused or halted by themselves.
- `GET /instruments`: by symbol; the reference price, the bands and the previous close are left out until the gateway has a whole book of the symbol with its statistics, `last` until the day has a trade.

**Requests that need the core** (anything about an account) are handed from the listener's thread to the gateway's one thread and answered when that thread, and the data service it asks, have the answer (`ApiHandler`, `api::WebApi`). The listener reads the body first (64 KB at most, `413` beyond), and drops the answer to a client that has gone. A question the data service does not answer in 5 s is `503` with `exchange busy`. Built so: `POST /auth/guest`, `GET /account`, `POST /auth/logout`, the history endpoints, and reset and the credentials below. One address may send 20 such requests a second, 40 at once (spec 13); one more is `429` with `Retry-After: 1`. An endpoint asked with another method is `405` with `Allow`.

**History** (`api/history.hpp`; [docs/http-api.md](../http-api.md)): each is one page of what the data service keeps (spec 06, "History"), newest first, 64 rows at most; a page with more after it has `next`, which is given back as `before`. A query that cannot be read (no `symbol`, one of more than eight characters, an `interval` that is not 1, 60, 300 or 3600, a time that is not one, a `before` that is not a number), and what the data service itself calls invalid, is `400` with `bad request`.

**What changes the account** (`POST /account/reset`, `POST` and `DELETE` of `/credentials/fix` and `/credentials/tokens`) is asked by the account's owner: a session cookie from the exchange's own pages (the CSRF rule above, for `DELETE` too), or a token of scope `trade`, which shows no `Origin`. A token of scope `read` is `403` with `the token may read, not trade`. Reading (`GET`) takes either scope.

- `POST /account/reset`: the data service's `RESET` (spec 06), answered with the account as it is after. The gateway that holds the account loads it again when the data service says it was reset; its open orders stay.
- `GET /credentials/fix`, `GET /credentials/tokens`: the account's credentials of the kind that are not revoked, oldest first, never with a secret. A session is an API token labelled `session`; it is not listed (it ends with a logout), and no credential can be given that label.
- `POST` to either makes one, `201`: the body may say `label` (64 printable ASCII characters at most), `scope` for a token (`read` or `trade`; `trade` when left out), `cancel_on_disconnect` for a FIX credential (true when left out). **The secret is made by the gateway** (a token as a session's is; a FIX password of 43 characters from 32 random bytes), is in the answer, and is nowhere after: the data service keeps its hash. The twenty-first credential of an account is `409` with `too many credentials`.
- `DELETE` of either with `?id=`: revoked from the moment it is answered. `404` for an id that is not a credential of the account.
- `PATCH /account/settings` is not built: the data service has no change of an account's settings yet.

- `GET /candles?symbol&interval&from&to&before`: `interval` is 60 when left out; `from` and `to` are times as everywhere, and keep it to candles that start in [`from`, `to`).
- `GET /trades?symbol&before`.
- `GET /leaderboard?period=day|all` (`day` when left out): anyone may read it; a request that shows a session or a token is told its own row (`own`) when the account is on the board, and one whose credential is nobody's is answered as anyone is.
- `GET /orders?status=open|all&symbol&before` (`open` when left out) and `GET /executions?before`: the account's own, `401` without a session or a token; a token of scope `read` is enough. Each row is an execution report with the members of the WebSocket's `exec`, without `client_id` (a connection's own name for an order never leaves the gateway). `symbol` is applied by the gateway to the page the data service gave, so such a page may have fewer rows than 64 and still have a `next`.

## WebSocket (`/api/v1/ws`)

Client → server: `subscribe` / `unsubscribe` (`book:SYM[:depth]`, `trades:SYM`, `stats:SYM`, `candles:SYM:interval`, `market:NAME`, `account`), `order.new`, `order.cancel`, `order.replace`, `order.mass_cancel`, `ping`.

Server → client: `ack` / `error` (with the spec 05 reason code and text), `book.snapshot` and `book.update` (with `seq`), `trade`, `stats`, `candle`, `phase`, `imbalance`, `exec` (every execution report, same fields as FIX), `account` (cash, buying power, positions, P&L), `kick` (lease moved to another device), `pong`.

Book subscriptions start with a snapshot and continue with sequenced updates; a client that sees a gap re-subscribes. Updates are batched per event-loop tick and conflated for slow clients (spec 07).

How it is built (`api/stream.hpp`, `WebSocketApi`, in the gateway's core; the listener's part is `HttpServer`'s WebSocket):

- **A connection needs no account** for the public channels (`book`, `trades`, `stats`, `market`). `account` and the order messages are answered `not_signed_in` on a connection that has none.
- **Whose a connection is** is said by its upgrade request, once: `Authorization: Bearer dse_…` (an API token; no `Origin` is asked of it), or the session cookie together with an `Origin` in `DSE_ALLOWED_ORIGINS`. A cookie from any other origin, or from none, is not believed, and neither is one this exchange did not sign: the connection is then one without an account (the upgrade is not refused; the public channels are public). The data service is asked whose the credential is and what kind of account it has; then the connection is a **session of the account** at the gateway's `Sessions`, of kind `guest` for a guest account and `web` otherwise, exactly as a FIX logon is one of kind `fix` (spec 07): the lease, the pre-trade checks and the rates are the same code. Until that is done, order messages and a subscription to `account` wait (16 messages; one more is refused with `rate_limit`) and are answered in order when it is; if the credential is nobody's or the data service does not answer in 5 s, they are answered `not_signed_in`. A token of scope `read` makes a session that is told everything and whose order messages are refused with `read_only`.
- **Orders.** A request that can be given to the session API is answered `ack` at once, and everything that becomes of it, the gateway's own refusal included, is an `exec`. A request that cannot is answered `error`: with `bad_message` when a member is not what it must be (a price that is not a positive decimal of at most four places, a `price` on an order that is not a limit order, a missing `expire_time` on `gtd`, both or neither of `order_id` and `client_id`), or with a reason of spec 05 as its `code` and the reason's text (`duplicate_client_order_id` for a name an open order of the connection has, `unknown_order` for a name none has, `unknown_symbol` for a symbol of more than eight characters). The reason codes are the reasons' names in lower case with underscores (`insufficient_buying_power`); `exec.reason` is the same code and `exec.text` the same words as FIX `58`.
- **Names.** `client_id` (1 to 32 characters; the request's `id` when left out) names an order on the connection that placed it, for as long as the order is open. A connection is told of every order of its account; an `exec` about an order another connection or a FIX session placed, or one from before the connection was made, has no `client_id`, and such an order is cancelled or replaced by `order_id`. An order replaced by `order_id` is from then on the replacing connection's, under the replacement's name. `exec_id` is `E<market>-<n>` for the engine's reports, as FIX `17` has it, and `G<n>` for the gateway's own.
- **`account`** is sent when the subscription starts and after any report or change from outside (a reset, a credit) that leaves it different from what the connection was last sent: `cash`, `buying_power` (cash less what open buy orders set aside), and every symbol the account has shares of or sell orders in, by symbol, with `reserved` the shares its open sell orders set aside. `average_cost` is left out: the gateway does not know it yet (it is the data service's to keep, and comes with the account's history).
- **`kick`**, then the connection is closed: `signed_in_elsewhere` when another gateway took the account's lease, `account_closed` when the account was merged away, `rate_limit` when the connection kept sending beyond its rate, `reconnect` when the lease was lost otherwise or the gateway is stopping (spec 12: every connection, with or without an account, and whoever connects while it drains). A client that goes ends its session; its orders stay open (a web session has no cancel on disconnect).
- **Rates** (spec 13): every message counts. A session's are counted by `Sessions` at its kind's rate, orders and everything else alike: an order beyond it is an `exec` rejected with `rate_limit_exceeded`, anything else an `error` with `rate_limit`. A connection that is no session is held to the guests' rate by the WebSocket itself.
- **One encoding for every subscriber** (spec 11): the core is the books' listener; each change is written as JSON once and broadcast to the channel's subscribers on every event loop. `book.update`s of a symbol are numbered from 1 by the gateway (`seq`); a `book.snapshot` carries the number of the last update it includes, so the next update a client gets is that number and one.
- **Depth** is that of the snapshot a subscription starts with (1 to 50, default 10). Updates are not cut to a depth: one encoding serves all, and a client keeps the levels it wants.
- A subscription is told where things stand at once (`book.snapshot`, `stats`), then subscribed, in that order on the connection, so no update from before the snapshot arrives after it and none after it is missed. If the gateway has no whole book of the symbol yet, the subscription is taken and the snapshot comes when the book does.
- When the gateway's own book is made anew (it had lost updates of the engine's stream), a snapshot of 50 levels goes to every subscriber.
- **A client that does not read**: what waits for it may be 256 KB; a message beyond that is not sent to it. When it has taken what waited, it is sent a snapshot of each book it follows and the day's figures, and goes on from there. Trades it missed are not sent after.
- `imbalance` comes on `stats:SYM`; `phase` on `market:NAME`, with the symbol it is of.
- Limits (spec 13): 64 subscriptions a connection (a request that would exceed it is refused whole; the same channel twice, or a book at another depth, is not another); 20 connections an address and 5 an account (one more is told `too_many_connections` and closed); a request's `id` is at most 64 characters; a message of more than 16 KB closes the connection; a connection that sends nothing for two minutes is closed.
- Not built yet: `candles`, the per-tick batching, and `average_cost`.

## Static files

The built UI (`web/app/dist`) is copied into the image at `/usr/share/dse/web` (`DSE_WEB_DIR`) and served with precompressed Brotli and gzip variants, `Cache-Control: immutable` for hashed assets, `no-cache` for `index.html`, and strict security headers (spec 13). Unknown non-API paths serve `index.html` (client-side routing).

- The files are read into memory once, at start, with `<file>.br` and `<file>.gz` beside a file as its variants (they are not files of their own: such a path is a page of the terminal). The client's `Accept-Encoding` picks Brotli, then gzip, then the file as it is; a file with variants says `Vary: Accept-Encoding`.
- **Hashed assets are what is under `/assets/`**, where the build puts everything it names by content: `Cache-Control: public, max-age=31536000, immutable`. Everything else is `no-cache`.
- Only `GET` and `HEAD` are offered of the files (`405` with `Allow` otherwise). A path is looked up among the files that were read, as it was sent: nothing outside the directory can be named. Without the directory there is no terminal, the API is served, and `/` is `404`.
- An API path that does not exist is `404` with `{"v":1,"type":"error","error":"not found"}`. `GET /api/v1/status` is the gateway's health as text, `200 ok` or `503` with the reason, `Cache-Control: no-store`.
- Every response carries `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer` and `Strict-Transport-Security: max-age=31536000; includeSubDomains`; a file of the terminal also the content security policy: `default-src 'self'; script-src 'self'; style-src 'self'; img-src 'self' data: https://avatars.githubusercontent.com; connect-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'`.

## Acceptance criteria

- [x] Contract tests: every message type round-trips between the C++ structs and the generated TypeScript types; the generated schema is committed and current. For the WebSocket's messages: `ApiMessages.EveryExampleOfTheContractIsReadAndWrittenBackTheSame` and `tests/web/api.test.ts` over `tests/contract/ws-examples.json`; `scripts/gen.sh --check` in the `static` stage. The HTTP bodies join as their endpoints are built.
- [ ] Auth tests against a fake GitHub (OAuth server in `tests/fakes/github`): state and PKCE checks, merge choices, logout, token scopes, CSRF and Origin rejection.
- [ ] WebSocket session tests: every request type, every error code, gap and re-subscribe, kick on lease loss.
- [ ] JSON and WebSocket frame fuzzing in CI without findings.
- [ ] 10,000 concurrent WebSocket clients subscribed to books on one gateway within the memory budget (spec 11).

# 09 — Web UI

A trading terminal that feels fast and professional on a laptop and works on a phone. It uses only the public API (spec 08).

## Stack

- **Preact + TypeScript + Vite**, `@preact/signals` for state, CSS modules with design tokens (`web/packages/tokens`), no component framework. **TradingView Lightweight Charts** for candles (Apache-2.0, with the attribution its license asks for).
- The WebSocket connection, book reconstruction and conflation run in a **Web Worker**; the main thread receives coalesced state once per animation frame. Long lists (orders, executions, trades) are virtualized.
- Routes: `/` (trade, last symbol), `/s/:symbol`, `/markets`, `/portfolio`, `/leaderboard`, `/developers`, `/how-it-works`, `/rules`. The address bar is a signal and the routes a table (`routes.ts`): no routing library.
- **The data layer** (`web/app/src/data/`): the worker holds the WebSocket and the books (`feed.ts`, which knows nothing of sockets, so that it is tested by handing it messages). The page tells it which channels it wants; it subscribes to and leaves what differs, asks for everything again on a new connection, comes back by itself after a lost connection (half a second, doubling to eight) and not after a `kick` other than `reconnect`, and says it is alive every thirty seconds. **A book whose update is missing is given up and asked for again** (the client's half of spec 08's gap rule). What changed is posted as one frame at most every 16 ms, and the page applies frames in an animation frame, into signals (`store.ts`).
- **A price is never a number until it is drawn.** Prices are the exchange's decimal strings: shown with the decimals they came with, compared as numbers only to sort, stepped by the instrument's tick table in whole ticks.

## Screens

**Trade** (desktop: chart centre, depth ladder and tape right, ticket left, blotter bottom; phone: tabs)
- Header: symbol switcher with search, last price and change, session phase badge and session clock, bands, limit-state or halt banner with countdown, indicative price and imbalance during calls.
- Chart: intervals 1 s / 1 m / 5 m / 1 h / 1 D, volume, live candle, auction prints marked.
- Depth ladder: price, size, order count, cumulative size bars, own orders marked at their levels; click a price to fill the ticket; spread and mid.
- Trade tape: time, price, size, aggressor colour, condition.
- Ticket: buy/sell, type (limit, market, stop, stop limit), price and stop fields with tick-aware steppers, quantity with round-lot shortcuts, TIF (only those valid now enabled, with a reason on hover for the rest), all-or-none, STP mode override, estimated notional and buying-power check, keyboard shortcuts (B/S, Enter, Esc). Rejections show the spec 05 reason inline.
- Blotter tabs: open orders (inline cancel and replace with a note when the change loses priority; mass cancel all / this symbol / this side), fills, order history (from order status), positions.

**Markets:** every market with its phase and next phase change; every symbol with last, change, volume, sparkline; movers.

**Portfolio:** cash, buying power, equity, day and total P&L, positions with average cost and unrealized P&L, executions history with export to CSV, account reset (confirmation), STP default, sign-in status and GitHub upgrade.

**Leaderboard:** day and all-time return, rank, your rank highlighted.

**Developers:** create, list and revoke FIX credentials and API tokens (secret shown once); connection details; code samples for FIX (QuickFIX/J, Python `simplefix`) and WebSocket (JavaScript, Python); the WebSocket reference generated from the schema.

**How it works:** live topology diagram from `/topology` (gateways, engines with their markets, data services, discovery server; health, messages per second, p50/p99 latency), an animated walk through an order's path, the market rules summary, links to the code.

**First visit:** a short welcome overlay ("You have $100,000 of play money; prices are simulated") with one button that creates the guest account; dismissed for good once used.

## Design

- Dark theme first (light theme follows the system setting later if cheap), dense but legible, tabular numerals, green/red with a second cue (arrow or sign) for colour-blind users, WCAG AA contrast, full keyboard use, reduced-motion respected.
- **Process:** the design milestone produces two or three directions as working screens on a preview deployment and screenshots in the pull request; the owner picks one (or asks for changes) before the feature milestone builds the rest. After approval, the screens' visual baselines (Playwright, Chromium, fixed fixture data and a frozen clock, desktop and phone sizes) are committed and become the definition of the look.
- **The direction is "Slate": a quotation board.** Before screens, a market's prices were chalked on slate; the terminal is that board. A dark green slate for the wall (`#0f1a17`) and a lighter one for what stands on it, chalk for text (`#ebe7da`), a mint and a warm coral for up and down, told apart by lightness as well as hue and always with an arrow or a sign, and **brass** (`#dcaa4a`) for what is the visitor's own: their orders marked on the book, the focus ring, the one primary action. One family, **Archivo**, whose *width* is the lever: dense tables are set at 86 %, text at 100 %, and the price that is the point of a screen at 112 %; figures are always tabular. Parts of a screen are ruled apart, as a board is, not boxed: no cards, no shadows, a 2 px radius on controls only. It was chosen over "Night desk" (indigo, Instrument Sans) and "Graphite" (near-black with one amber accent, IBM Plex): the first is every broker's app, the second every terminal's; neither says *exchange*, and neither keeps a colour free for "yours". The owner asked for the choice to be made for them; the three are in the design pull request as screenshots, and changing direction is a change of `web/packages/tokens/src/tokens.css` and the baselines.
- **Tokens** (`web/packages/tokens`): every colour, size of type, width, gap and radius a component uses is a custom property of `tokens.css`; no component writes one of its own. The chart, which draws on a canvas, reads them from the document.
- **The ticket knows the rules well enough to say why** (`screens/trade/rules.ts`): which ways of standing an order cannot have in the phase the symbol is in or for its kind (the choice is there, disabled, with the reason in its name), that a stop must wait on the far side of the last price, what the order would cost against the buying power, and for a change to an open order whether it keeps its place in the queue (spec 05: the same price and no larger). The exchange decides; the ticket saves the round trip. `gtd` is the API's: a ticket that asked for a date would be asked for one by few.
- **A side of a symbol is cancelled order by order**: the exchange cancels by account or by symbol (spec 08), and the blotter's "Cancel QUILO buys" sends a cancel for each.
- **A day's candle** is drawn from `GET /candles?interval=86400` and, while the day goes on, from the day's figures (`stats`): it has no channel.
- **The first order is one press away:** the ticket proposes the price that would trade now (the best ask to buy, the best bid to sell) and one round lot until the visitor types, picks a price on the book or steps.
- **The chart library's logo is off.** Lightweight Charts adds a style element to the page for it, which the content security policy (spec 13) refuses; the attribution its licence asks for is the link "Charts by TradingView" beside the candle lengths.

## Performance budgets

Initial JavaScript ≤ 150 KB compressed (chart library loaded with the trade screen), LCP ≤ 1.5 s on the CI runner's throttled profile, 60 fps scrolling and no long tasks over 50 ms with 200 book updates per second on screen, memory flat over a 30-minute soak.

## Acceptance criteria

- [x] Playwright end-to-end tests against the real stack (docker compose) for every bullet above, in Chromium, Firefox and WebKit; phone layout in Chromium and WebKit. Every bullet against the fake exchange (`tests/e2e/terminal.spec.ts`, `account.spec.ts`, `pages.spec.ts`), in five projects: Chromium, Firefox and WebKit at a desk, Chromium (Pixel 7) and WebKit (iPhone 14) as phones; and what only the whole can show against the real three services of `dse-all-in-one` serving the built terminal (`real.spec.ts`: a first visit to a placed order, one visitor's order in another's book, the exchange's own refusals). Not docker compose: the all-in-one is the same three programs, and needs no Docker inside the stage.
- [x] Visual baselines for every screen and state (phases, halts, rejections, empty states), desktop and phone, approved in the design pull request. `tests/e2e/baselines/` (20): the welcome, the trade screen empty, with an order, with three, paused, halted, a refused order, the phone's ticket, the markets, the portfolio, the leaderboard, the Developers page, how it works, the merge. Chromium only (the other browsers are held to behaviour).
- [x] Accessibility checks (axe) without violations on every screen. `tests/e2e/accessibility.spec.ts`: every screen and the welcome, the full ticket, the search and the account menu, WCAG 2.1 A and AA, at a desk and on a phone, no rule switched off. It found three things, fixed: the faint text was 3.7:1 on a raised surface (now `#8a9b91`, 4.9:1 at worst), the scrolling tape, page and code could not be reached by the keyboard, and the book's rows were spoken in other words than they show.
- [x] The budgets above enforced in CI (bundle size check and a Playwright performance trace). `tests/e2e/bundle.mjs` in `scripts/e2e.sh` (29.9 KB Brotli of 150), `tests/e2e/performance.spec.ts` with the processor four times slower: the largest paint 284 to 344 ms (of 1.5 s), and no task over 50 ms while the book changes 200 times a second (there were none at all). Memory over a 30-minute soak is milestone 11's soak.

# 09 — Web UI

A trading terminal that feels fast and professional on a laptop and works on a phone. It uses only the public API (spec 08).

## Stack

- **Preact + TypeScript + Vite**, `@preact/signals` for state, CSS modules with design tokens (`web/packages/tokens`), no component framework. **TradingView Lightweight Charts** for candles (Apache-2.0, with the attribution its license asks for).
- The WebSocket connection, book reconstruction and conflation run in a **Web Worker**; the main thread receives coalesced state once per animation frame. Long lists (orders, executions, trades) are virtualized.
- Routes: `/` (trade, last symbol), `/s/:symbol`, `/markets`, `/portfolio`, `/leaderboard`, `/developers`, `/how-it-works`, `/rules`.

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

## Performance budgets

Initial JavaScript ≤ 150 KB compressed (chart library loaded with the trade screen), LCP ≤ 1.5 s on the CI runner's throttled profile, 60 fps scrolling and no long tasks over 50 ms with 200 book updates per second on screen, memory flat over a 30-minute soak.

## Acceptance criteria

- [ ] Playwright end-to-end tests against the real stack (docker compose) for every bullet above, in Chromium, Firefox and WebKit; phone layout in Chromium and WebKit.
- [ ] Visual baselines for every screen and state (phases, halts, rejections, empty states), desktop and phone, approved in the design pull request.
- [ ] Accessibility checks (axe) without violations on every screen.
- [ ] The budgets above enforced in CI (bundle size check and a Playwright performance trace).

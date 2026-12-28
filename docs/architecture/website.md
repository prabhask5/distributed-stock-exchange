# Website

A trading terminal that feels fast and professional on a laptop and works on a phone. It uses only the public API ([Web API](web-api.md)).

## Stack

- **Preact + TypeScript + Vite**, `@preact/signals` for state, CSS modules with design tokens (`web/packages/tokens`), no component framework. **TradingView Lightweight Charts** for candles (Apache-2.0, with the attribution its license asks for).
- The WebSocket connection, book reconstruction and conflation run in a **Web Worker**; the main thread receives coalesced state once per animation frame. Long lists (orders, executions, trades) are virtualized.
- Routes: `/` (trade, last symbol), `/s/:symbol`, `/markets`, `/portfolio`, `/leaderboard`, `/leaderboard/firms`, `/traders`, `/traders/:firm`, `/floor`, `/how-it-works`, `/rules`. The address bar is a signal and the routes a table (`routes.ts`): no routing library.
- **The data layer** (`web/app/src/data/`): the worker holds the WebSocket and the books (`feed.ts`, which knows nothing of sockets, so that it is tested by handing it messages). The page tells it which channels it wants; it subscribes to and leaves what differs, asks for everything again on a new connection, comes back by itself after a lost connection (half a second, doubling to eight) and not after a `kick` other than `reconnect`, which is not shown. Back again, the page asks whose session the browser has: if it is no longer the account's it had, all of that account goes from the page, and the connection is made again as whoever it is now (the exchange refuses a subscription whole when a part of it needs an account). The worker says it is alive every thirty seconds. **A book whose update is missing is given up and asked for again** (the client's half of [Web API](web-api.md)'s gap rule). What changed is posted as one frame at most every 16 ms, and the page applies frames in an animation frame, into signals (`store.ts`).
- **A price is never a number until it is drawn.** Prices are the exchange's decimal strings: shown with the decimals they came with, compared as numbers only to sort, stepped by the instrument's tick table in whole ticks.

## Screens

**Trade** (desktop: chart centre, depth ladder and tape right, ticket left, blotter bottom; phone: tabs, opening on the chart)
- Header: symbol switcher with search, last price and change, session phase badge and session clock, bands, limit-state or halt banner with countdown, indicative price and imbalance during calls.
- Chart: intervals 1 s / 1 m / 5 m / 1 h / 1 D, volume, live candle (on a page that was open before its symbols were there too), filled from edge to edge: it asks for as many candles as fit at 8 pixels each and draws them wider where there are fewer, until somebody moves it, and for those before them when somebody looks further back, auction prints marked; times by the reader's own clock, as on the tape, and a day by its date.
- Depth ladder: price, size, order count, cumulative size bars, own orders marked at their levels; click a price to fill the ticket; spread and mid.
- Trade tape: time, price, size, aggressor colour, condition. It has the day's trades from before the visitor came, from `GET /trades`: those that make up the day's volume, and what the page missed while its connection was away. The record is asked at once, so that something is there, and again when the page follows the symbol and 1.5 s after, when the data service has written what was printed until then: nothing between the record and the stream is missing. The account's orders are asked for in the same way.
- Ticket: buy/sell, type (limit, market, stop, stop limit), price and stop fields with tick-aware steppers, quantity with round-lot shortcuts, TIF (only those valid now enabled, with a reason on hover for the rest), all-or-none, STP mode override, estimated notional and buying-power check, keyboard shortcuts (B/S, Enter, Esc). Rejections show the [Market rules](market-rules.md) reason inline.
- Blotter tabs: open orders (inline cancel and replace with a note when the change loses priority; mass cancel all / this symbol / this side), fills, order history (from order status), positions.

**Markets:** every market with its phase and next phase change; every symbol with last, change, volume, and a line of the last hours (the closes of five-minute candles, asked for again every five minutes); above them the biggest movers against the previous close, three up and three down, over every market.

**Portfolio:** cash, buying power, equity, day and total P&L, positions with average cost and unrealized P&L, executions history with export to CSV, account reset (confirmation), STP default, sign-in status and GitHub upgrade.

**Leaderboard:** day and all-time return, rank, your rank highlighted. *Against the firms* is how the visitor stands today against each simulated firm: trades, what they made, and how many people are ahead of it; and who is ahead of the most firms.

**Traders:** the simulated firms, each with its mark, what it does in a sentence, its trades of the last half hour, how many of the exchange's trades it is in, its open orders and what it made today. A firm's page says how it decides, a step at a time, what that means for who trades with it, and what it bought and sold over the last trading day that is over. The figures are asked for again every ten seconds, which is how often they are worked out.

**Floor:** the last five minutes, a lane for each firm and one for people, a bar for each second: dollars bought above the line, sold below, by their square root, all lanes on one scale. A bar for each trade would be fifty a second. Above them the price. It opens on the company that moves the most and goes on to the next one that does; another can be chosen, or all together. A line through the lanes marks the half minute in which the price moved, so that who reacted, and how soon, can be read off. The visitor's own trades are in amber. The firm that trades at the bells alone says what it waits for. Beside it, what just happened, in sentences.

**The bar:** every screen has its name in it where there is room (1,000 px). In a narrower window the bar has Trade, Markets, Portfolio, Leaderboard and *More*, which opens a list of the others from the top; it closes with a choice, a press beside it or Escape, and is marked when the visitor is on one of its screens.

**How it works:** live topology diagram from `/topology` (gateways, engines with their markets, data services, discovery server; health, messages per second; and for an engine how long it took to acknowledge the last orders of the gateway that answers, median and 99th percentile, [Web API](web-api.md); of several data services which one leads and which are live copies), an animated walk through an order's path, the market rules summary, links to the code.

**First visit:** a welcome over the trade screen says what this is (a game with play money, on an exchange whose companies and prices are not real and whose rules are) and how one wins it. *Start trading* creates the guest account; *Take a quick tour first* does too, and then goes through six stops: the price, the book, the ticket, the visitor's orders, what is behind the page, the leaderboard. Each stop leaves clear what it is about and stands beside it (`shell/place.ts`); a phone turns to the part it speaks of. It can be left at any stop and taken again from the account menu.

**Closed:** while a market is closed the trade screen counts down to when it takes orders again.

## Design

- Dark, dense but legible, tabular numerals, green/red with a second cue (arrow or sign) for colour-blind users, WCAG AA contrast, full keyboard use, reduced-motion respected.
- **The screens' visual baselines** (Playwright, Chromium, fixed fixture data and a frozen clock, desktop and phone sizes) are committed and are the definition of the look.
- **The mark** (`web/app/src/shell/Mark.tsx`) is three order books, one for each matching engine, each split where its buyers (amber) and sellers meet. It stands beside DSE in the bar. `public/favicon.svg` is the same on a tile; `favicon.ico`, `apple-touch-icon.png` and the two icons of `site.webmanifest` are made from it. A page's title is `DSE - ` and the page.
- **The look is "Graphite"**: near-black (`#111111`) and neutral greys, a green and a red for up and down that always come with an arrow or a sign, and one **amber** (`#ffb000`) for what is the visitor's own: their orders marked on the book, where their order is in the diagram, the focus ring, the one primary action. One family, **IBM Plex Sans**, in two weights, figures always tabular. Parts of a screen are ruled apart, not boxed: no shadows, no round corners. Dark only. Changing it is a change of `web/packages/tokens/src/tokens.css` and the baselines.
- **Side pages** (portfolio, leaderboard, traders, how it works, rules) are a column in the middle of the screen; the trade screen, the markets and the floor fill it.
- **A company has a mark** (`web/app/src/ui/Logo.tsx`), drawn for each of the seed's 24 and shown beside its symbol. A symbol of an exchange with other companies has its first letter on a grey tile. A mark is never the only thing that names a company.
- **A firm has a mark** (`web/app/src/screens/firms/FirmMark.tsx`), round and grey where a company's is a coloured tile, so that who trades is not mistaken for what is traded. On a phone the floor's lanes have the marks alone; the names are in what happened and on the traders' page.
- **Tokens** (`web/packages/tokens`): every colour, size of type, width, gap and radius a component uses is a custom property of `tokens.css`; no component writes one of its own. The chart, which draws on a canvas, reads them from the document.
- **The ticket knows the rules well enough to say why** (`screens/trade/rules.ts`): which ways of standing an order cannot have in the phase the symbol is in or for its kind (the choice is there, disabled, with the reason in its name), that a stop must wait on the far side of the last price, what the order would cost against the buying power, and for a change to an open order whether it keeps its place in the queue ([Market rules](market-rules.md): the same price and no larger). The exchange decides; the ticket saves the round trip. `gtd` is the API's: a ticket that asked for a date would be asked for one by few.
- **A side of a symbol is cancelled order by order**: the exchange cancels by account or by symbol ([Web API](web-api.md)), and the blotter's "Cancel QUILO buys" sends a cancel for each.
- **A day's candle** is drawn from `GET /candles?interval=86400` and, while the day goes on, from the day's figures (`stats`): it has no channel.
- **The first order is one press away:** the ticket proposes the price that would trade now (the best ask to buy, the best bid to sell) and one round lot until the visitor types, picks a price on the book or steps.
- **The chart library's logo is off.** Lightweight Charts adds a style element to the page for it, which the content security policy ([Security](security.md)) refuses; the attribution its licence asks for is the link "Charts by TradingView" beside the candle lengths.

## Performance budgets

Initial JavaScript ≤ 150 KB compressed (chart library loaded with the trade screen), LCP ≤ 1.5 s on the CI runner's throttled profile, 60 fps scrolling and no long tasks over 50 ms with 200 book updates per second on screen, memory flat over a 30-minute soak.

## What the tests hold

- Playwright end-to-end tests for every bullet above. Against the fake exchange (`tests/e2e/terminal.spec.ts`, `account.spec.ts`, `pages.spec.ts`, `firms.spec.ts`), in five projects: Chromium, Firefox and WebKit at a desk, Chromium (Pixel 7) and WebKit (iPhone 14) as phones; and what only the whole can show against the real three services of `dse-all-in-one` serving the built terminal (`real.spec.ts`: a first visit to a placed order, one visitor's order in another's book, the exchange's own refusals).
- Every screen fits, and the first visit can be begun, on the windows people have: from a phone 320 wide to a tablet, both ways up. `tests/e2e/sizes.spec.ts`.
- Visual baselines for every screen and state (phases, halts, rejections, empty states), desktop and phone. `tests/e2e/baselines/` (32): the welcome, the tour, the trade screen empty, with an order, with three, paused, halted, closed, a refused order, the phone's ticket, the markets, the portfolio, the leaderboard, how it works, the merge, the traders, a trader, the floor, the results against the firms, the phone's More. Chromium only (the other browsers are held to behaviour).
- Accessibility checks (axe) without violations on every screen. `tests/e2e/accessibility.spec.ts`: every screen and the welcome, the full ticket, the search and the account menu, WCAG 2.1 A and AA, at a desk and on a phone, no rule switched off.
- The budgets above enforced in CI (bundle size check and a Playwright performance trace). `tests/e2e/bundle.mjs` in `web/package.json`'s `e2e` (38.8 KB Brotli of 150), `tests/e2e/performance.spec.ts` with the processor four times slower: the largest paint 284 to 344 ms (of 1.5 s), and no task over 50 ms while the book changes 200 times a second (there were none at all). Memory over hours is the soak's to show ([Performance](performance.md)).

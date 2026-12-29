# Simulator

Bots give every symbol a live, two-sided market so the exchange never looks empty, without any outside data. They run inside a gateway (`DSE_SIM=on`) as in-process sessions on the internal session API ([Gateway](gateway.md)), with bot accounts (`kind = bot`, a trillion dollars and a hundred million shares of each instrument, excluded from the leaderboard and marked "bot" wherever an account name shows).

## Price model

Each symbol has a hidden **fair value** following geometric Brownian motion with per-symbol volatility from the seed data, plus rare jumps ("news": Poisson, about one per symbol per trading day, ±2–8 %), a sector factor shared by symbols of the same sector, and mean reversion toward the last close across the closed phase so days connect. The fair value never appears in any API. Randomness is seeded (`DSE_SIM_SEED`) so a run is reproducible in tests.

## Agents

- **Market makers** (2–3 per symbol): quote a ladder of 3–5 levels each side around fair value with a spread that widens with volatility and inventory; skew quotes against inventory; replace quotes as fair value moves (using cancel/replace, so priority rules apply to them); pull quotes during limit states and halts; participate in auctions with at-the-open/at-the-close orders.
- **Noise traders:** Poisson arrivals of small marketable and passive orders, both sides, with sizes from a heavy-tailed distribution; occasionally use stop orders.
- **Momentum traders:** react to recent returns with marketable orders, so news moves propagate and bands and limit states actually happen sometimes.

- **Traders with a rule of their own**, of whom each looks at the prices everyone sees: a *contrarian* against a move that has gone far, an *auction trader* at the two crosses alone, a *steady* one that works a small piece at a time in a few symbols a day, and a *pairs* trader that buys the laggard of a sector and sells its leader.

To the people who trade with them the bots are **firms**: each has an invented name, a mark and a page that says how it decides ([Website](website.md)). What a page says of a firm is what its code does; one is changed with the other.

Humans can trade against all of them; market makers do not use any information a human cannot see except the fair value.

## Load

Defaults are sized for a small server: about 20 order messages per second per symbol on average, configurable with `DSE_SIM_RATE`. The simulator's CPU use counts toward the gateway's budget ([Performance](performance.md)). Bots respect the same rate limits as FIX sessions, with a higher bot tier.

## How it is built

The code is `fix-gateway/include/dse/gateway/sim/`:

- **The simulator knows nothing of DDS, sessions or the engine.** `sim::Simulator` is told the time, what the market shows of each symbol (the best bid and offer, the last price, the bands, whether a quote is at one, the phase), and what became of its orders; it says what to send through a `sim::Desk`. In the gateway the desk is `sim::Bots`, which turns its orders into the session API's requests and the gateway's books into what it is shown; in the simulated-week test it is the matching engine itself, in process. Its randomness is a 64-bit Mersenne twister from the seed, split into numbers by the simulator's own code (the standard library's distributions are not the same bit for bit everywhere).
- **Ten bots, ten accounts**: `maker-1`, `maker-2`, `maker-3`, `noise`, `taker`, `momentum`, `contrarian`, `auctions`, `steady`, `pairs`, made by the data service (`CREATE_BOT`, [Data service](data-service.md)) with a trillion dollars and 100,000,000 shares of every instrument, credited at its reference price, so that a market maker can offer what it has never bought. A maker quotes every symbol, so its open orders are 24 symbols × its levels × 2, under the 500 an account may have.
- **The fair value**: geometric Brownian motion with the seed's yearly volatility scaled to a trading day of the market's continuous length (a compressed day of 30 minutes moves a day's worth), 40 % of each step shared by the symbols of a sector, a jump of ±2 to 8 % about once a symbol a day, and while the market is closed a pull toward the close with a half-life of two minutes.
- **Market makers** quote 3, 4 and 5 levels a side around the value: half the spread is at least half a tick (two ticks across on the grid) and 0.01 % + 1.2 % of a day's volatility, wider for the second and third maker and with what each holds, and leaning away from it. Missing levels are placed first, nearest first; then the levels that have drifted furthest, a deeper level allowed to drift further. Quotes are pulled while the symbol is not trading and while a quote is at a band; maker 1 sends one order each way for the opening and the closing cross.
- **Noise traders**: Poisson arrivals at 12 % of the rate, half of them marketable (an immediate-or-cancel limit two ticks through the touch, never through the band), most of the rest passive (behind the best by up to seven ticks, cancelled after 5 to 60 s), now and then a stop a percent from the last price; those that trade at once are `taker`'s and those that wait `noise`'s, since an order that meets one of its own account is cancelled ([Market rules](market-rules.md)), and one that waits at the best price would keep all the others from trading; sizes from a Pareto (1.5) distribution of round lots, up to 50; a little more often toward the value than away, which is what makes the price follow it.
- **Momentum traders**: once a second, a symbol that moved more than 0.4 % over 30 s draws an immediate-or-cancel order the same way.
- **The contrarian**: once a second, in a symbol that moved more than 1 % over two minutes, an immediate-or-cancel order the other way, of 2 to 40 round lots, and then none in that symbol for 20 s.
- **The auction trader**: one order in each symbol for each of the two crosses, a side at random, 5 to 34 round lots, 1 % through the last price, so that it trades at what the cross comes to. A symbol that has never traded has no last price and gets none.
- **The steady trader**: at the open it takes each symbol with a chance of one in eight, for the day, to buy (seven in ten) or to sell, and then sends 3 round lots every 30 s.
- **The pairs trader**: once a second, in each sector, the symbol that did best over the last five minutes against the one that did worst: more than 1.5 % apart, the first is sold and the second bought, about $20,000 of each (1 to 50 round lots), and both are left alone for 45 s. Twice as much would have trading pause at a band nearly twice as often.
- **Who they are to people** is one table, `sim::kFirms` (`firms.hpp`): the bot's name, the firm's, the address of its page and the way it trades, in the order the pages show them. The data service and the journal know only the bots' names, so a firm can be renamed without touching what is recorded. The names are held to the bots by `Simulator.EveryBotIsAFirmWithANameOfItsOwn`.
- **The rate** (`DSE_SIM_RATE`, 20) is a budget of messages a second a symbol shared by the makers' placing and re-quoting; the best level of each side is placed whatever the budget, so a book is two-sided first. A quiet market spends about half of it (measured: 8.6 a second a symbol over a simulated week).
- **The bots' rate tier**: a session of kind `bot`, 2,000 messages a second with a burst of 4,000 ([Security](security.md)).
- **One gateway runs them.** `DSE_SIM=on` may be set on every gateway of a deployment: the bots' accounts are on one gateway at a time ([Gateway](gateway.md)), the gateway that has the first one's runs all ten, and the others wait for it. When that gateway stops, another makes the market within seconds; when it dies, once its leases have run out (15 s).
- **On** with `DSE_SIM=on`; the all-in-one (and so a preview, and `docker run` of the gateway's image) has it on unless `DSE_SIM=off`; `deploy/compose.yml` turns it on for its gateway.
- **The ranges the market is held to**: a median spread under 1 % of the price or three ticks, whichever is wider (a cent is half a percent of a $2 stock), the 99th percentile under 5 %; a day's range (high over low) between 0.2 % and 25 %.

Measured over the simulated week (`tests/integration/sim_week_test.cpp`: six symbols of the seed's kinds, five compressed days of 30 minutes' continuous trading, the real matching engine in process): two-sided 99.96 % to 100 % of continuous seconds, never late at the open; median spreads 0.09 % (ZEPHA, $872; QUILO, $48, has 0.16 %: 8 cents) to three ticks (TALLO, $2.10); never more than 14 s without a trade in a symbol that is open; 10 limit states in the week; 1.8 s to run. Over a day of the seed's 24 symbols ten bots send 2 % more messages than the first six alone, and trading pauses as often: 16 times a day with either. The whole exchange with the seed's 24 symbols and every market open (`tests/bench/sim_load.sh`, the release build): 13 % of one processor and 310 MB.

## What the tests hold

- With only bots running, every symbol has a two-sided book within 10 s of the open and during at least 99 % of continuous trading (measured over a simulated week of compressed days). `SimulatedWeek.EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached` (in process, with the real engine), and against the three real services `tests/fix/application/test_simulator.py::test_every_symbol_is_two_sided_and_the_bots_trade`.
- Every symbol trades: never 30 s without a trade while it is open. The same test.
- Spreads and daily volatility stay within configured ranges; at least one limit state per simulated week across all symbols with default settings. The same test; the ranges are above. The fair value's own volatility: `Simulator.AYearOfDaysMovesAsMuchAsTheVolatilitySays`, `Simulator.SymbolsOfOneSectorMoveTogether`.
- Each of the four with a rule of their own keeps to it: `Simulator.TheContrarianSellsWhatRoseAndThenLeavesItAloneForAWhile`, `Simulator.TheAuctionTraderSendsOneOrderForEachCrossAndNothingBetweenThem`, `Simulator.TheSteadyTraderSendsTheSamePieceTheSameWayEveryHalfMinuteOfADay`, `Simulator.ThePairsTraderBuysTheLaggardOfASectorAndSellsItsLeader`.
- Same seed and same inputs give identical bot orders (determinism test). `Simulator.TheSameSeedAndTheSameCallsGiveTheSameOrders`.
- Bots never appear on the leaderboard and are labelled in every API response that names an account. `test_simulator.py::test_a_person_trades_with_them_and_they_are_not_on_the_leaderboard`; their accounts are of kind `bot` (`Accounts.ABotIsMadeOnceWithABalanceAndSharesOfEveryInstrument`, `test_the_bots_are_accounts_of_their_own_kind`). The API names no account but the visitor's own and those of the leaderboard and of the results against the firms; the firms' names are on `GET /firms` and on the floor. A print, a book and a candle name none.

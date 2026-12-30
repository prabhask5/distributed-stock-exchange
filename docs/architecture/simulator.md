# Simulator

Bots give every symbol a live, two-sided market so the exchange never looks empty, without any outside data. They run inside a gateway (`DSE_SIM=on`) as in-process sessions on the internal session API ([Gateway](gateway.md)), with bot accounts (`kind = bot`, excluded from the leaderboard and marked "bot" wherever an account name shows): 24 firms and 120 small traders, each with an account, a session, money and shares of its own. Every order of theirs is sent, checked, journaled, matched and recorded like a person's.

## Price model

Each symbol has a hidden **fair value** following geometric Brownian motion with per-symbol volatility from the seed data, a sector factor shared by symbols of the same sector, and mean reversion toward the last close across the closed phase so days connect. What happens to a company comes as a headline ([News](news.md)), which opens a gap that trades close. The fair value never appears in any API. Randomness is seeded (`DSE_SIM_SEED`) so a run is reproducible in tests.

## Agents

- **Market makers** (2–3 per symbol): quote a ladder of 3–5 levels each side around fair value with a spread that widens with volatility and inventory; skew quotes against inventory; replace quotes as fair value moves (using cancel/replace, so priority rules apply to them); pull quotes during limit states and halts; participate in auctions with at-the-open/at-the-close orders.
- **Noise traders:** Poisson arrivals of small marketable and passive orders, both sides, with sizes from a heavy-tailed distribution; occasionally use stop orders.
- **Momentum traders:** react to recent returns with marketable orders, so news moves propagate and bands and limit states actually happen sometimes.

- **Traders with a rule of their own**, of whom each looks at the prices everyone sees: a *contrarian* against a move that has gone far, an *auction trader* at the two crosses alone, a *steady* one that works a small piece at a time in a few symbols a day, and a *pairs* trader that buys the laggard of a sector and sells its leader.

- **Funds**, fourteen of them, who go by the news, by a plan or by speed, some with borrowed money: see "The crowd".
- **Small traders**, a hundred and twenty, of twelve kinds: with a few thousand dollars, each with its habits, and with something to say.

To the people who trade with them the first ten and the funds are **firms**: each has an invented name, a mark and a page that says how it decides ([Website](website.md)). What a page says of a firm is what its code does; one is changed with the other.

Humans can trade against all of them; market makers do not use any information a human cannot see except the fair value, and those who trade on a headline know how much it is worth before the price does, which is what reading it well is.

## Load

Defaults are sized for a small server: up to about 100 order messages a second a symbol on an average moment, configurable with `DSE_SIM_RATE`, which gives some 500 trades a second over the whole exchange. The simulator's CPU use counts toward the gateway's budget ([Performance](performance.md)). Bots respect the same rate limits as FIX sessions, with a higher bot tier.

## How it is built

The code is `fix-gateway/include/dse/gateway/sim/`:

- **The simulator knows nothing of DDS, sessions or the engine.** `sim::Simulator` is told the time, what the market shows of each symbol (the best bid and offer, the last price, the bands, whether a quote is at one, the phase), and what became of its orders; it says what to send through a `sim::Desk`. In the gateway the desk is `sim::Bots`, which turns its orders into the session API's requests and the gateway's books into what it is shown; in the simulated-week test it is the matching engine itself, in process. Its randomness is a 64-bit Mersenne twister from the seed, split into numbers by the simulator's own code (the standard library's distributions are not the same bit for bit everywhere).
- **Accounts**, made by the data service (`CREATE_BOT`, [Data service](data-service.md)) with what each begins with (`beginnings_of`). A gateway asks for the first one alone until it has that one's lease, which is what makes it the gateway that runs them all, and then gets the others 16 at a time: when a gateway dies, the people who were on it are waiting for their accounts at the same data service (`Bots.AGatewayAsksForOneAccountUntilItRunsTheBotsAndThenForAFewAtATime`). The first ten (`maker-1` to `maker-3`, `noise`, `taker`, `momentum`, `contrarian`, `auctions`, `steady`, `pairs`) have a trillion dollars and 100,000,000 shares of every instrument, so that a market maker can offer what it has never bought. The funds (`fund-…`) have from 60 million dollars to 20 billion and a stake in every company, no two of a size; the short seller and the one that borrows have no shares. A small trader (`small-001` to `small-120`) has $2,000 to $60,000. A maker quotes every symbol, so its open orders are 25 symbols × its levels × 2, under the 500 an account may have.
- **The fair value** begins, whenever a gateway begins to run the bots, where the symbol stands: at its last trade, and before the day has one at the previous close. From there: geometric Brownian motion with the seed's yearly volatility scaled to a trading day of the market's continuous length (a compressed day of 30 minutes moves a day's worth), 40 % of each step shared by the symbols of a sector, and while the market is closed a pull toward the close with a half-life of two minutes.
- **Market makers** quote 3, 4 and 5 levels a side around the value: half the spread is at least half a tick (two ticks across on the grid) and 0.01 % + 1.2 % of a day's volatility, wider for the second and third maker and with what each holds, and leaning away from it. A quote is for 4 to 20 round lots. Missing levels are placed first, nearest first; then the levels that have drifted furthest, a deeper level allowed to drift further. Quotes are pulled while the symbol is not trading and while a quote is at a band; maker 1 sends one order each way for the opening and the closing cross.
- **Noise traders**: Poisson arrivals at 12 % of the rate, half of them marketable (an immediate-or-cancel limit two ticks through the touch, never through the band), most of the rest passive (behind the best by up to seven ticks, cancelled after 5 to 60 s), now and then a stop a percent from the last price; those that trade at once are `taker`'s and those that wait `noise`'s, since an order that meets one of its own account is cancelled ([Market rules](market-rules.md)), and one that waits at the best price would keep all the others from trading; sizes from a Pareto (1.5) distribution of round lots, up to 50; a little more often toward the value than away, which is what makes the price follow it.
- **Waves**: how much goes on follows the day. The rate is multiplied by 0.6 in the middle of the day, by up to 3 just after the open and 2.2 just before the close, and in a company by up to 7 more after a headline about it, which fades by half in 24 seconds. Over a day it comes to about 1. Past 40 messages a second a symbol the makers do not requote more often: nobody could see it.
- **An exchange that cannot keep up is given less to do**: when a maker's quote waits longer than a second for its answer, as on a machine too small for this pace or while an engine comes back, everybody slows down in that symbol by half each second, to a twentieth at least, and comes back by 3 % of the usual pace a second once answers take less than half a second. People's orders are answered in time then, and the exchange is quieter instead of late (`Simulator.TheTradersSlowDownWhileTheExchangeTakesLongToAnswerAndComeBackAfter`).
- **Momentum traders**: once a second, a symbol that moved more than 0.4 % over 30 s draws an immediate-or-cancel order the same way.
- **The contrarian**: once a second, in a symbol that moved more than 1 % over two minutes, an immediate-or-cancel order the other way, of 2 to 40 round lots, and then none in that symbol for 20 s.
- **The auction trader**: one order in each symbol for each of the two crosses, a side at random, 5 to 34 round lots, 1 % through the last price, so that it trades at what the cross comes to. A symbol that has never traded has no last price and gets none.
- **The steady trader**: at the open it takes each symbol with a chance of one in eight, for the day, to buy (seven in ten) or to sell, and then sends 3 round lots every 30 s.
- **The pairs trader**: once a second, in each sector, the symbol that did best over the last five minutes against the one that did worst: more than 1.5 % apart, the first is sold and the second bought, about $20,000 of each (1 to 50 round lots), and both are left alone for 45 s. Twice as much would have trading pause at a band nearly twice as often.
- **The crowd** (`sim::Minds`, `minds.hpp`) decides for the funds and the small traders. It is told what everyone sees of each symbol, and what has been in the news.

  *After a headline* each answers in a window of its own, with the news for as long as the price has not followed it (less than 0.2 % left ends it), in seconds after it:

  | Who | From | To | |
  |---|---|---|---|
  | The high-speed firm | 0 | 8 | many tiny orders |
  | The news firm | 0.5 | 14 | |
  | Takeovers | 1 | 60 | only when a company offers to buy another |
  | World events | 4 | 40 | only what moves more than one company |
  | Growth; the short seller | 6 | 40 | good news alone; bad news alone |
  | The cautious one, on bad news; the one that borrows | 10 | 45 | |
  | Small traders, by kind | 8 to 25 | 50 to 90 | the dip buyer against it, the others with it |
  | Value | 35 | 120 | against it, once the price has gone all the way |

  *Between headlines* a fund works on a plan: a company, a side, so many lots, in pieces every few seconds; when it is done, another after a while. The bank and the state fund choose any company, the short seller what rose the most (and buys back when it owes much), growth what rose the most, value what has moved furthest the other way, the cautious one buys unless the mood is bad, the one that borrows buys what rises until its cash is gone, and the machine has another of three strategies each day. The high-speed firm buys what it has sold and sells what it has bought, up to once a second a symbol. The index fund sends one order in each company for the closing cross.

  *A small trader* trades at chance moments, from once in several minutes (the holder) to several times a minute (the day trader), more when the mood is good or bad and much more after a headline. It spends a part of what it has, its kind's: a hundredth (the saver) to nearly all (the gambler). It never spends what it does not have or sells what it does not hold. One that is worth less than $60 has lost everything: its account is reset, as anyone's can be, and it begins anew.
- **Borrowing**: the funds' orders may borrow, under the rules of everyone ([Gateway](gateway.md), "Borrowing"). One that owes too much has positions closed for it, and that is a headline.
- **Who they are to people** is one table, `sim::kFirms` (`firms.hpp`): the bot's name, the firm's, the address of its page and the way it trades, in the order the pages show them. The data service and the journal know only the bots' names, so a firm can be renamed without touching what is recorded. The names are held to the bots by `Simulator.EveryBotIsAFirmWithANameOfItsOwn`.
- **The rate** (`DSE_SIM_RATE`, 100) is a budget of messages a second a symbol shared by the makers' placing and re-quoting; the best level of each side is placed whatever the budget, so a book is two-sided first.
- **The bots' rate tier**: a session of kind `bot`, 2,000 messages a second with a burst of 4,000 ([Security](security.md)).
- **One gateway runs them.** `DSE_SIM=on` may be set on every gateway of a deployment: the bots' accounts are on one gateway at a time ([Gateway](gateway.md)), the gateway that has the first one's runs them all, and the others wait for it. When that gateway stops, another makes the market within seconds; when it dies, once its leases have run out (15 s).
- **On** with `DSE_SIM=on`; the all-in-one (and so a preview, and `docker run` of the gateway's image) has it on unless `DSE_SIM=off`; `deploy/compose.yml` turns it on for its gateway.
- **The ranges the market is held to**: a median spread under 1 % of the price or three ticks, whichever is wider (a cent is half a percent of a $2 stock), the 99th percentile under 5 %; a day's range (high over low) between 0.2 % and 25 %.

Measured with the seed's 24 companies and the fund, on a day of the default length, the release build on two processors (`tests/bench/sim_load.sh` for the cost): 480 to 680 trades a second, 3,000 to 5,000 messages into the engines, a mean spread of 0.15 % of the price; a fifth to a half of one processor, by the machine, and 370 MB for the three services together. In the simulated week (`tests/integration/sim_week_test.cpp`: six symbols, five days of 30 minutes' continuous trading, the real matching engine in process) every symbol is two-sided for more than 99 % of continuous trading and trades at least every 30 seconds.

## What the tests hold

- With only bots running, every symbol has a two-sided book within 10 s of the open and during at least 99 % of continuous trading (measured over a simulated week of compressed days). `SimulatedWeek.EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached` (in process, with the real engine), and against the three real services `tests/fix/application/test_simulator.py::test_every_symbol_is_two_sided_and_the_bots_trade`.
- Every symbol trades: never 30 s without a trade while it is open. The same test.
- Spreads and daily volatility stay within configured ranges; a headline large enough takes a price to its band. The same test; the ranges are above. The fair value's own volatility: `Simulator.AYearOfDaysMovesAsMuchAsTheVolatilitySays`, `Simulator.SymbolsOfOneSectorMoveTogether`.
- A headline is answered in the order above; the funds and the small traders keep to what they have. `Minds.*` in `tests/gateway/crowd_test.cpp`.
- Each of the four with a rule of their own keeps to it: `Simulator.TheContrarianSellsWhatRoseAndThenLeavesItAloneForAWhile`, `Simulator.TheAuctionTraderSendsOneOrderForEachCrossAndNothingBetweenThem`, `Simulator.TheSteadyTraderSendsTheSamePieceTheSameWayEveryHalfMinuteOfADay`, `Simulator.ThePairsTraderBuysTheLaggardOfASectorAndSellsItsLeader`.
- Same seed and same inputs give identical bot orders (determinism test). `Simulator.TheSameSeedAndTheSameCallsGiveTheSameOrders`.
- Bots never appear on the leaderboard and are labelled in every API response that names an account. `test_simulator.py::test_a_person_trades_with_them_and_they_are_not_on_the_leaderboard`; their accounts are of kind `bot` (`Accounts.ABotIsMadeOnceWithABalanceAndSharesOfEveryInstrument`, `test_the_bots_are_accounts_of_their_own_kind`). The API names no account but the visitor's own and those of the leaderboard and of the results against the firms; the simulated traders' names are on `GET /firms`, `GET /traders` and the `world` channels. A print, a book and a candle name none.

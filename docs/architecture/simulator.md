# Simulator

Bots give every symbol a live, two-sided market, without any outside data. They run inside a gateway (`DSE_SIM=on`) as in-process sessions on the internal session API ([Gateway](gateway.md)), with bot accounts (`kind = bot`, excluded from the leaderboard and marked "bot" wherever an account name shows): 24 firms and 120 small traders, each with an account, a session, money and shares of its own. Every order of theirs is sent, checked, journaled, matched and recorded like a person's.

**Nobody sets a price.** There is no hidden value that the market follows. Each fund has its own opinion of what a company is worth, market makers learn from who trades with them, and the price is what comes of the orders. It can be wrong: it can run, panic and crash.

## Who trades

| Who | What it does |
|---|---|
| **Market makers** (3) | Quote 4, 5 and 6 levels a side in every company. They do not know what a share is worth: each order that takes from them says something, and they move toward it |
| **The high-speed firm** | Runs for offers that stand too low and bids that stand too high for a moment; keeps the fund and its companies in line |
| **The impatient and the patient** (2) | Take and leave orders at chance moments: the flow of everybody who has a reason of their own |
| **Four with a rule** | A momentum trader, a contrarian, one for the two auctions, and one that trades the laggard of an industry against its leader |
| **Funds** (13, and the index fund) | Each with an opinion of every company, its own way of reading a headline, and large orders that it works in pieces for minutes or hours |
| **Small traders** (120) | Twelve kinds with a few thousand dollars each, who mostly read the news late, and have something to say |

To the people who trade with them the first 24 are **firms**: each has an invented name, a mark and a page that says how it decides ([Website](website.md)). What a page says of a firm is what its code does; one is changed with the other.

## Where a price comes from

- **What the makers believe** (`Symbol::believed`) begins where the symbol stands: at its last trade, and before the day has one at the previous close. From then on only orders move it. An order that takes from the makers moves it by the square root of its size, scaled so that a day of ordinary trading comes to the day's move that the seed's volatility says; less three quarters of what they expected of who bought and sold in the last half minute, so that a price does not follow its own past. The others of its industry learn 22 % of it, and what is learnt of the fund every company learns.
- **After a headline** a one-sided stream of orders says far more, and the more the louder the headline was. The makers do not know what the news is worth: those who read it do, and trade until the price is there. Five minutes after a headline a price has gone two thirds to nine tenths of the way (`dse-realism` measures it). A price that a headline names itself is believed at once: an offer to buy a company, or a dividend that has been paid.
- **A maker's quote** stands half a spread from what it believes, wider with the company's volatility, with fear (after a headline, in a crash) and with what it holds, and leans away from what it holds. Near a round number of ticks that is one cent for a giant and one or two percent for a small company.
- **The queue.** A maker comes early to a price to be first in its queue, and leaves one when what stood behind it thins out. Per trade there are some 9 messages to the engine.
- **The lead maker.** Each company has one of the three as its lead ([Market rules](market-rules.md), "Lead market makers"): that one stays when the others step back, and its record is published (`dse.quoting.v1`).
- **The fund** (`WHOLE`) is worth what it holds. When it and its companies are more apart than a trade costs, the high-speed firm sells the one and buys the others at the same moment.

## Speed

Every message has a way to go: `Simulator::distance` says how long one of a trader's takes to the exchange, from 7 µs (the high-speed firm) and 9 to 15 µs (the makers) over 0.07 to 60 ms (the funds) to 60 to 250 ms (small traders), a little different each time. Messages are sent in the order in which they would arrive. So speed decides who trades:

**Races.** When what the makers believe has moved past a quote that still stands, everybody who can see it runs: the makers to take their quotes away, the fast firms and some funds to trade with them. Who arrives first has it. Some ten a minute over the whole exchange, most of them in the companies that move the most. The gateway that runs the bots tells each on `dse.race.v1` with who ran, when each arrived and what it got, and the website shows them in slow motion.

What is measured here is the simulation's own time: the nanoseconds of a race are not the machine's. How fast the machine is stands on [Performance](performance.md).

## The funds

`sim::Minds` (`minds.hpp`) decides for the funds and the small traders. It is told what everyone sees of each symbol, what companies earn, and what has been in the news.

- **An opinion** of each company is a price. It drifts toward where the price is (half the way in 2.5 days) and is changed by research of its own (0.35 of an ordinary day's move a day), by each headline, as that fund reads it (some read badly), and for those who reckon by **what the company earns**: a multiple of a year's earnings, 20 at a bank rate of 3 %, less when money costs more. The value fund pays 12 % less than that, the growth fund 25 % more. That is what ties a price to the business behind it, slowly and never exactly.
- **A plan** is a large order in one company, worked for minutes to most of a day at a few percent of what trades there, in pieces that do not stand out. A fund begins one when the price is far enough from its opinion, and stops when it is there. Those who trade for customers (the pension fund, the bank) begin for reasons of their own.
- **After a headline** each answers in a window of its own, from the news firm at once to the largest and slowest an hour and a half later; small traders of each kind after 8 to 25 seconds.
- **The one that borrows** has the least money of its own. In a panic it has to sell, and with bad luck it goes under.

## The weather

What the whole market is like for days on end (`dse/world/weather.hpp`, `weather_of`): calm, lively, a boom, a slump, or a crash. It is a function of the trading day, so every gateway works out the same. It sets how much prices move, and how most of those who trade the fund lean. On about one day in 260 it **breaks**: at some moment everybody sells, the makers step back, the one that borrows is forced to sell, and the whole market can fall far enough to be paused.

A company goes on as the square root of what it is worth: a giant trades all the time with a gap of a cent, a small one now and then with a wide one. The day has a rush after the open and before the close and a quiet middle, and activity comes in fits of minutes and hours.

## Load

**What they send leaves together**, a hundred times a second (`Bots`, `kSendEvery`). The traders think ten times a second, and when each of their messages arrives is worked out to the microsecond and not waited for (above): so nothing of who was first, how much is traded or how fast they are depends on when the messages really leave, only their order does, and that is kept. Sent one by one, each woke every program of the exchange for itself and had the engine write to its disk ([Messaging](messaging.md#bundles)).

`DSE_SIM_RATE` (100) is how much goes on, for 25 companies: with more, each has less, so that the exchange as a whole stays as busy. By default some 100 to 170 trades a second and 1,000 order messages over the whole exchange, for a tenth to a quarter of one processor with everything it causes ([Performance](performance.md)). What is decided in a tenth of a second is sent evenly over it (`Options::spread`), so that a visitor's order does not wait for a burst.

An exchange that cannot keep up is given less to do: when a quote waits longer than a second for its answer, everybody slows down in that symbol by half each second, to a twentieth at least, and comes back by 3 % a second once answers take less than half a second.

## Firms come and go

A firm has a firm's money (from 60 million dollars to 20 billion), not a trillion. The makers and the others of the first ten have no shares: they borrow what they sell, for as long as they need it.

- **One that has lost seven eighths** of what it began with is wound up in the night, and another of its kind begins with new money, under a name drawn from a pool ([Data service](data-service.md), "The night"). Its page stays, marked as closed.
- **Who trades for others** (the patient and the impatient one, the pension fund, the auctions trader, the index fund, the bank, the insurer) loses as a matter of course: that is what its customers pay for trading at once. They bring a quarter of what is missing each night. What a firm has beyond twice what it began with its owners take out, a tenth a night. Neither counts as made or lost.
- **A small trader** that is worth less than $60 has lost everything: its account is reset, as anyone's can be, and it begins anew.

## How it is built

The code is `fix-gateway/include/dse/gateway/sim/`:

- **The simulator knows nothing of DDS, sessions or the engine.** `sim::Simulator` is told the time, what the market shows of each symbol (the best bid and offer and their sizes, the last price, the bands, whether a quote is at one, the phase), and what became of its orders; it says what to send through a `sim::Desk`. In the gateway the desk is `sim::Bots`, which turns its orders into the session API's requests and the gateway's books into what it is shown; in the tests it is the matching engine itself, in process. Its randomness is a 64-bit Mersenne twister from the seed (`DSE_SIM_SEED`), split into numbers by the simulator's own code (the standard library's distributions are not the same bit for bit everywhere).
- **Accounts** are made by the data service (`CREATE_BOT`, [Data service](data-service.md)) with what each begins with (`beginnings_of`). A gateway asks for the first one alone until it has that one's lease, which is what makes it the gateway that runs them all, and then gets the others 16 at a time: when a gateway dies, the people who were on it are waiting for their accounts at the same data service (`Bots.AGatewayAsksForOneAccountUntilItRunsTheBotsAndThenForAFewAtATime`).
- **Another market is another simulator.** When a company comes, leaves or is split, the bots log out and begin again with what there is to trade then.
- **An order that meets one of its own account** is cancelled ([Market rules](market-rules.md)); that is why those who take and those who leave orders are two accounts.
- **Who they are to people** is one table, `world::kFirms` (`dse/world/firms.hpp`): the bot's name, the first firm's, the address of its page and the way it trades, in the order the pages show them. The journal knows only the bots' names. Who stands behind a bot now is the data service's to say (`FirmFigures.firm_name`).
- **The bots' rate tier**: a session of kind `bot`, 2,000 messages a second with a burst of 4,000 ([Security](security.md)).
- **One gateway runs them.** `DSE_SIM=on` may be set on every gateway of a deployment: the bots' accounts are on one gateway at a time, the gateway that has the first one's runs them all, and the others wait for it. When that gateway stops, another makes the market within seconds; when it dies, once its leases have run out (15 s).
- **On** with `DSE_SIM=on`; the all-in-one (and so a preview, and `docker run` of the gateway's image) has it on unless `DSE_SIM=off`; `deploy/compose.yml` turns it on for its gateway.

## How real it is

Real markets have things in common that random numbers do not ([Cont 2001](https://doi.org/10.1080/713665670), "Empirical properties of asset returns: stylized facts and statistical issues"). Each trading day that is over is measured by seven of them (`realism_of`, `data-service/src/realism.cpp`), and the day's report says how it did:

| Figure | What it says | Within |
|---|---|---|
| `tails` | Most minutes are quiet and a few move a price a lot: the kurtosis of one-minute returns, the median company's | 4 to 200 |
| `memory` | What a price did a minute ago does not say what it does next: the correlation of a minute's return with the one before | −0.22 to 0.2 |
| `nerves` | A restless while is followed by another: the correlation of the sizes of returns, over the next ten minutes | 0.005 to 0.5 |
| `volume` | More is traded when prices move more: the correlation of the two | 0.15 to 0.85 |
| `together` | Companies rise and fall together: the mean correlation of their returns | 0.08 to 0.8 |
| `edges` | The first and the last tenth of the day against its middle, in trading | 1.4 to 6 |
| `giants` | The part of all dollars that the largest fifth of the companies has | 0.45 to 0.97 |

The ranges are wide on purpose: what single days of real markets do lies within them, and what an exchange of random numbers does lies outside. `dse-realism` (`tests/bench/realism.cpp`) runs whole days of the simulator against the real matching engine, with the real news desk, in a minute or two each, and prints the figures: what the numbers here were chosen with. The `budgets` suite runs two days of it and fails when more than one figure is outside its range, or prices stop following the news, so no release goes out with a market that has stopped being one.

## What the tests hold

- With only bots running, every symbol has a two-sided book within 10 s of the open and during at least 99 % of continuous trading. `SimulatedWeek.EverySymbolIsTwoSidedSpreadsAreNarrowAndBandsAreSometimesReached` (in process, with the real engine), and against the three real services `tests/fix/application/test_simulator.py::test_every_symbol_is_two_sided_and_the_bots_trade`.
- Spreads and daily ranges stay within bounds: a median spread under 1 % of the price or three ticks, the 99th percentile under 5 %, a day's range between 0.2 % and 25 %; an offer to buy a company takes its price to the band. The same test.
- Makers learn from orders, and their neighbours a little. `Simulator.MakersWhoseOffersAreTakenBelieveMoreAndTheirNeighboursALittle`.
- What is said of the fund is said of every company. `Simulator.WhatIsSaidOfTheFundMovesEveryCompany`.
- A lead maker is there almost always, and its record says so. `Simulator.ALeadMakerIsThereAlmostAlwaysAndItsRecordSaysSo`.
- Everybody has a distance of its own, and no small trader is near. `Simulator.EverybodyIsAtADistanceOfItsOwnAndNoSmallTraderIsNear`.
- A headline is answered in order; large orders are worked in pieces; who reckons goes by earnings and by the bank's rate; the funds and the small traders keep to what they have. `Minds.*` in `tests/gateway/crowd_test.cpp`.
- Those with a rule keep to it: `Simulator.TheContrarianSellsWhatRoseAndThenLeavesItAloneForAWhile`, `Simulator.TheAuctionTraderSendsOneOrderForEachCrossAndNothingBetweenThem`, `Simulator.ThePairsTraderBuysTheLaggardOfASectorAndSellsItsLeader`.
- Same seed and same inputs give identical bot orders. `Simulator.TheSameSeedAndTheSameCallsGiveTheSameOrders`.
- The weather and the bank are the same whenever they are asked about. `Weather.*`, `Economy.*`.
- Bots never appear on the leaderboard and are labelled in every API response that names an account. `test_simulator.py::test_a_person_trades_with_them_and_they_are_not_on_the_leaderboard`; their accounts are of kind `bot` (`Accounts.ABotIsMadeOnceWithABalanceAndSharesOfEveryInstrument`, `test_the_bots_are_accounts_of_their_own_kind`). The API names no account but the visitor's own and those of the leaderboard and of the results against the firms; the simulated traders' names are on `GET /firms`, `GET /traders`, `GET /races`, `GET /companies` and the `world` channels. A print, a book and a candle name none.

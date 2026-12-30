# News

What happens in the world of the exchange, and how it reaches the price. A real exchange is moved by what is known of its companies; this one has invented companies, so it has invented news. No headline sets a price. It changes what the traders want, their orders go through the book like anyone's, and the price is what comes of that.

## Headlines

- **Kinds.** Of a company, an industry, the economy, the world, a simulated trader, a company's results, analysts, and the exchange itself. Every country, person and company in them is made up. The stories are a table (`stories.cpp`), each with what it makes of the worth of what it is about, in percent, and what it does to the mood. A story does not come again until 26 others have.
- **How often.** Something small every seven or eight minutes of trading, something big about once an hour and a shock about once in a trading day, whatever the length of the day; no two within 90 seconds of each other, and none while the market is closed (`NewsDesk`). Drawn from the simulator's seed. What was announced for a time (results, the bank) comes at that time.
- **One way out.** The gateway that runs the simulated traders asks for a headline on `dse.news.ask.v1`; the data service keeps it, gives it its time and publishes it on `dse.news.v1`; every gateway hears it at once, the asking one too. So the traders read it when a visitor does, and what differs is how quick they are. The same id again is the same headline. What happens in the night the data service says itself.
- **What it says.** The title, a sentence, and which companies it is about and whether it is good or bad for each. How large the effect is thought to be is in the message between the services (`HeadlineEffect.shift_bp`) and in no public API.
- **By hand.** The account whose GitHub login is `DSE_OWNER` can let a story out (`GET /stories`, `POST /headlines`, [Web API](web-api.md)); for everybody else those addresses are not there.

## How a price follows

A headline changes what the funds and the small traders think a company is worth, each by its own reading, and they trade. The market makers do not know what the news is worth. They see an unusual headline, stand further apart, and learn from what is then taken from them, more from each order the louder the news was ([Simulator](simulator.md), "Where a price comes from"). So the price moves because somebody traded, and the traders' order of arrival is what a chart of it shows: the fast one first, then who reads, then who follows a move, then the small traders, and last those who bet that it went too far. Two thirds to nine tenths of the way is behind it after five minutes, and how much of that lasts is for the market to find out.

Two kinds are believed at once, because there is nothing to find out: a price that is named (an offer to buy a company, a dividend that has been paid), and most of a failure.

## What a company earns

Each company has a business (`companies`, `night.cpp`): sales of a quarter, what is left of them, and how fast they grow. A quarter is four trading days, and a quarter of the companies say on each day what they earned, at a time that is known days before.

- **What is expected** is public (`GET /news`, `calendar`; `GET /companies`). **What was earned** is not until it is out: it is in the messages between the services and in no API. A surprise is about a tenth of an ordinary quarter's earnings, and three times that for one in eight.
- **What it means.** The headline moves opinions by the surprise and by what the company expects of the next quarter; from then on the funds that reckon use the new earnings.
- **Business goes with the times**: sales grow faster in a boom and shrink in a slump, and come back to six percent a year.
- **Analysts** of invented houses say between the results what they think a company is worth: a target, and buy or sell. They look at the same earnings as everybody, and are often late.
- **A dividend.** The calmer companies that earn something pay out a third of it, to whoever has shares at the close two days after the results. A share is worth that much less the next morning, and the traders know it.
- **A split.** A share above $500 is split 5, 10 or 20 for one; one that has been under a dollar for five days is put together, 10 to one. Announced three trading days before.

## Companies come and go

- **One fails** now and then: about one in fifty trading days for 25 companies, sooner one that is nervous, has lost money for three quarters, or costs pennies, and never two within six trading days. It says in the night that it cannot pay its lenders, trades for one last day, and leaves: its shares are worth nothing, and who owed some owes nothing.
- **Two come for each that leaves**, one and two days later, of a pool of 131 invented ones that have never been listed (`invented.cpp`), up to 100 companies and 20 of an industry. At that limit none come until others have failed. The website says days before that one will.
- **The index does not jump** when one comes or leaves: what the others counted for is reckoned anew.
- **In the engine** a list that has changed is a new list ([Matching engine](matching-engine.md), "When a market changes"): in the night the engine starts itself again, and orders of that market that were good till cancelled are cancelled.

## The central bank

The economy has a rate of inflation, a number of people out of work, and a central bank (`economy_of`, `common/src/weather.cpp`), all three a function of the trading day and of the [weather](simulator.md#the-weather).

- **It meets** every sixth trading day, at seven tenths of the day, and goes by the rule that real ones are described with ([Taylor 1993](https://doi.org/10.1016/0167-2231(93)90009-L)): its neutral rate, more for inflation above 2 %, less for people out of work. It goes there a quarter of a percent at a time, three at once at most.
- **What was expected** is known, and only the surprise moves prices: all of them, the fund first. The days between bring the figures of inflation and work.
- **The rate matters afterwards**: borrowing money costs it and 1.5 % more, and a year's earnings are worth more shares when money is cheap.

## Mood

How the traders feel, from -100 to 100: the small traders', the firms', and both. Headlines move it and it goes back to calm, half the way in four minutes. The public figure is made of what everyone can see: of the last minute's trades, how much more was bought than sold by those who took the price, by firms and by small traders, and how far the index is from its last close.

## The index and the fund

- **The index** is what all companies are worth at their last prices (shares × price), 1,000 for what they were worth when they came into it. A company counts for what it is worth, so the giants are most of it. The seed gives each company its number of shares.
- **WHOLE** is a fund that holds them all: a listed symbol like any other, with its own book. It is not in the index, and nothing happens to it by itself; the makers quote it at what it holds.

## Remarks

Why a simulated trader made a trade, told by the gateway that runs them (`dse.said.v1`), at most 4 a second of small traders and 3 of firms. The market makers and the high-speed firm trade too often to have a word about each (their races are on `dse.race.v1`). The words are the website's (`screens/world/words.ts`, `screens/firms/small.ts`); the message has the trade and one of thirteen reasons.

## Records and the day that is over

The data service keeps the most there has been of eight things (trades in a second and a minute, the largest trade, a trader's best and worst day, the index, a company's rise and fall in a day) and tells each when it is beaten. When a trading day is over it makes its report: trades and dollars, who made and lost the most, what rose and fell, the largest order and the headline that moved the most, and how much the day was like one of a real exchange ([Simulator](simulator.md#how-real-it-is)).

## What the tests hold

- A price that a headline is about goes most of the way within five minutes. `simulator.answered` in `budgets.toml`, measured by `dse-realism` over whole days.
- Results come from the business, what will be earned is told nobody, dividends, splits, failures and new companies are settled once. `Night.*` in `tests/data`; `Weather.*` and `Economy.*` for the bank.
- A headline moves the price through trades, in the order above. `Minds.TheQuickAnswerAHeadlineFirstTheSmallLaterAndTheValueFirmLast` (`tests/gateway/crowd_test.cpp`), and with the real engine the simulated week.
- It is kept once, told to everybody, and told again when another data service leads. `World.*` in `tests/data/world_test.cpp`.
- Nobody but the owner can let one out, and the size of an effect is in no answer. `World.TheOwnerLetsAStoryOutOfACompanyOfChoice` in `tests/gateway/api_world_test.cpp`.

# News

What happens in the world of the exchange, and how it reaches the price. A real exchange is moved by what is known of its companies; this one has invented companies, so it has invented news. No headline sets a price. It changes what the traders want, their orders go through the book like anyone's, and the price is what comes of that.

## Headlines

- **Kinds.** Of a company, an industry, the economy, the world, a simulated trader, a company's results, and the exchange itself. Every country, person and company in them is made up. The stories are a table (`stories.cpp`), each with what it makes of the worth of what it is about, in percent, and what it does to the mood.
- **How often.** Something small every seven or eight minutes of trading, something big about once an hour and a shock about once in a trading day, whatever the length of the day; no two within 90 seconds of each other, and none while the market is closed (`NewsDesk`). Drawn from the simulator's seed.
- **One way out.** The gateway that runs the simulated traders asks for a headline on `dse.news.ask.v1`; the data service keeps it, gives it its time and publishes it on `dse.news.v1`; every gateway hears it at once, the asking one too. So the traders read it when a visitor does, and what differs is how quick they are. The same id again is the same headline.
- **What it says.** The title, a sentence, and which companies it is about and whether it is good or bad for each. How large the effect is thought to be is in the message between the services (`HeadlineEffect.shift_bp`) and in no public API.
- **By hand.** The account whose GitHub login is `DSE_OWNER` can let a story out (`GET /stories`, `POST /headlines`, [Web API](web-api.md)); for everybody else those addresses are not there.

## How a price follows

The market makers do not read the news. A headline opens a **gap** between what a company is worth and what the makers think it is; those who read it trade into the gap, each round lot that is taken from the makers moves what they think by 0.05 %, and they see what is left of the gap by and by, half of it in 30 seconds of trading and in 8 while the company is paused. So the price moves because somebody traded, and the traders' order of arrival is what a chart of it shows: the fast one first, then who reads, then who follows a move, then the small traders, and last those who bet that it went too far ([Simulator](simulator.md)).

## Company results

A quarter of the companies say what they earned on each trading day, each on every fourth, at a time that is known days before. What is expected of them is public (`GET /news`, `calendar`); what they earned is not until it is out. The dates and the figures are a function of the trading day and the listed companies (`results_of`), so that they are the same wherever they are worked out.

## Mood

How the traders feel, from -100 to 100: the small traders', the firms', and both. Headlines move it and it goes back to calm, half the way in four minutes. The public figure is made of what everyone can see: of the last minute's trades, how much more was bought than sold by those who took the price, by firms and by small traders, and how far the index is from its last close.

## The index and the fund

- **The index** is what all companies are worth at their last prices (shares × price), 1,000 for what they were worth when they came into it. The seed gives each company its number of shares.
- **WHOLE** is a fund that holds them all: a listed symbol like any other, with its own book. It is not in the index, and nothing happens to it by itself; the makers quote it at what it holds.

## Remarks

Why a simulated trader made a trade, told by the gateway that runs them (`dse.said.v1`), at most 4 a second of small traders and 3 of firms. The market makers and the high-speed firm trade too often to have a word about each. The words are the website's (`screens/world/words.ts`, `screens/firms/small.ts`); the message has the trade and one of thirteen reasons.

## Records and the day that is over

The data service keeps the most there has been of eight things (trades in a second and a minute, the largest trade, a trader's best and worst day, the index, a company's rise and fall in a day) and tells each when it is beaten. When a trading day is over it makes its report: trades and dollars, who made and lost the most, what rose and fell, the largest order and the headline that moved the most.

## What the tests hold

- A headline moves the price through trades, in the order above. `Minds.TheQuickAnswerAHeadlineFirstTheSmallLaterAndTheValueFirmLast` (`tests/gateway/crowd_test.cpp`), and with the real engine the simulated week.
- It is kept once, told to everybody, and told again when another data service leads. `World.*` in `tests/data/world_test.cpp`.
- Nobody but the owner can let one out, and the size of an effect is in no answer. `World.TheOwnerLetsAStoryOutOfACompanyOfChoice` in `tests/gateway/api_world_test.cpp`.

// How much a day of the simulator is like a real one: the bots against the real matching engine,
// with the companies of a seed, as fast as it goes. Prints the figures of § Realism and what the
// market did; what the simulator's numbers are chosen with.
//
//   dse-realism <seed directory> [days] [seed] [rate] [first trading day] [news, 0 or 1] [all, 0 or
//   1]
//
// Its last lines are for budgets.toml: of a day's figures, the most that were outside, and how far
// on the way prices were five minutes after a headline, on the day that was slowest.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <print>

#include "dse/data/realism.hpp"
#include "dse/data/seed.hpp"
#include "sim_day.hpp"

namespace {

int run(int argc, char** argv) {
  using namespace dse;
  const auto number = [&](int at, double otherwise) {
    return argc > at ? std::strtod(argv[at], nullptr) : otherwise;
  };
  const auto seed = data::read_seed(argc > 1 ? argv[1] : "deploy/seed");
  if (!seed) {
    std::println(stderr, "{}", seed.error().front());
    return 1;
  }
  std::vector<test::Seeded> companies;
  for (const data::SeedInstrument& one : seed->instruments) {
    companies.push_back({.symbol = one.symbol,
                         .sector = one.sector,
                         .price = one.reference_price,
                         .volatility = static_cast<std::uint32_t>(one.volatility),
                         .shares = one.shares,
                         .fund = one.fund});
  }
  const data::SeedMarket& market = seed->markets.front();
  test::SimulatedDays days(
      companies,
      {.kind = engine::ScheduleKind::compressed,
       .closed_seconds = 60,
       .pre_open_seconds = 120,
       .continuous_seconds = market.continuous_seconds,
       .closing_call_seconds = 180,
       .closing_cutoff_seconds = 30},
      {.seed = static_cast<std::uint64_t>(number(3, 1)), .rate = number(4, 100)},
      static_cast<std::int64_t>(number(5, 62'000)));
  days.with_news(number(6, 1) != 0);
  std::ptrdiff_t outside = 0;
  double answered = 1;
  for (int day = 0; day < static_cast<int>(number(2, 1)); ++day) {
    const test::DayResult result = days.run_a_day();
    std::println(
        "day {}: {} trades ({:.0f}/s), {} messages ({:.1f} a trade), {} refused, mood {:.2f}",
        day + 1, result.trades, static_cast<double>(result.trades) / result.seconds,
        result.messages, static_cast<double>(result.messages) / static_cast<double>(result.trades),
        result.refused, result.mood);
    const auto figures = data::realism_of(result.symbols);
    outside = std::max(outside, std::ranges::count_if(figures, [](const data::RealismFigure& one) {
                         return !one.within();
                       }));
    answered = std::min(answered, days.answered());
    for (const data::RealismFigure& figure : figures) {
      std::println("  {:9} {:7.3f}  [{}, {}] {}", figure.id, figure.value, figure.low, figure.high,
                   figure.within() ? "" : "<<<");
    }
    std::size_t runners = 0;
    std::size_t pulled = 0;
    for (const auto& race : days.exchange().races) {
      runners += race.runners.size();
      pulled += race.runners.front().pulls ? 1 : 0;
    }
    const std::size_t races = days.exchange().races.size();
    std::print("  made, in thousands:");
    for (std::size_t bot = 0; bot < gateway::sim::kFirms.size(); ++bot) {
      const auto who = static_cast<gateway::sim::Bot>(bot);
      std::print(" {} {:.0f}", gateway::sim::bot_name(who), days.made(who) / 1'000);
    }
    std::println("");
    std::println("  five minutes after a headline a price has gone {:.0f} % of the way",
                 100 * days.answered());
    std::println(
        "  {} races, {:.1f} runners each, the maker first in {:.0f} %", races,
        static_cast<double>(runners) / static_cast<double>(std::max<std::size_t>(races, 1)),
        100.0 * static_cast<double>(pulled) / static_cast<double>(std::max<std::size_t>(races, 1)));
    double lead = 0;
    for (std::size_t i = 0; i < companies.size(); ++i) {
      const auto duty = days.simulator().duty(i);
      lead += duty.present / static_cast<double>(companies.size());
      if (number(7, 0) != 0) {
        std::print("  {} {:.0f}% best {:.0f}% {:.1f}b", companies[i].symbol, 100 * duty.present,
                   100 * duty.at_best, 10'000 * duty.apart);
      }
    }
    std::println("");
    std::println("  the lead makers were there for {:.1f} % of it; {} headlines", 100 * lead,
                 days.told().size());
    for (const auto& [second, title] : days.told()) {
      if (number(7, 0) != 0) {
        std::println("    {:6} {}", second, title);
      }
    }
    std::println("  {:6} {:>9} {:>8} {:>7} {:>8} {:>8} {:>7} {:>7} {:>6}", "", "close", "trades/s",
                 "spread", "day %", "range %", "vol/seed", "same", "msg/tr");
    for (std::size_t i = 0; i < companies.size(); ++i) {
      const test::SymbolResult& one = result.about[i];
      std::println("  {:6} {:9.2f} {:8.2f} {:6.1f}b {:+8.2f} {:8.2f} {:7.2f} {:7.2f} {:6.1f}",
                   companies[i].symbol, one.close / 10'000, one.trades / result.seconds,
                   one.spread * 10'000, one.moved * 100, one.range * 100,
                   one.volatility / (companies[i].volatility / 10'000.0 / std::sqrt(252.0)),
                   one.same_side, one.levels / std::max(one.trades, 1.0));
    }
  }
  std::println("simulator.outside {} figures", outside);
  std::println("simulator.answered {:.0f} percent", 100 * answered);
  return 0;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    return 2;
  }
}

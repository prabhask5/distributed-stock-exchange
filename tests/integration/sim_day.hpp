#pragma once

// Whole trading days of the simulator on the real matching engine, with headlines, measured.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "dse/data/realism.hpp"
#include "dse/gateway/sim/random.hpp"
#include "dse/gateway/sim/stories.hpp"
#include "dse/world/weather.hpp"
#include "sim_exchange.hpp"

namespace dse::test {

struct SymbolResult {
  double close = 0;
  double trades = 0;
  /// The median distance of the best bid and offer, as a share of the price.
  double spread = 0;
  double moved = 0;
  double range = 0;
  /// The day's volatility, from its one-minute changes.
  double volatility = 0;
  /// Of its trades, how many took the side that the one before took.
  double same_side = 0;
  /// How often a price of its book changed.
  double levels = 0;
};

struct DayResult {
  std::int64_t trades = 0;
  std::int64_t messages = 0;
  std::int64_t refused = 0;
  double seconds = 0;
  double mood = 0;
  std::vector<data::SymbolDay> symbols;
  std::vector<SymbolResult> about;
};

class SimulatedDays {
 public:
  SimulatedDays(std::vector<Seeded> companies, const engine::Schedule& day,
                gateway::sim::Options options, std::int64_t first_day = 62'000)
      : day_(day),
        companies_(std::move(companies)),
        exchange_(companies_, day),
        simulator_(listings(companies_, day), options, exchange_),
        random_(options.seed ^ 0xFEEDU),
        desk_(options.seed ^ 0xD35CU),
        now_(((1'800'000'000 / cycle()) + 1) * cycle() * kSecond),
        first_day_(first_day) {
    exchange_.now = now_;
    exchange_.view.seed(exchange_.market);
    Input wake;
    wake.kind = InputKind::timer;
    wake.client_order_id = engine::timer_id(engine::TimerKind::wake, 0, 0);
    exchange_.process(wake);
    // The funds have money and shares, the small traders a little of both.
    std::vector<std::int64_t> shares(companies_.size(), 200'000);
    for (std::size_t bot = 0; bot < gateway::sim::kBots; ++bot) {
      const auto who = static_cast<gateway::sim::Bot>(bot);
      const bool small = gateway::sim::is_small(who);
      std::ranges::fill(shares, small ? 20 : 200'000);
      simulator_.has(who, small ? 20'000 : 500'000'000, shares);
    }
  }

  [[nodiscard]] Simulator& simulator() { return simulator_; }
  [[nodiscard]] Harness& exchange() { return exchange_; }

  /// What a bot has made since the day began, in dollars, at the last prices.
  [[nodiscard]] double made(gateway::sim::Bot bot) {
    const Harness::Purse& purse = exchange_.purses[bot];
    double all = purse.cash;
    for (std::size_t i = 0; i < companies_.size(); ++i) {
      if (const auto held = purse.shares.find(Symbol(companies_[i].symbol).key);
          held != purse.shares.end()) {
        all += static_cast<double>(held->second) * static_cast<double>(exchange_.shown(i).last) /
               10'000;
      }
    }
    return all;
  }

  /// Whether anything happens in the world.
  void with_news(bool happens) { with_news_ = happens; }
  /// The headlines of the day, and the second of its trading at which each came.
  [[nodiscard]] const std::vector<std::pair<std::int64_t, std::string>>& told() const {
    return told_;
  }

  DayResult run_a_day() {
    const std::size_t count = companies_.size();
    DayResult result{.seconds = static_cast<double>(day_.continuous_seconds)};
    result.symbols.resize(count);
    result.about.resize(count);
    exchange_.sink.counts.clear();
    exchange_.sent = 0;
    exchange_.refused = 0;
    std::vector<std::vector<double>> spreads(count);
    std::vector<double> high(count, 0);
    std::vector<double> low(count, 0);
    std::vector<double> before(count, 0);
    std::vector<std::int64_t> traded(count, 0);
    std::int64_t second = 0;
    business();
    told_.clear();
    answers_.clear();
    followed_ = shifts_ = 0;
    simulator_.day(first_day_ + day_number_++);
    exchange_.races.clear();
    exchange_.purses.clear();
    const std::int64_t end = now_ + (cycle() * kSecond);
    for (; now_ < end; now_ += kStep) {
      exchange_.advance(now_);
      exchange_.tell(simulator_);
      for (std::size_t i = 0; i < count; ++i) {
        simulator_.state(i, exchange_.shown(i));
      }
      const bool open = exchange_.view.phase() == engine::Phase::continuous;
      if (now_ % kSecond == 0 && open) {
        headlines(second);
        count_answers(second);
        for (std::size_t i = 0; i < count; ++i) {
          const Shown shown = exchange_.shown(i);
          if (shown.last > 0) {
            const auto last = static_cast<double>(shown.last);
            high[i] = std::max(high[i], last);
            low[i] = low[i] == 0 ? last : std::min(low[i], last);
          }
          if (shown.best_bid > 0 && shown.best_ask > 0) {
            spreads[i].push_back(2 * static_cast<double>(shown.best_ask - shown.best_bid) /
                                 static_cast<double>(shown.best_ask + shown.best_bid));
          }
          if (second % 60 == 59 && shown.last > 0) {
            const std::int64_t shares = counted(i).shares;
            result.symbols[i].closes.push_back(static_cast<double>(shown.last));
            result.symbols[i].volumes.push_back(static_cast<double>(shares - traded[i]));
            result.symbols[i].dollars +=
                static_cast<double>(shares - traded[i]) * static_cast<double>(shown.last) / 10'000;
            traded[i] = shares;
          }
          if (before[i] == 0) {
            before[i] = static_cast<double>(shown.last);
          }
        }
        ++second;
      }
      simulator_.tick(now_);
      exchange_.tell(simulator_);
    }
    result.messages = exchange_.sent;
    result.refused = exchange_.refused;
    result.mood = simulator_.mood();
    for (std::size_t i = 0; i < count; ++i) {
      const Sink::Count& counted_ = counted(i);
      data::SymbolDay& day = result.symbols[i];
      day.fund = companies_[i].fund;
      result.trades += counted_.trades;
      SymbolResult& about = result.about[i];
      about.trades = static_cast<double>(counted_.trades);
      about.levels = static_cast<double>(counted_.levels);
      about.same_side = counted_.regular > 1 ? static_cast<double>(counted_.same_side) /
                                                   static_cast<double>(counted_.regular - 1)
                                             : 0;
      if (day.closes.size() < 2) {
        continue;
      }
      about.close = day.closes.back();
      about.moved = (about.close / before[i]) - 1;
      about.range = (high[i] / low[i]) - 1;
      double squares = 0;
      for (std::size_t m = 1; m < day.closes.size(); ++m) {
        const double change = std::log(day.closes[m] / day.closes[m - 1]);
        squares += change * change;
      }
      about.volatility = std::sqrt(squares);
      std::ranges::sort(spreads[i]);
      about.spread = spreads[i].empty() ? 0 : spreads[i][spreads[i].size() / 2];
    }
    return result;
  }

  /// How far prices have gone toward what the headlines were worth, five minutes after each: the
  /// part of it, over all of the day.
  [[nodiscard]] double answered() const { return shifts_ > 0 ? followed_ / shifts_ : 0; }

 private:
  static constexpr std::int64_t kSecond = 1'000'000'000;
  static constexpr std::int64_t kStep = kSecond / 10;

  [[nodiscard]] std::int64_t cycle() const {
    return day_.closed_seconds + day_.pre_open_seconds + day_.continuous_seconds +
           day_.closing_call_seconds;
  }
  [[nodiscard]] const Sink::Count& counted(std::size_t index) {
    return exchange_.sink.counts[Symbol(companies_[index].symbol).key];
  }
  static std::vector<gateway::sim::Listing> listings(const std::vector<Seeded>& companies,
                                                     const engine::Schedule& day) {
    std::vector<gateway::sim::Listing> made;
    made.reserve(companies.size());
    for (const Seeded& one : companies) {
      made.push_back({.symbol = one.symbol,
                      .sector = one.sector,
                      .start = one.price,
                      .volatility = one.volatility,
                      .ticks = {{0, 1}, {10'000, 100}},
                      .day_seconds = day.continuous_seconds,
                      .shares = one.shares,
                      .base = one.price,
                      .fund = one.fund});
    }
    return made;
  }
  /// What a company earns, and when it says so: about as the data service's nights leave it.
  void business() {
    constexpr std::int64_t kQuarter = 4;
    constexpr double kYearsPrice = 20;
    const std::int64_t today = first_day_ + day_number_;
    subjects_.resize(companies_.size());
    for (std::size_t i = 0; i < companies_.size(); ++i) {
      gateway::sim::Subject& one = subjects_[i];
      const Seeded& company = companies_[i];
      if (one.symbol.empty()) {
        one = {.symbol = company.symbol,
               .name = company.symbol,
               .sector = company.sector,
               .price = company.price,
               .fund = company.fund};
        one.will_expect = static_cast<std::int64_t>(static_cast<double>(company.price) / 4 /
                                                    kYearsPrice * std::exp(0.2 * random_.normal()));
        one.results_day = today - kQuarter + static_cast<std::int64_t>(i) % kQuarter;
      }
      if (company.fund) {
        one.results_day = -1;
        continue;
      }
      if (one.results_day < today) {
        one.expected = one.will_expect;
        one.results_day += kQuarter;
        one.results_at = random_.between(0.05, 0.95);
        const double nerves = company.volatility / 10'000.0 / 0.3;
        one.will_say = static_cast<std::int64_t>(static_cast<double>(one.expected) *
                                                 (1 + (0.07 * nerves * random_.normal())));
        one.will_expect = static_cast<std::int64_t>(static_cast<double>(one.will_say) *
                                                    (1.01 + (0.04 * nerves * random_.normal())));
      }
      if (one.price > 0) {
        simulator_.business(i, one.expected * kQuarter, world::economy_of(today).rate);
      }
    }
  }

  void count_answers(std::int64_t second) {
    std::erase_if(answers_, [&](const Answer& one) {
      if (one.due > second) {
        return false;
      }
      const auto last = static_cast<double>(exchange_.shown(one.symbol).last);
      if (last > 0 && std::isfinite(one.from)) {
        followed_ += (std::log(last) - one.from) * one.shift;
        shifts_ += one.shift * one.shift;
      }
      return true;
    });
  }

  /// What the news desk lets out as this second goes by (§ News).
  void headlines(std::int64_t second) {
    if (!with_news_) {
      return;
    }
    const auto length = static_cast<double>(day_.continuous_seconds);
    for (std::size_t i = 0; i < companies_.size(); ++i) {
      if (const auto last = exchange_.shown(i).last; last > 0) {
        subjects_[i].price = last;
      }
    }
    for (const wire::Headline& headline :
         desk_.turn(first_day_ + day_number_ - 1, static_cast<double>(second) / length, 1, length,
                    subjects_)) {
      gateway::sim::News news{.mood = headline.mood_bp() / 10'000.0,
                              .forced = headline.forced(),
                              .takeover = headline.takeover()};
      for (const wire::HeadlineEffect& effect : headline.effects()) {
        const auto known = std::ranges::find(subjects_, std::string_view{effect.symbol().c_str()},
                                             &gateway::sim::Subject::symbol);
        news.effects.push_back({.symbol = static_cast<std::size_t>(known - subjects_.begin()),
                                .shift = effect.shift_bp() / 10'000.0});
      }
      told_.emplace_back(second, headline.title().c_str());
      for (const gateway::sim::News::Effect& effect : news.effects) {
        if (!companies_[effect.symbol].fund && news.effects.size() < 10) {
          answers_.push_back(
              {.symbol = effect.symbol,
               .due = second + kAnswered,
               .shift = std::log1p(effect.shift) * simulator_.heard_as(effect.symbol, news),
               .from = std::log(static_cast<double>(exchange_.shown(effect.symbol).last))});
        }
      }
      simulator_.news(news);
    }
  }

  static constexpr std::int64_t kAnswered = 300;
  struct Answer {
    std::size_t symbol = 0;
    std::int64_t due = 0;
    double shift = 0;
    double from = 0;
  };
  bool with_news_ = true;
  std::vector<std::pair<std::int64_t, std::string>> told_;
  std::vector<Answer> answers_;
  double followed_ = 0;
  double shifts_ = 0;
  engine::Schedule day_;
  std::vector<Seeded> companies_;
  Harness exchange_;
  Simulator simulator_;
  gateway::sim::Random random_;
  gateway::sim::NewsDesk desk_;
  std::vector<gateway::sim::Subject> subjects_;
  std::int64_t now_ = 0;
  std::int64_t first_day_ = 62'000;
  std::int64_t day_number_ = 0;
};

}  // namespace dse::test

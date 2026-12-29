#include "dse/gateway/sim/stories.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

namespace dse::gateway::sim {
namespace {

using enum wire::HeadlineKind;

/// The sector of every company, for what moves them all.
constexpr std::string_view kEverything = "*";

constexpr std::array kStories{
    // One company, up.
    Story{.id = "big-order",
          .title = "{company} wins its largest order ever",
          .detail = "It will take three years to fill.",
          .from = 2,
          .to = 6,
          .mood = 0.04},
    Story{.id = "sold-out",
          .title = "{company} sells out next year’s chips by lunch",
          .detail = "Every factory is booked until spring.",
          .sector = "Technology",
          .from = 5,
          .to = 9,
          .mood = 0.1},
    Story{.id = "drug-works",
          .title = "{company}’s new drug works better than hoped",
          .detail = "Doctors in Osterra could have it within a year.",
          .sector = "Health Care",
          .from = 8,
          .to = 15,
          .mood = 0.08},
    Story{.id = "new-flavour",
          .title = "{company}’s new flavour is sold out everywhere",
          .detail = "People are queueing for it. Nobody planned for this.",
          .sector = "Consumer Staples",
          .from = 2,
          .to = 6,
          .mood = 0.03},
    Story{.id = "hit",
          .title = "{company} has the hit of the season",
          .detail = "Two million people tried it on the first day.",
          .sector = "Communication Services",
          .from = 4,
          .to = 9,
          .mood = 0.04},
    Story{.id = "oil-found",
          .title = "{company} finds more oil than it was looking for",
          .detail = "Off the coast of Veldmark, and close to the surface.",
          .sector = "Energy",
          .from = 4,
          .to = 8,
          .mood = 0.05},
    Story{.id = "vein",
          .title = "{company} finds a new vein",
          .detail = "The oldest mine it has turns out to be the richest.",
          .sector = "Materials",
          .from = 5,
          .to = 12,
          .mood = 0.03},
    Story{.id = "buys-back",
          .title = "{company} buys back its own shares",
          .detail = "It says that they are too cheap.",
          .from = 1.5,
          .to = 4,
          .mood = 0.02},
    Story{.id = "robot-order",
          .title = "{company} will build the robots for Osterra’s harbours",
          .detail = "Forty of them, the first by summer.",
          .sector = "Industrials",
          .from = 3,
          .to = 8,
          .mood = 0.04},
    Story{.id = "new-shops",
          .title = "{company} opens a hundred new shops",
          .detail = "Half of them are in towns that never had one.",
          .sector = "Consumer Discretionary",
          .from = 2,
          .to = 5,
          .mood = 0.02},
    Story{.id = "deposits",
          .title = "People move their savings to {company}",
          .detail = "It has never had so many new customers in a month.",
          .sector = "Financials",
          .from = 2,
          .to = 5,
          .mood = 0.03},
    // One company, down.
    Story{.id = "chief-leaves",
          .title = "The head of {company} leaves without a word",
          .detail = "The company thanks them and says no more.",
          .from = -7,
          .to = -3,
          .mood = -0.06},
    Story{.id = "drug-fails",
          .title = "{company}’s main drug fails its trial",
          .detail = "Two years of work, gone in a morning.",
          .sector = "Health Care",
          .from = -15,
          .to = -9,
          .mood = -0.15},
    Story{.id = "recall",
          .title = "{company} calls back everything it sold in March",
          .detail = "Nobody was hurt. The lorries are on their way.",
          .from = -6,
          .to = -2,
          .mood = -0.05},
    Story{.id = "outage",
          .title = "Half the shops in Osterra cannot take cards",
          .detail = "{company} says it is looking into it.",
          .sector = "Financials",
          .from = -8,
          .to = -4,
          .mood = -0.08},
    Story{.id = "leak",
          .title = "{company} left its customers’ data in the open",
          .detail = "A student found it and told them. It took them a week to answer.",
          .sector = "Technology",
          .from = -8,
          .to = -4,
          .mood = -0.07},
    Story{.id = "flop",
          .title = "Nobody watches {company}’s most expensive show",
          .detail = "It cost more than its last five together.",
          .sector = "Communication Services",
          .from = -8,
          .to = -3,
          .mood = -0.03},
    Story{.id = "strike",
          .title = "{company}’s workers walk out",
          .detail = "They want a day more of rest. Talks begin on Thursday.",
          .from = -5,
          .to = -2,
          .mood = -0.05},
    Story{.id = "crane",
          .title = "{company} loses a ship’s load at sea",
          .detail = "Four hundred containers. The crew is safe.",
          .sector = "Industrials",
          .from = -5,
          .to = -2,
          .mood = -0.04},
    Story{.id = "warm-winter",
          .title = "{company} is left with a warehouse of winter coats",
          .detail = "It has not been cold once.",
          .sector = "Consumer Discretionary",
          .from = -6,
          .to = -2,
          .mood = -0.02},
    Story{.id = "beer",
          .title = "{company} forgot the hops",
          .detail = "A whole month of it tastes of nothing.",
          .sector = "Consumer Staples",
          .from = -8,
          .to = -4,
          .mood = -0.02},
    Story{.id = "well-dry",
          .title = "{company}’s best well runs dry",
          .detail = "It was to last ten more years.",
          .sector = "Energy",
          .from = -8,
          .to = -4,
          .mood = -0.05},
    // Two companies.
    Story{.id = "takeover",
          .title = "{other} offers to buy {company}",
          .detail = "Well over yesterday’s price. Regulators will have a look.",
          .from = 10,
          .to = 14,
          .mood = 0.08,
          .takeover = true},
    // Industries.
    Story{.id = "chip-power",
          .kind = INDUSTRY_NEWS,
          .title = "Power cuts stop chip factories across Osterra",
          .detail = "Nobody can say when they will run again.",
          .sector = "Technology",
          .from = -8,
          .to = -5,
          .mood = -0.2},
    Story{.id = "chip-demand",
          .kind = INDUSTRY_NEWS,
          .title = "Everybody wants new computers at once",
          .detail = "Orders are up by half since spring.",
          .sector = "Technology",
          .from = 3,
          .to = 6,
          .mood = 0.15},
    Story{.id = "grain",
          .kind = INDUSTRY_NEWS,
          .title = "Grain and sugar prices jump",
          .detail = "Food and drink makers will earn less.",
          .sector = "Consumer Staples",
          .from = -5,
          .to = -3,
          .mood = -0.08},
    Story{.id = "harvest",
          .kind = INDUSTRY_NEWS,
          .title = "The best harvest in twenty years",
          .detail = "Flour, sugar and hops have not been this cheap since then.",
          .sector = "Consumer Staples",
          .from = 2,
          .to = 5,
          .mood = 0.08},
    Story{.id = "oil-up",
          .kind = INDUSTRY_NEWS,
          .title = "Oil is dearer than it has been all year",
          .detail = "Whoever sells it is glad. Whoever drives is not.",
          .sector = "Energy",
          .from = 4,
          .to = 7,
          .others = "Industrials:-2|Consumer Discretionary:-2",
          .mood = -0.05},
    Story{.id = "steel",
          .kind = INDUSTRY_NEWS,
          .title = "Builders run out of steel",
          .detail = "Those who dig for it name their price.",
          .sector = "Materials",
          .from = 4,
          .to = 8,
          .others = "Industrials:-3",
          .mood = -0.03},
    Story{.id = "clinics",
          .kind = INDUSTRY_NEWS,
          .title = "Osterra will pay less for its medicines",
          .detail = "A law of four pages, and nobody saw it coming.",
          .sector = "Health Care",
          .from = -7,
          .to = -4,
          .mood = -0.08},
    // The economy.
    Story{.id = "rates-up",
          .kind = ECONOMY_NEWS,
          .title = "The Reserve raises interest rates by surprise",
          .detail = "Borrowing costs more from today. Banks earn more.",
          .sector = kEverything,
          .from = -4,
          .to = -2.5,
          .others = "Financials:+4",
          .mood = -0.3},
    Story{.id = "rates-down",
          .kind = ECONOMY_NEWS,
          .title = "The Reserve cuts interest rates",
          .detail = "Sooner than anybody had expected.",
          .sector = kEverything,
          .from = 2,
          .to = 3.5,
          .others = "Financials:-1",
          .mood = 0.3},
    Story{.id = "jobs",
          .kind = ECONOMY_NEWS,
          .title = "Fewer people are out of work than expected",
          .detail = "The strongest month in three years.",
          .sector = kEverything,
          .from = 1,
          .to = 2.5,
          .mood = 0.2},
    Story{.id = "prices",
          .kind = ECONOMY_NEWS,
          .title = "Everything costs more again",
          .detail = "Prices rose twice as fast as last month.",
          .sector = kEverything,
          .from = -2.5,
          .to = -1,
          .mood = -0.2},
    // The world.
    Story{.id = "border",
          .kind = WORLD_NEWS,
          .title = "Osterra and Veldmark close their border to trade",
          .detail = "Ships are turning around.",
          .sector = "Industrials|Materials",
          .from = -8,
          .to = -6,
          .others = "Energy:+7|Consumer Discretionary:-3",
          .mood = -0.4},
    Story{.id = "border-opens",
          .kind = WORLD_NEWS,
          .title = "Osterra and Veldmark trade freely again",
          .detail = "The first ship left within the hour.",
          .sector = "Industrials|Materials",
          .from = 4,
          .to = 6,
          .others = "Energy:-3",
          .mood = 0.3},
    Story{.id = "vote",
          .kind = WORLD_NEWS,
          .title = "Veldmark votes out its government",
          .detail = "Nobody saw it coming. Nobody knows what is next.",
          .sector = kEverything,
          .from = -3,
          .to = -1.5,
          .mood = -0.25},
    Story{.id = "canal",
          .kind = WORLD_NEWS,
          .title = "A ship is stuck across the Calder Canal",
          .detail = "Two hundred others are waiting behind it.",
          .sector = "Industrials",
          .from = -5,
          .to = -3,
          .others = "Energy:+3",
          .mood = -0.12},
    // The traders themselves.
    Story{.id = "forced",
          .kind = TRADER_NEWS,
          .title = "Cindervane Capital is forced to sell",
          .detail = "Its lenders want their money back today.",
          .from = -12,
          .to = -8,
          .mood = -0.35,
          .trader = "fund-leveraged",
          .forced = true},
    Story{.id = "pile-in",
          .kind = TRADER_NEWS,
          .title = "Small traders pile into {company}",
          .detail = "It started as a joke.",
          .from = 12,
          .to = 20,
          .mood = 0.2},
    Story{.id = "short-report",
          .kind = TRADER_NEWS,
          .title = "Bleakmoor publishes 40 pages about {company}",
          .detail = "The short seller says the numbers cannot be right.",
          .from = -14,
          .to = -8,
          .mood = -0.12,
          .trader = "fund-short"},
    Story{.id = "activist",
          .kind = TRADER_NEWS,
          .title = "Ironpetal wants {company} split in two",
          .detail = "It owns enough of it by now to be heard.",
          .from = 3,
          .to = 7,
          .mood = 0.04,
          .trader = "fund-activist"},
};

/// Whether `name` is one of those that `list` has, divided by `|`.
[[nodiscard]] bool listed(std::string_view list, std::string_view name) {
  if (list == kEverything) {
    return true;
  }
  while (!list.empty()) {
    const std::string_view one = list.substr(0, list.find('|'));
    if (one == name) {
      return true;
    }
    list.remove_prefix(std::min(list.size(), one.size() + 1));
  }
  return false;
}

/// What `others` says of a sector, in percent; 0 when it says nothing.
[[nodiscard]] double said_of(std::string_view others, std::string_view sector) {
  while (!others.empty()) {
    const std::string_view one = others.substr(0, others.find('|'));
    const std::size_t colon = one.find(':');
    if (one.substr(0, colon) == sector) {
      const std::string_view number = one.substr(colon + 1);
      const double size = number.back() - '0';
      return number.front() == '-' ? -size : size;
    }
    others.remove_prefix(std::min(others.size(), one.size() + 1));
  }
  return 0;
}

[[nodiscard]] std::string filled(std::string_view text, const Subject* company,
                                 const Subject* other) {
  std::string out{text};
  const auto put = [&out](std::string_view mark, const Subject* subject) {
    if (const std::size_t at = out.find(mark); at != std::string::npos && subject != nullptr) {
      out.replace(at, mark.size(), subject->name);
    }
  };
  put("{company}", company);
  put("{other}", other);
  return out;
}

void add(wire::Headline& headline, const Subject& subject, double percent) {
  if (headline.effects().size() == wire::HEADLINE_EFFECTS || percent == 0) {
    return;
  }
  wire::HeadlineEffect effect;
  effect.symbol(subject.symbol);
  effect.shift_bp(static_cast<std::int32_t>(std::lround(percent * 100)));
  headline.effects().push_back(effect);
}

[[nodiscard]] std::uint64_t any_id(Random& random) {
  constexpr double kLargest = 9'007'199'254'740'991.0;  // what a double and JavaScript both hold
  return static_cast<std::uint64_t>(random.uniform() * kLargest) + 1;
}

/// A number from others that is the same everywhere, and looks like any.
[[nodiscard]] std::uint64_t mixed(std::uint64_t value) {
  value += 0x9E3779B97F4A7C15ULL;
  value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
  value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
  return value ^ (value >> 31U);
}

[[nodiscard]] const Subject* any_of(std::span<const Subject> subjects, Random& random,
                                    std::string_view sector, const Subject* but = nullptr) {
  std::vector<const Subject*> fit;
  for (const Subject& subject : subjects) {
    if (!subject.fund && &subject != but && (sector.empty() || listed(sector, subject.sector))) {
      fit.push_back(&subject);
    }
  }
  return fit.empty()
             ? nullptr
             : fit[static_cast<std::size_t>(random.uniform() * static_cast<double>(fit.size()))];
}

}  // namespace

std::span<const Story> stories() noexcept { return kStories; }

const Story* story(std::string_view id) noexcept {
  const auto* const found = std::ranges::find(kStories, id, &Story::id);
  return found == kStories.end() ? nullptr : found;
}

std::optional<wire::Headline> tell(const Story& story, std::span<const Subject> subjects,
                                   Random& random, std::string_view symbol) {
  wire::Headline headline;
  const double percent = std::round(random.between(story.from, story.to) * 10) / 10;
  const Subject* company = nullptr;
  const Subject* other = nullptr;
  const bool of_one = story.title.contains("{company}") || story.detail.contains("{company}");
  if (of_one) {
    if (!symbol.empty()) {
      const auto named = std::ranges::find(subjects, symbol, &Subject::symbol);
      company = named != subjects.end() && !named->fund ? &*named : nullptr;
    } else {
      company = any_of(subjects, random, story.sector);
    }
    if (company == nullptr) {
      return std::nullopt;
    }
    add(headline, *company, percent);
    if (story.takeover) {
      other = any_of(subjects, random, {}, company);
      if (other == nullptr) {
        return std::nullopt;
      }
      add(headline, *other, -3);
    }
  } else if (story.forced) {
    // Five companies, whichever it holds.
    std::vector<const Subject*> held;
    for (int tries = 0; held.size() < 5 && tries < 50; ++tries) {
      const Subject* const one = any_of(subjects, random, {});
      if (one != nullptr && std::ranges::find(held, one) == held.end()) {
        held.push_back(one);
        add(headline, *one, percent + random.between(-2, 2));
      }
    }
  } else {
    for (const Subject& subject : subjects) {
      if (subject.fund) {
        continue;
      }
      const double said = said_of(story.others, subject.sector);
      if (said != 0) {
        add(headline, subject, said * random.between(0.8, 1.2));
      } else if (listed(story.sector, subject.sector)) {
        add(headline, subject, percent * random.between(0.8, 1.2));
      }
    }
  }
  if (headline.effects().empty()) {
    return std::nullopt;
  }
  headline.id(any_id(random));
  headline.kind(story.kind);
  headline.title(filled(story.title, company, other).c_str());
  headline.detail(filled(story.detail, company, other).c_str());
  headline.mood_bp(static_cast<std::int32_t>(std::lround(story.mood * 10'000)));
  headline.trader(std::string{story.trader}.c_str());
  headline.forced(story.forced);
  headline.takeover(story.takeover);
  return headline;
}

Size size_of(const Story& story) noexcept {
  if (std::abs(story.mood) >= 0.25) {
    return Size::shock;
  }
  const bool of_many = story.kind != COMPANY_NEWS && !story.title.contains("{company}");
  return of_many || std::max(std::abs(story.from), std::abs(story.to)) >= 9 ? Size::big
                                                                            : Size::small;
}

std::vector<Results> results_of(std::int64_t trading_day, std::span<const Subject> subjects) {
  constexpr std::int64_t kEvery = 4;
  std::vector<Results> found;
  std::int64_t number = 0;
  for (const Subject& subject : subjects) {
    if (subject.fund) {
      continue;
    }
    const std::int64_t turn = number++;
    if ((trading_day + turn) % kEvery != 0) {
      continue;
    }
    std::uint64_t seed = static_cast<std::uint64_t>(trading_day);
    for (const char letter : subject.symbol) {
      seed = mixed(seed ^ static_cast<unsigned char>(letter));
    }
    const auto part = [&seed] {
      seed = mixed(seed);
      return static_cast<double>(seed >> 11U) * 0x1.0p-53;
    };
    Results results{.symbol = subject.symbol, .at = 0.06 + (0.86 * part())};
    // About a sixtieth of its price for three months, and a surprise of a seventh either way.
    const double price = static_cast<double>(subject.price) / 100;
    results.expected = std::max<std::int64_t>(2, std::llround(price / 60 * (0.8 + (0.4 * part()))));
    const double surprise = (part() + part() - 1) * 0.3;
    results.earned = std::max<std::int64_t>(
        1, std::llround(static_cast<double>(results.expected) * (1 + surprise)));
    found.push_back(std::move(results));
  }
  std::ranges::sort(found, {}, &Results::at);
  return found;
}

wire::Headline tell(const Results& results, const Subject& subject, Random& random) {
  const double surprise = static_cast<double>(results.earned - results.expected) /
                          static_cast<double>(results.expected);
  wire::Headline headline;
  headline.id(any_id(random));
  headline.kind(COMPANY_RESULTS);
  const char* const than = results.earned > results.expected   ? "more than expected"
                           : results.earned < results.expected ? "less than expected"
                                                               : "as much as expected";
  headline.title(std::format("{} earns {}", subject.name, than).c_str());
  headline.detail(std::format("${}.{:02} a share. Everybody expected ${}.{:02}.",
                              results.earned / 100, results.earned % 100, results.expected / 100,
                              results.expected % 100)
                      .c_str());
  add(headline, subject, std::clamp(surprise * 45, -11.0, 11.0));
  headline.mood_bp(static_cast<std::int32_t>(std::lround(surprise * 2'000)));
  return headline;
}

std::vector<wire::Headline> NewsDesk::turn(std::int64_t trading_day, double gone, double seconds,
                                           double day_seconds, std::span<const Subject> subjects) {
  std::vector<wire::Headline> out;
  if (trading_day != day_) {
    // What was due before this desk was there has been said by another.
    told_to_ = day_ < 0 ? gone : 0;
    day_ = trading_day;
    quiet_ = 0;
  }
  quiet_ += seconds;
  for (const Results& results : results_of(trading_day, subjects)) {
    if (results.at > told_to_ && results.at <= gone) {
      const auto subject = std::ranges::find(subjects, results.symbol, &Subject::symbol);
      out.push_back(tell(results, *subject, random_));
      quiet_ = 0;
    }
  }
  told_to_ = std::max(told_to_, gone);
  constexpr double kApart = 90;
  if (!out.empty() || quiet_ < kApart) {
    return out;
  }
  // By size: how many a day of six and a half hours has.
  constexpr double kHours = 6.5;
  constexpr double kSmallADay = kHours * 8;
  constexpr double kBigADay = kHours;
  constexpr double kShocksADay = 1.2;
  for (const auto& [size, a_day] :
       {std::pair{Size::shock, kShocksADay}, std::pair{Size::big, kBigADay},
        std::pair{Size::small, kSmallADay}}) {
    if (!random_.chance(a_day * seconds / day_seconds)) {
      continue;
    }
    std::vector<const Story*> fit;
    for (const Story& one : kStories) {
      if (size_of(one) == size) {
        fit.push_back(&one);
      }
    }
    const Story& drawn =
        *fit[static_cast<std::size_t>(random_.uniform() * static_cast<double>(fit.size()))];
    if (auto headline = tell(drawn, subjects, random_)) {
      out.push_back(std::move(*headline));
      quiet_ = 0;
    }
    break;
  }
  return out;
}

}  // namespace dse::gateway::sim

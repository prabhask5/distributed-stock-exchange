#include "dse/gateway/sim/stories.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <utility>

#include "dse/gateway/sim/firms.hpp"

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
          .mood = -0.3,
          .due_only = true},
    Story{.id = "rates-down",
          .kind = ECONOMY_NEWS,
          .title = "The Reserve cuts interest rates",
          .detail = "Sooner than anybody had expected.",
          .sector = kEverything,
          .from = 2,
          .to = 3.5,
          .others = "Financials:-1",
          .mood = 0.3,
          .due_only = true},
    Story{.id = "jobs",
          .kind = ECONOMY_NEWS,
          .title = "Fewer people are out of work than expected",
          .detail = "The strongest month in three years.",
          .sector = kEverything,
          .from = 1,
          .to = 2.5,
          .mood = 0.2,
          .due_only = true},
    Story{.id = "prices",
          .kind = ECONOMY_NEWS,
          .title = "Everything costs more again",
          .detail = "Prices rose twice as fast as last month.",
          .sector = kEverything,
          .from = -2.5,
          .to = -1,
          .mood = -0.2,
          .due_only = true},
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
          .title = "{trader} is forced to sell",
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
          .title = "{trader} publishes 40 pages about {company}",
          .detail = "The short seller says the numbers cannot be right.",
          .from = -14,
          .to = -8,
          .mood = -0.12,
          .trader = "fund-short"},
    Story{.id = "activist",
          .kind = TRADER_NEWS,
          .title = "{trader} wants {company} split in two",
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
                                 const Subject* other, std::string_view trader) {
  std::string out{text};
  const auto put = [&out](std::string_view mark, const Subject* subject) {
    if (const std::size_t at = out.find(mark); at != std::string::npos && subject != nullptr) {
      out.replace(at, mark.size(), subject->name);
    }
  };
  put("{company}", company);
  put("{other}", other);
  constexpr std::string_view kTrader = "{trader}";
  if (const std::size_t at = out.find(kTrader); at != std::string::npos) {
    out.replace(at, kTrader.size(), trader);
  }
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

/// Ten-thousandths of a dollar as people write them: `$1.23`, and `-$0.45`.
[[nodiscard]] std::string dollars_of(std::int64_t amount) {
  const std::int64_t cents = std::llround(static_cast<double>(std::abs(amount)) / 100);
  return std::format("{}${}.{:02}", amount < 0 && cents != 0 ? "-" : "", cents / 100, cents % 100);
}
/// Hundredths of a percent as percent: `3.25%`.
[[nodiscard]] std::string percent_of(std::int64_t basis_points) {
  return std::format("{}{}.{:02}%", basis_points < 0 ? "-" : "", std::abs(basis_points) / 100,
                     std::abs(basis_points) % 100);
}

/// What happens to every company: said of the fund that has them all, and of those industries by
/// themselves for which it is another matter.
void add_to_all(wire::Headline& headline, std::span<const Subject> subjects, double percent,
                std::string_view others, Random& random) {
  for (const Subject& subject : subjects) {
    if (subject.fund) {
      add(headline, subject, percent);
    } else if (const double said = said_of(others, subject.sector); said != 0) {
      add(headline, subject, said * random.between(0.8, 1.2));
    }
  }
}

}  // namespace

std::span<const Story> stories() noexcept { return kStories; }

const Story* story(std::string_view id) noexcept {
  const auto* const found = std::ranges::find(kStories, id, &Story::id);
  return found == kStories.end() ? nullptr : found;
}

std::optional<wire::Headline> tell(const Story& story, std::span<const Subject> subjects,
                                   Random& random, std::string_view symbol,
                                   std::string_view trader) {
  wire::Headline headline;
  if (trader.empty() && !story.trader.empty()) {
    trader = std::ranges::find(kFirms, story.trader, &FirmName::bot)->name;
  }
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
    if (story.sector == kEverything) {
      add_to_all(headline, subjects, percent, story.others, random);
    }
    for (const Subject& subject : subjects) {
      if (subject.fund || story.sector == kEverything) {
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
  headline.title(filled(story.title, company, other, trader).c_str());
  headline.detail(filled(story.detail, company, other, trader).c_str());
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

wire::Headline tell_results(const Subject& subject, Random& random) {
  // How much more or less it is than thought, against what a company of this price usually earns:
  // about a sixtieth of it in a quarter.
  const auto cents = [](std::int64_t amount) {
    return std::llround(static_cast<double>(amount) / 100);
  };
  // What is the same in cents is the same to everybody.
  const bool as_much = cents(subject.will_say) == cents(subject.expected);
  const auto difference = as_much ? 0.0 : static_cast<double>(subject.will_say - subject.expected);
  const double usual = std::max(static_cast<double>(std::abs(subject.expected)),
                                static_cast<double>(subject.price) / 90);
  const double surprise = usual > 0 ? difference / usual : 0;
  const double ahead =
      usual > 0 ? static_cast<double>(subject.will_expect - subject.will_say) / usual : 0;
  wire::Headline headline;
  headline.id(any_id(random));
  headline.kind(COMPANY_RESULTS);
  const std::string title =
      subject.will_say >= 0   ? std::format("{} earns {}", subject.name,
                                          as_much        ? "as much as expected"
                                            : surprise > 0 ? "more than expected"
                                                           : "less than expected")
      : subject.expected >= 0 ? std::format("{} loses money, which nobody expected", subject.name)
                              : std::format("{} loses {}", subject.name,
                                            as_much        ? "as much as expected"
                                            : surprise > 0 ? "less than feared"
                                                           : "more than feared");
  headline.title(title.c_str());
  headline.detail(
      std::format("{} a share. Everybody expected {}. It expects {} for the next quarter.",
                  dollars_of(subject.will_say), dollars_of(subject.expected),
                  dollars_of(subject.will_expect))
          .c_str());
  const double percent =
      std::clamp((surprise * 40) + (std::clamp(ahead, -0.3, 0.3) * 12), -14.0, 14.0);
  add(headline, subject, percent);
  headline.mood_bp(static_cast<std::int32_t>(std::lround(std::clamp(surprise, -0.5, 0.5) * 1'500)));
  return headline;
}

wire::Headline tell_bank(const world::Economy& economy, std::span<const Subject> subjects,
                         Random& random) {
  wire::Headline headline;
  headline.id(any_id(random));
  headline.kind(ECONOMY_NEWS);
  const std::int64_t change = economy.rate - economy.before;
  if (change == 0) {
    headline.title(
        std::format("The Reserve leaves its rate at {}", percent_of(economy.rate)).c_str());
    headline.detail(std::format("Prices rise by {} a year, and {} are out of work.",
                                percent_of(economy.inflation), percent_of(economy.unemployment))
                        .c_str());
    headline.mood_bp(500);
    return headline;
  }
  const double steps = static_cast<double>(std::abs(change)) / 25;
  const double much = 0.7 + (0.3 * steps);
  headline.title(std::format("The Reserve {} its rate to {}", change > 0 ? "raises" : "cuts",
                             percent_of(economy.rate))
                     .c_str());
  headline.detail(std::format("It was {}. Prices rise by {} a year, and {} are out of work.",
                              percent_of(economy.before), percent_of(economy.inflation),
                              percent_of(economy.unemployment))
                      .c_str());
  const Story* const like = story(change > 0 ? "rates-up" : "rates-down");
  add_to_all(headline, subjects, random.between(like->from, like->to) * much, like->others, random);
  headline.mood_bp(static_cast<std::int32_t>(std::lround(like->mood * much * 10'000)));
  return headline;
}

std::optional<wire::Headline> tell_numbers(std::int64_t trading_day,
                                           std::span<const Subject> subjects, Random& random) {
  constexpr std::int64_t kEvery = 6;
  const std::int64_t turn = trading_day % kEvery;
  if (turn != 2 && turn != 4) {
    return std::nullopt;
  }
  const world::Economy now = world::economy_of(trading_day);
  const world::Economy then = world::economy_of(trading_day - kEvery);
  wire::Headline headline;
  headline.id(any_id(random));
  headline.kind(ECONOMY_NEWS);
  const bool prices = turn == 2;
  const std::int64_t is = prices ? now.inflation : now.unemployment;
  const std::int64_t was = prices ? then.inflation : then.unemployment;
  headline.title((prices ? std::format("Prices rise by {} a year", percent_of(is))
                         : std::format("{} are out of work", percent_of(is)))
                     .c_str());
  headline.detail(std::format("It was {} the time before. The Reserve looks at it when it meets.",
                              percent_of(was))
                      .c_str());
  // More of either is worse: dearer money, or fewer who buy.
  const double percent =
      std::clamp(static_cast<double>(was - is) * (prices ? 0.03 : 0.02), -2.0, 2.0);
  add_to_all(headline, subjects, percent, {}, random);
  headline.mood_bp(static_cast<std::int32_t>(std::lround(percent * 700)));
  return headline;
}

std::optional<wire::Headline> tell_analyst(std::span<const Subject> subjects, Random& random) {
  constexpr std::array<std::string_view, 6> kHouses{"Merrowby Research", "Haldane & Pyke",
                                                    "Corvane Research",  "Tillwick Securities",
                                                    "Oxmere Partners",   "Brindlecote"};
  const Subject* const company = any_of(subjects, random, {});
  if (company == nullptr || company->price <= 0) {
    return std::nullopt;
  }
  const std::string_view house =
      kHouses.at(static_cast<std::size_t>(random.uniform() * static_cast<double>(kHouses.size())));
  // What it earns in a year, eighteen times or so, against what it costs; and who asks for an
  // opinion gets one: they like most of what they look at.
  const double price = static_cast<double>(company->price);
  const double worth = company->expected > 0
                           ? static_cast<double>(company->expected) * 4 * random.between(15, 22)
                           : price * random.between(0.7, 1.1);
  const double ratio =
      std::clamp(0.55 + (0.45 * worth / price), 0.6, 1.6) * random.between(0.95, 1.12);
  const auto target = static_cast<std::int64_t>(price * ratio / 10'000) * 10'000;
  if (target <= 0) {
    return std::nullopt;
  }
  wire::Headline headline;
  headline.id(any_id(random));
  headline.kind(COMPANY_NEWS);
  const char* const says = ratio > 1.12 ? "buy" : ratio < 0.94 ? "sell" : "hold";
  headline.title(std::format("{} says to {} {}", house, says, company->name).c_str());
  headline.detail(
      std::format("It thinks that a share is worth ${} in a year.", target / 10'000).c_str());
  add(headline, *company, std::clamp((ratio - 1.02) * 12, -4.0, 4.0));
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
    economy_ = world::economy_of(trading_day);
    weather_ = world::weather_of(trading_day);
  }
  quiet_ += seconds;
  const auto due = [&](double at) { return at > told_to_ && at <= gone; };
  for (const Subject& subject : subjects) {
    if (!subject.fund && subject.results_day == trading_day && due(subject.results_at)) {
      out.push_back(tell_results(subject, random_));
      quiet_ = 0;
    }
  }
  if (economy_.meets && due(kBankAt)) {
    out.push_back(tell_bank(economy_, subjects, random_));
    quiet_ = 0;
  }
  if (due(kNumbersAt)) {
    if (auto numbers = tell_numbers(trading_day, subjects, random_)) {
      out.push_back(std::move(*numbers));
      quiet_ = 0;
    }
  }
  if (weather_.breaks_at > 0 && due(std::min(weather_.breaks_at + 0.01, 0.99))) {
    // Nothing has happened: everybody sells because everybody does (§ Simulator, "The weather").
    wire::Headline headline;
    headline.id(any_id(random_));
    headline.kind(TRADER_NEWS);
    headline.title("Everybody sells at once");
    headline.detail("Nobody can say what began it. Buyers have stepped back.");
    out.push_back(std::move(headline));
    quiet_ = 0;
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
      if (size_of(one) == size && !one.due_only && !std::ranges::contains(lately_, one.id)) {
        fit.push_back(&one);
      }
    }
    // Of the small things, a quarter is what somebody thinks of a company; and everything, once all
    // else has been said.
    if (size == Size::small && (fit.empty() || random_.chance(0.25))) {
      if (auto opinion = tell_analyst(subjects, random_)) {
        out.push_back(std::move(*opinion));
        quiet_ = 0;
      }
      break;
    }
    if (fit.empty()) {
      break;
    }
    const Story& drawn =
        *fit[static_cast<std::size_t>(random_.uniform() * static_cast<double>(fit.size()))];
    const auto called = names_.find(drawn.trader);
    if (auto headline = tell(drawn, subjects, random_, {},
                             called != names_.end() ? called->second : std::string{})) {
      // Not again before a good many others.
      constexpr std::size_t kOthers = 26;
      lately_.push_back(drawn.id);
      if (lately_.size() > kOthers) {
        lately_.pop_front();
      }
      out.push_back(std::move(*headline));
      quiet_ = 0;
    }
    break;
  }
  return out;
}

}  // namespace dse::gateway::sim

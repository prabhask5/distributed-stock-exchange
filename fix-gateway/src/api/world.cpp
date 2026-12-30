#include "dse/gateway/api/world.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <ranges>
#include <utility>

#include "dse/gateway/api/floor.hpp"
#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/risk.hpp"
#include "dse/gateway/sim/firms.hpp"
#include "dse/gateway/sim/simulator.hpp"
#include "dse/world/weather.hpp"

namespace dse::gateway::api {
namespace {

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kDay = 86'400 * kSecond;
constexpr std::int64_t kPricesPerDollar = 10'000;
constexpr std::size_t kFirms = sim::kFirms.size();

static_assert(static_cast<std::size_t>(TraderKind::giant) ==
              static_cast<std::size_t>(sim::Style::giant));
static_assert(static_cast<std::size_t>(TraderKind::saver) ==
              static_cast<std::size_t>(sim::Style::giant) + sim::kSmallKinds);

[[nodiscard]] bool small(std::size_t place) { return place >= kFirms; }
/// The kinds of firm are those of `sim::Style`, and those of small trader come after them.
[[nodiscard]] TraderKind kind_at(std::size_t place) {
  const std::size_t number = small(place)
                                 ? static_cast<std::size_t>(sim::Style::giant) + 1 +
                                       static_cast<std::size_t>(sim::small_kind(place - kFirms))
                                 : static_cast<std::size_t>(sim::kFirms.at(place).style);
  return static_cast<TraderKind>(number);
}
/// Those whose trades are the market's own and say nothing of how anybody feels.
[[nodiscard]] bool makes_markets(std::size_t place) {
  return !small(place) && (sim::kFirms.at(place).style == sim::Style::market_maker ||
                           sim::kFirms.at(place).style == sim::Style::high_speed);
}

[[nodiscard]] std::int64_t dollars(std::int64_t notional) { return notional / kPricesPerDollar; }

/// In whole cents: a company's earnings have no more.
[[nodiscard]] std::int64_t cent(std::int64_t amount) { return amount / 100 * 100; }

[[nodiscard]] std::string percent_between(std::int64_t from, std::int64_t to) {
  return percent_text(from > 0 ? (to - from) * 10'000 / from : 0);
}

[[nodiscard]] std::int64_t last_of(const Books& books, std::string_view symbol) {
  const Book* const book = books.find(symbol_key(symbol));
  if (book == nullptr) {
    return 0;
  }
  return book->statistics.last() > 0 ? book->statistics.last() : book->statistics.previous_close();
}

[[nodiscard]] HeadlineKind kind_of(wire::HeadlineKind kind) {
  return static_cast<HeadlineKind>(static_cast<std::uint32_t>(kind));
}

}  // namespace

std::string World::id_at(std::size_t place) const {
  if (small(place)) {
    return sim::small_bot(place - kFirms);
  }
  const auto known = traders_.find(place);
  return known != traders_.end() && known->second.figures.firm_id().size() > 0
             ? std::string{known->second.figures.firm_id().c_str()}
             : std::string{sim::kFirms.at(place).id};
}
std::string World::name_at(std::size_t place) const {
  if (small(place)) {
    return sim::small_name(place - kFirms);
  }
  const auto known = traders_.find(place);
  return known != traders_.end() && known->second.figures.firm_name().size() > 0
             ? std::string{known->second.figures.firm_name().c_str()}
             : std::string{sim::kFirms.at(place).name};
}

Remark World::remark_of(const wire::Said& said, std::size_t place) const {
  const bool traded = said.quantity() > 0;
  return {.time = time_text(said.at()),
          .trader = id_at(place),
          .name = name_at(place),
          .small = small(place),
          .why = static_cast<Why>(
              std::min<std::uint32_t>(said.why(), static_cast<std::uint32_t>(Why::forced))),
          .symbol = traded ? std::optional{std::string{said.symbol().c_str()}} : std::nullopt,
          .side = side_of(said.side()),
          .quantity = said.quantity(),
          .price = price_text(said.price())};
}

std::optional<std::size_t> World::place_of(std::string_view bot) {
  const auto* const firm = std::ranges::find(sim::kFirms, bot, &sim::FirmName::bot);
  if (firm != sim::kFirms.end()) {
    return static_cast<std::size_t>(firm - sim::kFirms.begin());
  }
  if (bot.starts_with("small-")) {
    for (std::size_t i = 0; i < sim::kCrowd; ++i) {
      if (sim::small_bot(i) == bot) {
        return kFirms + i;
      }
    }
  }
  return std::nullopt;
}

void World::told(const wire::FirmFigures& figures) {
  const auto known = places_.find(figures.account_id());
  const auto place =
      known != places_.end() ? std::optional{known->second} : place_of(figures.name().c_str());
  // One of a later version's simulator is passed over: this one has no name for it.
  if (place) {
    places_[figures.account_id()] = *place;
    traders_[*place].figures = figures;
  }
}

void World::told(const wire::Fortune& fortune) {
  fortunes_.insert_or_assign(fortune.account_id(), fortune);
}

void World::told(const wire::Company& company) {
  companies_.insert_or_assign(company.symbol().c_str(), company);
}

void World::told(const wire::Quoting& quoting) {
  quoting_.insert_or_assign(quoting.symbol().c_str(), quoting);
}

void World::told(const wire::RaceRun& race) {
  RaceInfo info{.symbol = race.symbol().c_str(),
                .time = time_text(race.at()),
                .side = side_of(race.side()),
                .price = price_text(race.price()),
                .runners = {}};
  for (const wire::RaceRunner& runner : race.runners()) {
    // One of a later version's simulator is passed over: this one has no name for it.
    if (const auto place = place_of(runner.trader().c_str())) {
      info.runners.push_back({.trader = id_at(*place),
                              .name = name_at(*place),
                              .pulls = runner.pulls(),
                              .microseconds = static_cast<double>(runner.nanoseconds()) / 1'000,
                              .won = runner.won(),
                              .quantity = runner.quantity()});
    }
  }
  ++races_now_;
  constexpr std::size_t kOfOne = 8;
  constexpr std::size_t kOfAll = 30;
  auto& own = races_[info.symbol];
  own.push_front(info);
  own.resize(std::min(own.size(), kOfOne));
  all_races_.push_front(std::move(info));
  all_races_.resize(std::min(all_races_.size(), kOfAll));
}

Races World::races(std::string_view symbol) const {
  Races body;
  if (symbol.empty()) {
    body.races.assign(all_races_.begin(), all_races_.end());
  } else if (const auto own = races_.find(symbol); own != races_.end()) {
    body.races.assign(own->second.begin(), own->second.end());
  }
  return body;
}

void World::measured(std::int64_t now, std::uint64_t messages_per_second, std::uint32_t ack_p50_us,
                     std::uint32_t ack_p99_us) {
  constexpr std::int64_t kMinute = 60 * kSecond;
  constexpr std::size_t kHour = 60;
  if (now / kMinute == minute_ || (messages_per_second == 0 && minutes_.empty())) {
    return;
  }
  // The first is what is seen now, before a minute is over.
  minute_ = now / kMinute;
  minutes_.push_back({.time = time_text(minute_ * kMinute),
                      .messages_per_second = messages_per_second,
                      .ack_p50_us = ack_p99_us > 0 ? std::optional{ack_p50_us} : std::nullopt,
                      .ack_p99_us = ack_p99_us > 0 ? std::optional{ack_p99_us} : std::nullopt,
                      .races = std::exchange(races_now_, 0)});
  while (minutes_.size() > kHour) {
    minutes_.pop_front();
  }
}

std::optional<std::pair<std::int64_t, std::int64_t>> World::trading_of(std::int64_t trading_day,
                                                                       std::int64_t now) const {
  if (!schedule_) {
    return std::nullopt;
  }
  // From phase to phase, for as many days as anything is known ahead of.
  constexpr int kDaysAhead = 8;
  constexpr int kPhases = 6;
  std::int64_t at = now;
  for (int step = 0; step < kPhases * kDaysAhead; ++step) {
    const trading::PhaseWindow window = trading::phase_at(*schedule_, at);
    if (window.trading_day > trading_day) {
      return std::nullopt;
    }
    if (window.trading_day == trading_day && window.phase == trading::Phase::continuous) {
      return std::pair{window.begin, window.end};
    }
    at = window.end;
  }
  return std::nullopt;
}

Companies World::companies(std::int64_t now) const {
  Companies body;
  const std::int64_t today = schedule_ ? trading::phase_at(*schedule_, now).trading_day : 0;
  const auto begins = [&](std::int64_t trading_day) {
    const auto window = trading_day > 0 ? trading_of(trading_day, now) : std::nullopt;
    return window ? std::optional{time_text(window->first)} : std::nullopt;
  };
  std::map<std::int64_t, std::optional<std::pair<std::int64_t, std::int64_t>>> days;
  for (const wire::Instrument& instrument : instruments_) {
    CompanyInfo info{.symbol = instrument.symbol().c_str()};
    if (const auto found = companies_.find(info.symbol);
        found != companies_.end() && !found->second.fund()) {
      const wire::Company& company = found->second;
      if (company.sales() > 0) {
        const std::int64_t day = company.results_day();
        if (!days.contains(day)) {
          days[day] = trading_of(day, now);
        }
        std::int64_t earned = company.earned();
        if (const auto& window = days.at(day)) {
          const std::int64_t at =
              window->first + ((window->second - window->first) / 10'000 * company.results_at_bp());
          info.results_time = time_text(at);
          if (at <= now) {
            // It has said so today: the night turns the page.
            earned = company.will_say();
          }
        } else if (day == today) {
          earned = company.will_say();
        }
        info.earned =
            company.earned() != 0 ? std::optional{price_text(cent(earned))} : std::nullopt;
        info.expected = price_text(cent(company.expected()));
        info.sales = company.sales();
      }
      if (company.dividend() > 0) {
        if (auto at = begins(company.dividend_day())) {
          info.dividend = DividendInfo{.amount = price_text(company.dividend()), .time = *at};
        }
      }
      if (company.split_into() > 0) {
        if (auto at = begins(company.split_day())) {
          info.split =
              SplitInfo{.into = company.split_into(), .from = company.split_from(), .time = *at};
        }
      }
      if (company.lendable() > 0) {
        info.borrow =
            BorrowInfo{.available = std::max<std::int64_t>(0, company.lendable() - company.lent()),
                       .borrowed = company.lent(),
                       .rate_percent = percent_text(company.lending_bp())};
      }
      info.last_day = begins(company.last_day());
      constexpr std::int64_t kNewFor = 20;
      if (company.since_day() > 0 && today - company.since_day() < kNewFor) {
        info.is_new = true;
      }
    }
    if (const auto quoting = quoting_.find(info.symbol); quoting != quoting_.end()) {
      if (const auto place = place_of(quoting->second.lead().c_str())) {
        info.lead = LeadMaker{.id = id_at(*place),
                              .name = name_at(*place),
                              .present_percent = percent_text(quoting->second.present_bp()),
                              .at_best_percent = percent_text(quoting->second.at_best_bp()),
                              .spread_percent = percent_text(quoting->second.apart_bp())};
      }
    }
    body.companies.push_back(std::move(info));
  }
  std::ranges::sort(body.companies, {}, &CompanyInfo::symbol);
  return body;
}

void World::told(const wire::RecordSet& record) {
  records_.insert_or_assign(record.record(), record);
}

void World::told(const wire::DayReport& day) {
  constexpr std::size_t kReports = 8;
  reports_.insert_or_assign(day.trading_day(), day);
  while (reports_.size() > kReports) {
    reports_.erase(reports_.begin());
  }
}

bool World::told(const wire::Headline& headline, const Books& books) {
  if (std::ranges::any_of(
          headlines_, [&](const wire::Headline& known) { return known.id() == headline.id(); })) {
    return false;
  }
  const bool is_newest = headlines_.empty() || headlines_.back().at() <= headline.at();
  headlines_.push_back(headline);
  if (!is_newest) {
    std::ranges::stable_sort(headlines_, {}, [](const wire::Headline& one) { return one.at(); });
  }
  // How far a price goes from here: what it was before anybody had read it.
  constexpr std::size_t kFollowed = 6;
  if (headline.effects().size() <= kFollowed) {
    for (const wire::HeadlineEffect& effect : headline.effects()) {
      if (const std::int64_t last = last_of(books, effect.symbol().c_str()); last > 0) {
        before_[headline.id()][effect.symbol().c_str()] = last;
      }
    }
  }
  if (headlines_.size() > kHeadlines) {
    before_.erase(headlines_.front().id());
    headlines_.pop_front();
  }
  return true;
}

void World::told(const wire::Said& said) {
  const auto place = place_of(said.name().c_str());
  if (!place) {
    return;
  }
  Remark remark = remark_of(said, *place);
  std::deque<Remark>& diary = traders_[*place].diary;
  diary.push_front(remark);
  if (diary.size() > kDiary) {
    diary.pop_back();
  }
  remarks_.push_front(remark);
  if (remarks_.size() > kRemarks) {
    remarks_.pop_back();
  }
  new_remarks_.insert(new_remarks_.begin(), std::move(remark));
  if (new_remarks_.size() > kRemarks) {
    new_remarks_.pop_back();
  }
}

void World::traded(const wire::FloorSecond& second) {
  if (second.second() <= 0) {
    return;
  }
  Second& kept = seconds_.at(static_cast<std::size_t>(second.second()) % kSeconds);
  if (kept.second > second.second()) {
    return;
  }
  if (kept.second != second.second()) {
    kept.second = second.second();
    kept.cells.clear();
  }
  for (const wire::FloorCell& cell : second.cells()) {
    kept.cells.push_back({.account_id = cell.account_id(),
                          .symbol = cell.symbol().c_str(),
                          .bought = cell.bought(),
                          .sold = cell.sold(),
                          .trades = cell.trades()});
  }
}

void World::listed(const std::vector<wire::Instrument>& instruments,
                   const trading::Schedule& schedule) {
  instruments_ = instruments;
  schedule_ = schedule;
}

IndexInfo World::index(const Books& books) const {
  double now = 0;
  double close = 0;
  double base = 0;
  for (const auto& [symbol, company] : companies_) {
    if (company.fund()) {
      continue;
    }
    const auto shares = static_cast<double>(company.shares());
    const Book* const book = books.find(symbol_key(symbol));
    const std::int64_t last = last_of(books, symbol);
    const std::int64_t closed = book != nullptr ? book->statistics.previous_close() : 0;
    base += shares * static_cast<double>(company.base());
    now += shares * static_cast<double>(last > 0 ? last : company.base());
    close += shares * static_cast<double>(closed > 0 ? closed : company.base());
  }
  if (base <= 0 || close <= 0) {
    return {.value = "1000.00", .change_percent = "0.00"};
  }
  constexpr double kHundredths = 100'000;
  return {.value = percent_text(std::llround(now / base * kHundredths)),
          .change_percent = percent_text(std::llround(((now / close) - 1) * 10'000))};
}

void World::feel(std::int64_t second, const Books& books) {
  // What was bought against what was sold in the last minute, without those who make markets.
  constexpr std::int64_t kLately = 60;
  Flow firms;
  Flow little;
  Flow people;
  for (const Second& kept : seconds_) {
    if (kept.second <= second - kLately || kept.second > second) {
      continue;
    }
    for (const Cell& cell : kept.cells) {
      const auto place = places_.find(cell.account_id);
      Flow* flow = &people;
      if (cell.account_id != 0) {
        if (place == places_.end() || makes_markets(place->second)) {
          continue;
        }
        flow = small(place->second) ? &little : &firms;
      }
      flow->bought += static_cast<double>(cell.bought);
      flow->sold += static_cast<double>(cell.sold);
    }
  }
  // And how many companies are up on the day, and how far all of them are.
  int up = 0;
  int down = 0;
  for (const auto& [symbol, company] : companies_) {
    const Book* const book = books.find(symbol_key(symbol));
    if (company.fund() || book == nullptr || book->statistics.last() == 0) {
      continue;
    }
    up += book->statistics.last() > book->statistics.previous_close() ? 1 : 0;
    down += book->statistics.last() < book->statistics.previous_close() ? 1 : 0;
  }
  const double breadth = up + down > 0 ? static_cast<double>(up - down) / (up + down) : 0;
  const double firms_now = (0.7 * firms.lean()) + (0.3 * breadth);
  const double small_now = (0.7 * little.lean()) + (0.3 * breadth);
  const Flow everybody{.bought = firms.bought + little.bought + people.bought,
                       .sold = firms.sold + little.sold + people.sold};
  const double all_now =
      (0.35 * firms.lean()) + (0.2 * little.lean()) + (0.1 * everybody.lean()) + (0.35 * breadth);
  // It changes within half a minute and does not jump about.
  constexpr double kPart = 1.0 / 15;
  mood_firms_ += (firms_now - mood_firms_) * kPart;
  mood_small_ += (small_now - mood_small_) * kPart;
  mood_all_ += (all_now - mood_all_) * kPart;
}

MoodInfo World::mood() const {
  const auto shown = [](double mood) {
    return static_cast<std::int32_t>(std::lround(std::clamp(mood, -1.0, 1.0) * 100));
  };
  return {.all = shown(mood_all_), .firms = shown(mood_firms_), .small = shown(mood_small_)};
}

Headline World::shown(const wire::Headline& headline) const {
  Headline body{.id = std::to_string(headline.id()),
                .time = time_text(headline.at()),
                .kind = kind_of(headline.kind()),
                .title = headline.title().c_str(),
                .detail = headline.detail().c_str(),
                .about = {},
                .trader = std::nullopt,
                .by_owner = headline.by_owner() ? std::optional{true} : std::nullopt};
  if (const auto place = place_of(headline.trader().c_str())) {
    body.trader = id_at(*place);
  }
  const auto before = before_.find(headline.id());
  for (const wire::HeadlineEffect& effect : headline.effects()) {
    HeadlineAbout about{.symbol = effect.symbol().c_str(),
                        .good = effect.shift_bp() > 0,
                        .moved_percent = std::nullopt};
    const auto prices = prices_.find(about.symbol);
    if (before != before_.end() && prices != prices_.end() && !prices->second.empty()) {
      if (const auto was = before->second.find(about.symbol); was != before->second.end()) {
        about.moved_percent = percent_between(was->second, prices->second.back().second);
      }
    }
    body.about.push_back(std::move(about));
  }
  // The most shaken first.
  return body;
}

namespace {

[[nodiscard]] std::optional<PauseInfo> pause_info(const wire::WholePause& pause) {
  if (pause.level() == 0) {
    return std::nullopt;
  }
  return PauseInfo{
      .level = pause.level(),
      .time = time_text(pause.at()),
      .until = pause.until() > 0 ? std::optional{time_text(pause.until())} : std::nullopt,
      .fell_percent = percent_text(pause.fell_bp())};
}

}  // namespace

WorldUpdate World::update(std::int64_t second, const Books& books) {
  constexpr std::size_t kKept = 301;
  for (const auto& [symbol, company] : companies_) {
    if (const std::int64_t last = last_of(books, symbol); last > 0) {
      auto& kept = prices_[symbol];
      kept.emplace_back(second, last);
      if (kept.size() > kKept) {
        kept.pop_front();
      }
    }
  }
  feel(second, books);
  WorldUpdate body{.time = time_text(second * kSecond),
                   .index = index(books),
                   .mood = mood(),
                   .pause = pause_info(pause_),
                   .remarks = std::exchange(new_remarks_, {})};
  const Second& kept = seconds_.at(static_cast<std::size_t>(second) % kSeconds);
  if (kept.second == second) {
    std::uint64_t sides = 0;
    std::int64_t notional = 0;
    for (const Cell& cell : kept.cells) {
      sides += cell.trades;
      notional += cell.bought;
    }
    // Every trade has two sides, and what was bought was sold.
    body.trades = static_cast<std::uint32_t>(sides / 2);
    body.dollars = dollars(notional);
  }
  return body;
}

WorldSnapshot World::snapshot(const Books& books) const {
  constexpr std::int64_t kShown = 60;
  constexpr std::size_t kShownHeadlines = 30;
  WorldSnapshot body{.index = index(books),
                     .mood = mood(),
                     .pause = pause_info(pause_),
                     .trades = {},
                     .headlines = {},
                     .remarks = {remarks_.begin(), remarks_.end()}};
  std::int64_t newest = 0;
  for (const Second& kept : seconds_) {
    newest = std::max(newest, kept.second);
  }
  for (std::int64_t second = newest - kShown + 1; second <= newest; ++second) {
    std::uint64_t sides = 0;
    if (second > 0) {
      const Second& kept = seconds_.at(static_cast<std::size_t>(second) % kSeconds);
      if (kept.second == second) {
        for (const Cell& cell : kept.cells) {
          sides += cell.trades;
        }
      }
    }
    body.trades.push_back(static_cast<std::uint32_t>(sides / 2));
  }
  for (auto headline = headlines_.rbegin();
       headline != headlines_.rend() && body.headlines.size() < kShownHeadlines; ++headline) {
    body.headlines.push_back(shown(*headline));
  }
  return body;
}

WorldTrades World::trades(std::int64_t second) const {
  WorldTrades body{.time = time_text(second * kSecond), .moves = {}};
  const Second& kept =
      seconds_.at(static_cast<std::size_t>(std::max<std::int64_t>(second, 0)) % kSeconds);
  if (kept.second != second) {
    return body;
  }
  for (const Cell& cell : kept.cells) {
    const auto place = places_.find(cell.account_id);
    if (cell.account_id != 0 && place == places_.end()) {
      continue;
    }
    body.moves.push_back({.trader = cell.account_id == 0 ? "people" : id_at(place->second),
                          .symbol = cell.symbol,
                          .net = dollars(cell.bought - cell.sold),
                          .trades = cell.trades});
  }
  std::ranges::sort(body.moves, [](const TraderMove& a, const TraderMove& b) {
    return std::abs(a.net) > std::abs(b.net);
  });
  // The small traders have a share of it that is theirs: beside a firm's their trades are nothing.
  std::size_t firms = 0;
  std::size_t little = 0;
  std::erase_if(body.moves, [&](const TraderMove& move) {
    return move.trader.starts_with("small-") ? ++little > kMostSmall : ++firms > kMostTrades;
  });
  return body;
}

MadeOver World::made_over(const wire::Fortune* fortune, std::int64_t today) {
  const std::int64_t now = fortune != nullptr ? fortune->made() : 0;
  const auto since = [&](std::int64_t length) {
    // What it had made by the last day that began before then; from its beginning if none did.
    std::int64_t was = 0;
    if (fortune != nullptr) {
      for (const wire::FortunePoint& point : fortune->days()) {
        if (point.at() > fortune->at() - length) {
          break;
        }
        was = point.made();
      }
    }
    return price_text(now - was);
  };
  return {.day = price_text(today),
          .week = since(7 * kDay),
          .month = since(30 * kDay),
          .all = price_text(now)};
}

std::vector<MadePoint> World::points(const wire::Fortune& fortune) {
  std::vector<MadePoint> all;
  all.reserve(fortune.days().size() + 1);
  for (const wire::FortunePoint& point : fortune.days()) {
    all.push_back({.time = time_text(point.at()), .made = price_text(point.made())});
  }
  all.push_back({.time = time_text(fortune.at()), .made = price_text(fortune.made())});
  return all;
}

TraderInfo World::info(std::size_t place) const {
  const Known& known = traders_.at(place);
  const auto fortune = fortunes_.find(known.figures.account_id());
  const wire::Fortune* const has = fortune != fortunes_.end() ? &fortune->second : nullptr;
  return {.id = id_at(place),
          .name = name_at(place),
          .small = small(place),
          .kind = kind_at(place),
          .trades = known.figures.trades(),
          .open_orders = known.figures.open_orders(),
          .worth = has != nullptr ? std::optional{price_text(has->equity())} : std::nullopt,
          .made = made_over(has, known.figures.made()),
          .times_broke = has != nullptr && has->times_broke() > 0
                             ? std::optional{has->times_broke()}
                             : std::nullopt,
          .distance_us =
              static_cast<double>(sim::Simulator::distance(static_cast<sim::Bot>(place))) / 1'000,
          .since = !small(place) && known.figures.since() > 0
                       ? std::optional{time_text(known.figures.since())}
                       : std::nullopt};
}

Traders World::traders() const {
  Traders body;
  for (const auto& [place, known] : traders_) {
    if (known.figures.account_id() != 0) {
      body.traders.push_back(info(place));
    }
  }
  return body;
}

std::optional<TraderPage> World::trader(std::string_view id) const {
  for (const auto& [place, known] : traders_) {
    if (known.figures.account_id() == 0 || id_at(place) != id) {
      continue;
    }
    TraderPage body{.trader = info(place),
                    .history = {},
                    .diary = {known.diary.begin(), known.diary.end()},
                    .last_day = {}};
    if (const auto fortune = fortunes_.find(known.figures.account_id());
        fortune != fortunes_.end()) {
      body.history = points(fortune->second);
    }
    for (const wire::FirmShares& shares : known.figures.last_day_shares()) {
      body.last_day.push_back({.symbol = shares.symbol().c_str(), .quantity = shares.quantity()});
    }
    return body;
  }
  return std::nullopt;
}

std::optional<AccountHistory> World::account(std::uint64_t account_id) const {
  const auto fortune = fortunes_.find(account_id);
  if (fortune == fortunes_.end()) {
    return std::nullopt;
  }
  const wire::Fortune& has = fortune->second;
  const std::int64_t today =
      has.days().empty() ? has.made() : has.made() - has.days().back().made();
  return AccountHistory{
      .worth = price_text(has.equity()), .made = made_over(&has, today), .history = points(has)};
}

ExchangeHistory World::history() const {
  ExchangeHistory body;
  for (const wire::ExchangeDay& day : days_kept_.days()) {
    body.days.push_back({.time = time_text(day.at()),
                         .trades = day.trades(),
                         .with_people = day.with_people(),
                         .dollars = dollars(day.notional()),
                         .index = percent_text(day.index_value())});
  }
  // The traders of a kind have points of the same days: they are added up by them.
  struct Sum {
    std::uint32_t traders = 0;
    bool little = false;
    std::map<std::int64_t, std::int64_t> made;
  };
  std::map<TraderKind, Sum> kinds;
  for (const auto& [place, known] : traders_) {
    const auto fortune = fortunes_.find(known.figures.account_id());
    if (fortune == fortunes_.end()) {
      continue;
    }
    Sum& sum = kinds[kind_at(place)];
    ++sum.traders;
    sum.little = small(place);
    for (const wire::FortunePoint& point : fortune->second.days()) {
      sum.made[point.at()] += point.made();
    }
    // What each has now was worked out at one time for all, but not always told again.
    sum.made[days_kept_.at()] += fortune->second.made();
  }
  for (const auto& [kind, sum] : kinds) {
    KindHistory history{.kind = kind, .small = sum.little, .traders = sum.traders, .history = {}};
    for (const auto& [at, made] : sum.made) {
      history.history.push_back({.time = time_text(at), .made = price_text(made)});
    }
    body.kinds.push_back(std::move(history));
  }
  return body;
}

std::vector<sim::Subject> World::subjects(const Books* books) const {
  std::vector<sim::Subject> all;
  for (const wire::Instrument& instrument : instruments_) {
    const std::int64_t last = books != nullptr ? last_of(*books, instrument.symbol().c_str()) : 0;
    all.push_back({.symbol = instrument.symbol().c_str(),
                   .name = instrument.display_name().c_str(),
                   .sector = instrument.sector().c_str(),
                   .price = last > 0 ? last : instrument.reference_price(),
                   .fund = is_fund(instrument.symbol().c_str())});
  }
  std::ranges::sort(all, {}, &sim::Subject::symbol);
  return all;
}

News World::news(std::int64_t now, const Books& /*books*/) const {
  News body;
  for (const auto& headline : std::views::reverse(headlines_)) {
    body.headlines.push_back(shown(headline));
  }
  if (schedule_ && !instruments_.empty()) {
    const std::int64_t today = trading::phase_at(*schedule_, now).trading_day;
    constexpr std::int64_t kDaysAhead = 3;
    std::map<std::int64_t, std::optional<std::pair<std::int64_t, std::int64_t>>> days;
    for (std::int64_t day = today; day < today + kDaysAhead; ++day) {
      days[day] = trading_of(day, now);
    }
    for (const wire::Instrument& instrument : instruments_) {
      const auto found = companies_.find(instrument.symbol().c_str());
      if (found == companies_.end() || found->second.fund() || found->second.sales() == 0) {
        continue;
      }
      const wire::Company& company = found->second;
      const auto window = days.find(company.results_day());
      if (window == days.end() || !window->second) {
        continue;
      }
      const auto [begin, end] = *window->second;
      const std::int64_t due = begin + ((end - begin) / 10'000 * company.results_at_bp());
      body.calendar.push_back({.symbol = company.symbol().c_str(),
                               .time = time_text(due),
                               .expected = price_text(cent(company.expected())),
                               .earned = due <= now
                                             ? std::optional{price_text(cent(company.will_say()))}
                                             : std::nullopt});
    }
    std::ranges::sort(body.calendar, {}, &ResultsDate::time);
    // The bank says what it has decided in the afternoon: until then its rate is that of before.
    const auto said_at = [&](std::int64_t day) -> std::optional<std::int64_t> {
      const auto window = trading_of(day, now);
      return window ? std::optional{window->first +
                                    static_cast<std::int64_t>(
                                        sim::kBankAt *
                                        static_cast<double>(window->second - window->first))}
                    : std::nullopt;
    };
    const world::Economy economy = world::economy_of(today);
    const auto at_today = economy.meets ? said_at(today) : std::nullopt;
    const bool waits = at_today && *at_today > now;
    BankInfo bank{
        .rate = percent_text(waits ? economy.before : economy.rate),
        .before = percent_text(waits ? world::economy_of(today - 1).before : economy.before),
        .inflation = percent_text(economy.inflation),
        .unemployment = percent_text(economy.unemployment),
        .next_time = std::nullopt};
    for (std::int64_t day = waits ? today : today + 1; day <= today + 6 && !bank.next_time; ++day) {
      if (world::economy_of(day).meets) {
        const auto at = said_at(day);
        bank.next_time = at ? std::optional{time_text(*at)} : std::nullopt;
      }
    }
    body.bank = std::move(bank);
  }
  const auto traders_of = [this](const auto& rows) {
    std::vector<DayTrader> shown_rows;
    for (const wire::DayTrader& row : rows) {
      if (const auto place = place_of(row.name().c_str())) {
        shown_rows.push_back({.id = id_at(*place),
                              .name = name_at(*place),
                              .made = price_text(row.made()),
                              .trades = row.trades()});
      }
    }
    return shown_rows;
  };
  const auto moves_of = [](const auto& rows) {
    std::vector<DayMove> shown_rows;
    shown_rows.reserve(rows.size());
    for (const wire::DayMove& row : rows) {
      shown_rows.push_back({.symbol = row.symbol().c_str(),
                            .close = price_text(row.close()),
                            .change_percent = percent_text(row.change_bp())});
    }
    return shown_rows;
  };
  for (const auto& [number, day] : std::views::reverse(reports_)) {
    DayReport report{.time = time_text(day.at()),
                     .trades = day.trades(),
                     .dollars = dollars(day.notional()),
                     .best = traders_of(day.best()),
                     .worst = traders_of(day.worst()),
                     .small_best = traders_of(day.small_best()),
                     .small_worst = traders_of(day.small_worst()),
                     .up = moves_of(day.up()),
                     .down = moves_of(day.down()),
                     .largest = std::nullopt,
                     .headline = day.headline_title().size() == 0
                                     ? std::nullopt
                                     : std::optional{std::string{day.headline_title().c_str()}}};
    if (const auto place = place_of(day.largest_trader().c_str())) {
      report.largest = DayLargest{.trader = name_at(*place),
                                  .symbol = day.largest_symbol().c_str(),
                                  .side = side_of(day.largest_side()),
                                  .quantity = day.largest_quantity(),
                                  .dollars = dollars(day.largest_notional())};
    }
    for (const wire::RealismFigure& figure : day.realism()) {
      constexpr double kParts = 10'000;
      report.realism.push_back({.id = figure.id().c_str(),
                                .value = static_cast<double>(figure.value()) / kParts,
                                .low = static_cast<double>(figure.low()) / kParts,
                                .high = static_cast<double>(figure.high()) / kParts});
    }
    body.days.push_back(std::move(report));
  }
  for (const auto& [number, record] : records_) {
    if (number == 0 || number > static_cast<std::uint32_t>(RecordKind::biggest_fall) + 1) {
      continue;
    }
    const auto kind = static_cast<RecordKind>(number - 1);
    const auto text = [&](std::int64_t value) {
      switch (kind) {
        case RecordKind::busiest_second:
        case RecordKind::busiest_minute:
          return std::to_string(value);
        case RecordKind::largest_trade:
        case RecordKind::best_day:
        case RecordKind::worst_day:
          return price_text(value);
        case RecordKind::highest_index:
        case RecordKind::biggest_rise:
        case RecordKind::biggest_fall:
          return percent_text(value);
      }
      return std::to_string(value);
    };
    const auto place = place_of(record.trader().c_str());
    body.records.push_back(
        {.record = kind,
         .value = text(record.value()),
         .before = record.before() != 0 ? std::optional{text(record.before())} : std::nullopt,
         .time = time_text(record.at()),
         .trader = place ? std::optional{name_at(*place)} : std::nullopt,
         .symbol = record.symbol().size() > 0 ? std::optional{std::string{record.symbol().c_str()}}
                                              : std::nullopt});
  }
  return body;
}

Movers World::movers(std::string_view symbol, std::uint32_t seconds, std::int64_t now) const {
  constexpr std::size_t kMost = 10;
  Movers body{.symbol = std::string{symbol},
              .seconds = seconds,
              .change_percent = "0.00",
              .buyers = {},
              .sellers = {},
              .headline = std::nullopt};
  const std::int64_t from = (now / kSecond) - static_cast<std::int64_t>(seconds);
  std::map<std::uint64_t, Cell> sums;
  for (const Second& kept : seconds_) {
    if (kept.second < from) {
      continue;
    }
    for (const Cell& cell : kept.cells) {
      if (cell.symbol == symbol) {
        Cell& sum = sums[cell.account_id];
        sum.bought += cell.bought;
        sum.sold += cell.sold;
        sum.trades += cell.trades;
      }
    }
  }
  std::vector<Mover> all;
  for (const auto& [account_id, sum] : sums) {
    const auto place = places_.find(account_id);
    if (account_id != 0 && place == places_.end()) {
      continue;
    }
    all.push_back({.trader = account_id == 0 ? std::nullopt : std::optional{id_at(place->second)},
                   .name = account_id == 0 ? "People" : name_at(place->second),
                   .small = account_id != 0 && small(place->second),
                   .bought = dollars(sum.bought),
                   .sold = dollars(sum.sold),
                   .trades = sum.trades});
  }
  const auto net = [](const Mover& mover) { return mover.bought - mover.sold; };
  std::ranges::sort(all, std::greater{}, net);
  for (const Mover& mover : all) {
    if (net(mover) > 0 && body.buyers.size() < kMost) {
      body.buyers.push_back(mover);
    }
  }
  for (const Mover& mover : std::views::reverse(all)) {
    if (net(mover) < 0 && body.sellers.size() < kMost) {
      body.sellers.push_back(mover);
    }
  }
  if (const auto kept = prices_.find(symbol); kept != prices_.end() && !kept->second.empty()) {
    const auto first =
        std::ranges::find_if(kept->second, [&](const auto& price) { return price.first >= from; });
    if (first != kept->second.end()) {
      body.change_percent = percent_between(first->second, kept->second.back().second);
    }
  }
  constexpr std::int64_t kBefore = 900;
  for (const auto& headline : std::views::reverse(headlines_)) {
    if (headline.at() / kSecond < from - kBefore) {
      break;
    }
    if (std::ranges::any_of(headline.effects(), [&](const wire::HeadlineEffect& effect) {
          return symbol == effect.symbol().c_str();
        })) {
      body.headline = shown(headline);
      break;
    }
  }
  return body;
}

Stories World::stories() {
  Stories body;
  for (const sim::Story& story : sim::stories()) {
    body.stories.push_back(
        {.id = std::string{story.id},
         .kind = kind_of(story.kind),
         .title = std::string{story.title},
         .detail = std::string{story.detail},
         .of_company = story.title.contains("{company}") || story.detail.contains("{company}")});
  }
  return body;
}

std::optional<wire::Headline> World::let_out(const HeadlineRequest& request,
                                             std::uint64_t seed) const {
  const sim::Story* const story = sim::story(request.story);
  if (story == nullptr) {
    return std::nullopt;
  }
  sim::Random random(seed);
  const std::vector<sim::Subject> all = subjects(nullptr);
  const auto trader = place_of(story->trader);
  auto headline = sim::tell(*story, all, random, request.symbol.value_or(std::string{}),
                            trader ? name_at(*trader) : std::string{});
  if (headline) {
    headline->by_owner(true);
  }
  return headline;
}

std::int64_t World::shares(std::string_view symbol) const {
  const auto company = companies_.find(symbol);
  return company != companies_.end() ? company->second.shares() : 0;
}

bool World::is_fund(std::string_view symbol) const {
  const auto company = companies_.find(symbol);
  return company != companies_.end() && company->second.fund();
}

std::string write(const Traders& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const TraderPage& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const AccountHistory& body) {
  return glz::write_json(body).value_or(std::string{});
}
std::string write(const ExchangeHistory& body) {
  return glz::write_json(body).value_or(std::string{});
}
std::string write(const News& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Movers& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Companies& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Races& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Speed& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Stories& body) { return glz::write_json(body).value_or(std::string{}); }

std::optional<HeadlineRequest> read_headline_request(std::string_view json) {
  HeadlineRequest request;
  constexpr glz::opts kRead{.null_terminated = false, .error_on_unknown_keys = false};
  if (json.empty() || glz::read<kRead>(request, json)) {
    return std::nullopt;
  }
  return request;
}

}  // namespace dse::gateway::api

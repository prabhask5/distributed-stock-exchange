#include "dse/data/world_told.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <map>
#include <random>
#include <utility>
#include <vector>

#include "dse/common/log.hpp"
#include "dse/common/schedule.hpp"
#include "dse/data/fortunes.hpp"
#include "dse/data/margin.hpp"
#include "dse/data/night.hpp"
#include "dse/data/world.hpp"
#include "dse/dds/topics.hpp"
#include "dse/wire/orders.hpp"

namespace dse::data {

namespace {

/// How often it is looked at what there is of each company to borrow.
constexpr std::int64_t kCompaniesEvery = 10'000'000'000;
constexpr std::int64_t kSecond = 1'000'000'000;
/// A report older than this is history when it is recorded, and sets no record.
constexpr std::int64_t kNewWithin = 10 * kSecond;
/// Records and the day that is over are looked at this often.
constexpr std::int64_t kSlowly = 30 * kSecond;
/// After the first two levels trading goes on after this many minutes of session, and the last ones
/// of the day have no pause but the third.
constexpr std::int64_t kPauseMinutes = 15;
constexpr std::int64_t kNoPauseMinutes = 35;
constexpr std::int64_t kSessionSeconds = 23'400;
/// The people whose own history is told: those who were last here.
constexpr std::int64_t kPeopleTold = 1000;

trading::Schedule schedule_of(const SeedMarket& market) {
  trading::Schedule schedule;
  schedule.kind = market.schedule_kind == "real" ? trading::ScheduleKind::real
                                                 : trading::ScheduleKind::compressed;
  schedule.closed_seconds = market.closed_seconds;
  schedule.pre_open_seconds = market.pre_open_seconds;
  schedule.continuous_seconds = market.continuous_seconds;
  schedule.closing_call_seconds = market.closing_call_seconds;
  schedule.closing_cutoff_seconds = market.closing_cutoff_seconds;
  for (const std::int64_t day : market.holidays) {
    if (schedule.holiday_count < schedule.holidays.size()) {
      schedule.holidays.at(schedule.holiday_count++) = static_cast<std::uint32_t>(day);
    }
  }
  return schedule;
}

/// Session minutes on the clock.
std::int64_t minutes_of(const trading::Schedule& schedule, std::int64_t minutes) {
  const std::int64_t session = schedule.continuous_seconds + schedule.closing_call_seconds;
  return minutes * 60 * kSecond * session / kSessionSeconds;
}

std::uint64_t any_id() {
  std::random_device device;
  return (((std::uint64_t{device()} << 32U) | device()) >> 1U) | 1U;
}

std::string percent(std::int64_t bp) {
  return std::format("{}.{:02}%", std::abs(bp) / 100, std::abs(bp) % 100);
}

}  // namespace

struct WorldTold::State {
  State(dds::Participant& joined, Store& kept) : participant(&joined), store(&kept) {}

  dds::Participant* participant;
  Store* store;
  dds::Reader<wire::Headline> asked;
  dds::Writer<wire::Headline> news;
  dds::Writer<wire::Company> companies;
  dds::Writer<wire::ClosedFirms> closed;
  dds::Writer<wire::RecordSet> records;
  dds::Writer<wire::DayReport> days;
  dds::Writer<wire::WholePause> pauses;
  dds::Writer<wire::Fortune> fortunes;
  dds::Writer<wire::ExchangeDays> exchange;
  dds::Writer<wire::MarginCall> calls;
  /// The markets' engines take the commands of a pause.
  std::map<std::uint16_t, dds::Writer<wire::OrderRequest>> orders;
  std::map<std::uint16_t, std::uint64_t> sent;
  std::uint64_t id = any_id();
  std::optional<trading::Schedule> schedule;

  std::int64_t second_due = 0;
  std::int64_t slow_due = 0;
  std::int64_t fortunes_due = 0;
  std::int64_t margin_due = 0;
  std::int64_t companies_due = 0;
  /// The trading day whose night has been done, as far as is known here.
  std::int64_t night_of = -1;
  bool listing_changed = false;
  std::map<std::string, wire::Company> told_companies;
  std::map<std::int64_t, Fortune> told_fortunes;
  std::int64_t reported_day = -1;
  std::vector<RecordRow> told;

  /// Trades by the second and by the minute, and the largest since they were last looked at.
  std::map<std::int64_t, std::int64_t> seconds;
  std::map<std::int64_t, std::int64_t> minutes;
  RecordRow largest{.record = Record::largest_trade};
  std::int64_t largest_account = 0;

  void let_out(wire::Headline headline, std::int64_t now) {
    headline.at(now);
    bool is_new = false;
    const auto kept =
        store->write_for_good([&](Database& database) -> std::expected<void, std::string> {
          const auto done = keep_headline(database, headline, now);
          if (!done) {
            return std::unexpected(done.error());
          }
          is_new = *done;
          return {};
        });
    if (!kept) {
      LOG_WARNING(log::logger(), "a headline was not kept: {}", kept.error());
      return;
    }
    if (is_new) {
      [[maybe_unused]] const bool written = news.write(headline);
    }
  }

  void command(wire::AdminAction action) {
    for (auto& [market_id, writer] : orders) {
      wire::AdminCommand admin;
      admin.action(action);
      wire::OrderRequest request;
      request.protocol_version(wire::PROTOCOL_VERSION);
      request.market_id(market_id);
      request.gateway_id(id);
      request.gateway_seq(++sent[market_id]);
      request.body().admin(admin);
      if (!writer.write(request)) {
        LOG_ERROR(log::logger(), "market {} was not told of the whole market's pause", market_id);
      }
    }
  }

  void say(const std::optional<Pause>& pause) {
    wire::WholePause body;
    if (pause) {
      body.level(static_cast<std::uint32_t>(pause->level));
      body.trading_day(pause->trading_day);
      body.at(pause->at);
      body.until(pause->until);
      body.fell_bp(static_cast<std::int32_t>(pause->fell_bp));
    }
    [[maybe_unused]] const bool written = pauses.write(body);
  }

  void announce(const std::string& title, const std::string& detail, std::int64_t now) {
    wire::Headline headline;
    headline.id(any_id());
    headline.kind(wire::HeadlineKind::EXCHANGE_NEWS);
    headline.title(title.c_str());
    headline.detail(detail.c_str());
    let_out(std::move(headline), now);
  }

  /// § Market rules, "The whole market".
  void mind_the_index(std::int64_t now) {
    if (!schedule) {
      return;
    }
    const trading::PhaseWindow window = trading::phase_at(*schedule, now);
    const auto going_on = store->read(pause_now);
    if (!going_on) {
      return;
    }
    if (const std::optional<Pause> paused = *going_on; paused) {
      const Pause& pause = *paused;
      const bool over = window.trading_day != pause.trading_day ||
                        window.phase == trading::Phase::closed ||
                        (pause.until != 0 && now >= pause.until);
      if (over && store->write_for_good(end_pause)) {
        command(wire::AdminAction::RESUME_MARKET);
        say(std::nullopt);
        if (window.trading_day == pause.trading_day && window.phase == trading::Phase::continuous) {
          announce("Trading goes on in the whole market", "Every company reopens with an auction.",
                   now);
        }
      }
      return;
    }
    if (window.phase != trading::Phase::continuous) {
      return;
    }
    const auto index = store->read(index_of);
    const auto reached =
        store->read([&](Database& database) { return level_of(database, window.trading_day); });
    if (!index || !reached || index->close == 0) {
      return;
    }
    const std::int64_t fell = -index->change_bp();
    std::int64_t level = *reached;
    while (level < kLevels && fell >= fall_of_level(level + 1)) {
      ++level;
    }
    if (level == *reached ||
        (level < kLevels && window.end - now < minutes_of(*schedule, kNoPauseMinutes))) {
      return;
    }
    const Pause pause{.trading_day = window.trading_day,
                      .level = level,
                      .at = now,
                      .until = level == kLevels ? 0 : now + minutes_of(*schedule, kPauseMinutes),
                      .fell_bp = fell};
    if (!store->write_for_good([&](Database& database) { return begin_pause(database, pause); })) {
      return;
    }
    command(wire::AdminAction::HALT_MARKET);
    say(pause);
    announce(
        "The whole market is paused",
        pause.until == 0
            ? std::format("The index is down {}. Trading is over for today.", percent(fell))
            : std::format("The index is down {}. Trading goes on in {} minutes.", percent(fell),
                          minutes_of(*schedule, kPauseMinutes) / (60 * kSecond)),
        now);
  }

  /// § Data service, "The night": once the market has been closed for a while, and what it did last
  /// is recorded.
  void mind_the_night(std::int64_t now) {
    if (!schedule) {
      return;
    }
    const trading::PhaseWindow window = trading::phase_at(*schedule, now);
    const std::int64_t settled =
        std::min<std::int64_t>(60 * kSecond, (window.end - window.begin) / 10);
    if (window.phase != trading::Phase::closed || window.trading_day == night_of ||
        now - window.begin < settled) {
      return;
    }
    // Yesterday's continuous trading, which ended before the closing call.
    const std::int64_t before = window.begin - (schedule->closing_call_seconds * kSecond) - kSecond;
    const trading::PhaseWindow yesterday = trading::phase_at(*schedule, before);
    Night night;
    const auto done =
        store->write_for_good([&](Database& database) -> std::expected<void, std::string> {
          if (yesterday.phase == trading::Phase::continuous) {
            if (auto kept =
                    keep_realism(database, yesterday.trading_day, yesterday.begin, yesterday.end);
                !kept) {
              return kept;
            }
          }
          auto settled_now = settle_the_night(database, window.trading_day, now);
          if (!settled_now) {
            return std::unexpected(settled_now.error());
          }
          night = std::move(*settled_now);
          return {};
        });
    if (!done) {
      LOG_ERROR(log::logger(), "the night before trading day {} was not settled: {}",
                window.trading_day, done.error());
      return;
    }
    night_of = window.trading_day;
    if (!night.done) {
      return;
    }
    LOG_INFO(log::logger(), "settled the night before trading day {}", window.trading_day);
    for (wire::Headline& headline : night.headlines) {
      let_out(std::move(headline), now);
    }
    listing_changed = night.listing_changed;
    companies_due = 0;
    say_closed();
  }

  void say_closed() {
    auto all = store->read([](Database& database) { return closed_firms(database); });
    if (all) {
      all->at(1);
      [[maybe_unused]] const bool written = closed.write(*all);
    }
  }

  /// Each company with its business and what there is of it to borrow, when that has changed.
  void mind_the_companies(std::int64_t now) {
    const std::int64_t day = schedule ? trading::phase_at(*schedule, now).trading_day : 0;
    const auto all = store->read([day](Database& database) { return companies_of(database, day); });
    if (!all) {
      return;
    }
    if (schedule && std::ranges::any_of(*all, [](const wire::Company& company) {
          return !company.fund() && company.sales() == 0;
        })) {
      // Told the next time.
      if (const auto done = store->write_for_good(
              [day, now](Database& database) { return begin_businesses(database, day, now); });
          !done) {
        LOG_WARNING(log::logger(), "the companies have no business yet: {}", done.error());
      }
    }
    for (const wire::Company& company : *all) {
      wire::Company& before = told_companies[company.symbol().c_str()];
      if (before != company) {
        before = company;
        [[maybe_unused]] const bool written = companies.write(company);
      }
    }
  }

  void mind_records(std::int64_t now) {
    std::vector<RecordRow> rows;
    const auto busiest = [&](std::map<std::int64_t, std::int64_t>& counted, std::int64_t current,
                             std::int64_t unit, Record record) {
      RecordRow row{.record = record};
      std::erase_if(counted, [&](const auto& each) {
        if (each.first >= current) {
          return false;  // it is not over
        }
        if (each.second > row.value) {
          row.value = each.second;
          row.at = each.first * unit;
        }
        return true;
      });
      if (row.value > 0) {
        rows.push_back(std::move(row));
      }
    };
    busiest(seconds, (now / kSecond) - 5, kSecond, Record::busiest_second);
    busiest(minutes, (now - (5 * kSecond)) / (60 * kSecond), 60 * kSecond, Record::busiest_minute);
    if (largest.value > 0) {
      rows.push_back(std::exchange(largest, {.record = Record::largest_trade}));
    }
    store->write([rows = std::move(rows), account = largest_account,
                  now](Database& database) -> std::expected<void, std::string> {
      std::vector<RecordRow> all = rows;
      const auto index = index_of(database);
      if (!index) {
        return std::unexpected(index.error());
      }
      all.push_back({.record = Record::highest_index, .value = index->value, .at = now});
      auto who = database.prepare(
          "SELECT CASE kind WHEN 'bot' THEN display_name ELSE '' END FROM accounts"
          " WHERE account_id = ?");
      auto moved = database.prepare(
          "SELECT p.symbol, (p.last - p.previous_close) * 10000 / p.previous_close AS change"
          " FROM last_prices p JOIN companies c ON c.symbol = p.symbol WHERE c.fund = 0"
          " AND p.last > 0 AND p.previous_close > 0 ORDER BY change");
      if (!who || !moved) {
        return std::unexpected(!who ? who.error() : moved.error());
      }
      for (RecordRow& row : all) {
        if (row.record == Record::largest_trade) {
          if (const auto found = who->bind(1, account).step(); found && *found) {
            row.trader = who->text(0);
          }
        }
      }
      RecordRow fall{.record = Record::biggest_fall, .at = now};
      RecordRow rise{.record = Record::biggest_rise, .at = now};
      while (true) {
        const auto more = moved->step();
        if (!more) {
          return std::unexpected(more.error());
        }
        if (!*more) {
          break;
        }
        const std::int64_t change = moved->integer(1);
        if (change < fall.value) {
          fall.value = change;
          fall.symbol = moved->text(0);
        }
        if (change > rise.value) {
          rise.value = change;
          rise.symbol = moved->text(0);
        }
      }
      if (fall.value < 0) {
        all.push_back(fall);
      }
      if (rise.value > 0) {
        all.push_back(rise);
      }
      for (const RecordRow& row : all) {
        if (const auto done = beat(database, row); !done) {
          return std::unexpected(done.error());
        }
      }
      return {};
    });
    const auto known = store->read([](Database& database) { return dse::data::records(database); });
    if (!known || *known == told) {
      return;
    }
    for (const RecordRow& row : *known) {
      if (std::ranges::find(told, row) != told.end()) {
        continue;
      }
      wire::RecordSet set;
      set.record(static_cast<std::uint32_t>(row.record));
      set.value(row.value);
      set.at(row.at);
      set.before(row.before);
      set.trader(row.trader.c_str());
      set.symbol(row.symbol);
      [[maybe_unused]] const bool written = records.write(set);
    }
    told = *known;
  }

  /// Who owes too much, for a gateway to see to.
  void mind_the_margin(std::int64_t now) {
    const auto all = store->read([now](Database& database) { return margin_calls(database, now); });
    if (!all) {
      return;
    }
    for (const MarginCall& call : *all) {
      wire::MarginCall message;
      message.account_id(static_cast<std::uint64_t>(call.account_id));
      message.gateway_id(static_cast<std::uint64_t>(call.gateway_id));
      message.equity(call.equity);
      message.needed(call.needed);
      [[maybe_unused]] const bool written = calls.write(message);
    }
  }

  /// What everybody has made, over time: kept when a day begins, told when it has changed.
  void mind_the_fortunes(std::int64_t now) {
    store->write([now](Database& database) { return keep_fortunes(database, now); });
    const auto all = store->read(
        [now](Database& database) { return data::fortunes(database, now, kPeopleTold); });
    const auto kept =
        store->read([](Database& database) { return exchange_days(database, kMostPoints); });
    if (!all || !kept) {
      LOG_WARNING(log::logger(), "what everybody has made could not be read: {}",
                  !all ? all.error() : kept.error());
      return;
    }
    std::map<std::int64_t, Fortune> telling;
    for (const Fortune& fortune : *all) {
      const auto before = told_fortunes.find(fortune.account_id);
      if (before == told_fortunes.end() || before->second != fortune) {
        wire::Fortune message;
        message.account_id(static_cast<std::uint64_t>(fortune.account_id));
        message.trader(fortune.kind == "bot" ? fortune.name.c_str() : "");
        message.at(now);
        message.equity(fortune.equity);
        message.made(fortune.made);
        message.times_broke(static_cast<std::uint32_t>(fortune.times_broke));
        for (const MadeBy& point : fortune.days) {
          wire::FortunePoint told_point;
          told_point.at(point.at);
          told_point.made(point.made);
          message.days().push_back(told_point);
        }
        [[maybe_unused]] const bool written = fortunes.write(message);
      }
      telling.emplace(fortune.account_id, fortune);
    }
    told_fortunes = std::move(telling);
    wire::ExchangeDays days_told;
    days_told.at(now);
    for (const ExchangeDay& day : *kept) {
      wire::ExchangeDay one;
      one.at(day.at);
      one.trades(static_cast<std::uint64_t>(day.trades));
      one.with_people(static_cast<std::uint64_t>(day.with_people));
      one.notional(day.notional);
      one.index_value(day.index);
      days_told.days().push_back(one);
    }
    [[maybe_unused]] const bool written = exchange.write(days_told);
  }

  void mind_the_day(std::int64_t now) {
    // The night works out how much the day was like a real one: the report waits for it.
    if (schedule) {
      const trading::PhaseWindow window = trading::phase_at(*schedule, now);
      if (window.phase == trading::Phase::closed && window.trading_day != night_of) {
        return;
      }
    }
    const auto report =
        store->read([now](Database& database) { return last_day_report(database, now); });
    const std::optional<wire::DayReport> over = report.value_or(std::nullopt);
    if (!over) {
      return;
    }
    const wire::DayReport& day = *over;
    if (day.trading_day() == reported_day) {
      return;
    }
    reported_day = day.trading_day();
    [[maybe_unused]] const bool written = days.write(day);
    // What the best and the worst of the day made, for the records.
    std::vector<RecordRow> rows;
    for (const auto* traders : {&day.best(), &day.small_best(), &day.worst(), &day.small_worst()}) {
      if (!traders->empty()) {
        const wire::DayTrader& first = traders->front();
        rows.push_back({.record = first.made() > 0 ? Record::best_day : Record::worst_day,
                        .value = first.made(),
                        .at = now,
                        .trader = first.name().c_str()});
      }
    }
    store->write([rows = std::move(rows)](Database& database) -> std::expected<void, std::string> {
      for (const RecordRow& row : rows) {
        if (const auto done = beat(database, row); !done) {
          return std::unexpected(done.error());
        }
      }
      return {};
    });
  }
};

WorldTold::WorldTold(std::unique_ptr<State> state) : state_(std::move(state)) {}

WorldTold::~WorldTold() {
  State& state = *state_;
  state.participant->close(state.asked);
  state.participant->close(state.news);
  state.participant->close(state.companies);
  state.participant->close(state.closed);
  state.participant->close(state.records);
  state.participant->close(state.days);
  state.participant->close(state.pauses);
  state.participant->close(state.fortunes);
  state.participant->close(state.exchange);
  state.participant->close(state.calls);
  for (auto& [market_id, writer] : state.orders) {
    state.participant->close(writer);
  }
}

std::expected<std::unique_ptr<WorldTold>, std::string> WorldTold::create(
    dds::Participant& participant, Store& store, const Seed& reference) {
  auto state = std::make_unique<State>(participant, store);
  auto asked = participant.reader(dds::kNewsAsked);
  auto news = participant.writer(dds::kNews);
  auto companies = participant.writer(dds::kCompanies);
  auto closed = participant.writer(dds::kClosedFirms);
  auto records = participant.writer(dds::kRecords);
  auto days = participant.writer(dds::kDays);
  auto pauses = participant.writer(dds::kWholePause);
  auto fortunes = participant.writer(dds::kFortunes);
  auto exchange = participant.writer(dds::kExchangeDays);
  auto calls = participant.writer(dds::kMarginCalls);
  for (const std::string* error :
       {asked ? nullptr : &asked.error(), news ? nullptr : &news.error(),
        companies ? nullptr : &companies.error(), closed ? nullptr : &closed.error(),
        records ? nullptr : &records.error(), days ? nullptr : &days.error(),
        pauses ? nullptr : &pauses.error(), fortunes ? nullptr : &fortunes.error(),
        exchange ? nullptr : &exchange.error(), calls ? nullptr : &calls.error()}) {
    if (error != nullptr) {
      return std::unexpected(*error);
    }
  }
  state->asked = std::move(*asked);
  state->news = *news;
  state->companies = *companies;
  state->closed = *closed;
  state->records = *records;
  state->days = *days;
  state->pauses = *pauses;
  state->fortunes = *fortunes;
  state->exchange = *exchange;
  state->calls = *calls;
  for (const SeedMarket& market : reference.markets) {
    auto writer = participant.writer(dds::kOrders, dds::market_partition(market.market_id));
    if (!writer) {
      return std::unexpected(std::move(writer.error()));
    }
    state->orders.emplace(market.market_id, *writer);
  }
  if (!reference.markets.empty()) {
    state->schedule = schedule_of(reference.markets.front());
  }
  state->mind_the_companies(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count());
  state->say_closed();
  const auto last =
      store.read([](Database& database) { return headlines(database, kHeadlinesTold); });
  if (!last) {
    return std::unexpected(last.error());
  }
  for (const wire::Headline& headline : *last) {
    [[maybe_unused]] const bool written = state->news.write(headline);
  }
  const auto pause = store.read(pause_now);
  if (!pause) {
    return std::unexpected(pause.error());
  }
  state->say(*pause);
  return std::unique_ptr<WorldTold>(new WorldTold(std::move(state)));
}

void WorldTold::heard(const wire::ExecutionReport& report, std::int64_t now) {
  // One side of each trade, which stands for it: the one that took. A cross has none.
  if (report.exec_type() != wire::ExecType::TRADE || now - report.timestamp() > kNewWithin) {
    return;
  }
  const bool cross = report.trade_condition() != wire::TradeCondition::REGULAR;
  if (cross ? report.side() != wire::Side::BUY : !report.aggressor()) {
    return;
  }
  State& state = *state_;
  ++state.seconds[report.timestamp() / kSecond];
  ++state.minutes[report.timestamp() / (60 * kSecond)];
  const std::int64_t notional = report.last_price() * report.last_quantity();
  if (!cross && notional > state.largest.value) {
    state.largest = {.record = Record::largest_trade,
                     .value = notional,
                     .at = report.timestamp(),
                     .symbol = report.symbol().c_str()};
    state.largest_account = static_cast<std::int64_t>(report.account_id());
  }
}

void WorldTold::turn(std::int64_t now) {
  State& state = *state_;
  std::vector<wire::Headline> asked;
  state.asked.take([&](const wire::Headline& headline) {
    if (headline.id() != 0) {
      asked.push_back(headline);
    }
  });
  for (wire::Headline& headline : asked) {
    state.let_out(std::move(headline), now);
  }
  if (now < state.second_due) {
    return;
  }
  state.second_due = now + kSecond;
  state.mind_the_index(now);
  if (now >= state.slow_due) {
    state.slow_due = now + kSlowly;
    state.mind_records(now);
    state.mind_the_day(now);
  }
  state.mind_the_night(now);
  if (now >= state.companies_due) {
    state.companies_due = now + kCompaniesEvery;
    state.mind_the_companies(now);
  }
  if (now >= state.margin_due) {
    state.margin_due = now + kMarginEvery;
    state.mind_the_margin(now);
  }
  if (now >= state.fortunes_due) {
    state.fortunes_due = now + kFortunesEvery;
    state.mind_the_fortunes(now);
  }
}

bool WorldTold::listing_changed() { return std::exchange(state_->listing_changed, false); }

}  // namespace dse::data

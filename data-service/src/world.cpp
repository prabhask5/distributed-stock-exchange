#include "dse/data/world.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <string_view>
#include <utility>

#include "dse/data/firms.hpp"
#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

/// Calls `row` with each row of the statement.
template <class Row>
std::expected<void, std::string> each(Statement& statement, Row row) {
  while (true) {
    const auto more = statement.step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return {};
    }
    row(statement);
  }
}

std::string effects_text(const wire::Headline& headline) {
  std::string text;
  for (const wire::HeadlineEffect& effect : headline.effects()) {
    text +=
        std::format("{}{}:{}", text.empty() ? "" : " ", effect.symbol().c_str(), effect.shift_bp());
  }
  return text;
}

void read_effects(std::string_view text, wire::Headline& headline) {
  while (!text.empty()) {
    const std::string_view one = text.substr(0, text.find(' '));
    text.remove_prefix(std::min(text.size(), one.size() + 1));
    const std::size_t colon = one.find(':');
    if (colon == std::string_view::npos || headline.effects().size() == wire::HEADLINE_EFFECTS) {
      continue;
    }
    std::int32_t shift = 0;
    const std::string_view number = one.substr(colon + 1);
    std::from_chars(number.data(), number.data() + number.size(), shift);
    wire::HeadlineEffect effect;
    effect.symbol(std::string{one.substr(0, colon)});
    effect.shift_bp(shift);
    headline.effects().push_back(effect);
  }
}

}  // namespace

std::expected<bool, std::string> keep_headline(Database& database, const wire::Headline& headline,
                                               std::int64_t now) {
  auto keep = database.prepare(
      "INSERT INTO headlines (id, at, kind, title, detail, effects, mood_bp, trader, forced,"
      " takeover, by_owner) VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11)"
      " ON CONFLICT DO NOTHING");
  auto forget = database.prepare("DELETE FROM headlines WHERE at < ?");
  if (!keep || !forget) {
    return Error(!keep ? std::move(keep.error()) : std::move(forget.error()));
  }
  const std::string effects = effects_text(headline);
  auto kept = keep->bind(1, static_cast<std::int64_t>(headline.id()))
                  .bind(2, now)
                  .bind(3, static_cast<std::int64_t>(headline.kind()))
                  .bind(4, std::string_view{headline.title().c_str()})
                  .bind(5, std::string_view{headline.detail().c_str()})
                  .bind(6, effects)
                  .bind(7, std::int64_t{headline.mood_bp()})
                  .bind(8, std::string_view{headline.trader().c_str()})
                  .bind(9, std::int64_t{headline.forced() ? 1 : 0})
                  .bind(10, std::int64_t{headline.takeover() ? 1 : 0})
                  .bind(11, std::int64_t{headline.by_owner() ? 1 : 0})
                  .run();
  if (!kept) {
    return Error(std::move(kept.error()));
  }
  const bool is_new = database.changes() != 0;
  if (auto gone = forget->bind(1, now - kHeadlinesKept).run(); !gone) {
    return Error(std::move(gone.error()));
  }
  return is_new;
}

std::expected<std::vector<wire::Headline>, std::string> headlines(Database& database,
                                                                  std::int64_t most) {
  auto newest = database.prepare(
      "SELECT id, at, kind, title, detail, effects, mood_bp, trader, forced, takeover, by_owner"
      " FROM headlines ORDER BY at DESC, id DESC LIMIT ?");
  if (!newest) {
    return Error(std::move(newest.error()));
  }
  newest->bind(1, most);
  std::vector<wire::Headline> found;
  auto read = each(*newest, [&](const Statement& row) {
    wire::Headline headline;
    headline.id(static_cast<std::uint64_t>(row.integer(0)));
    headline.at(row.integer(1));
    headline.kind(static_cast<wire::HeadlineKind>(static_cast<std::uint32_t>(row.integer(2))));
    headline.title(row.text(3).c_str());
    headline.detail(row.text(4).c_str());
    read_effects(row.text(5), headline);
    headline.mood_bp(static_cast<std::int32_t>(row.integer(6)));
    headline.trader(row.text(7).c_str());
    headline.forced(row.integer(8) != 0);
    headline.takeover(row.integer(9) != 0);
    headline.by_owner(row.integer(10) != 0);
    found.push_back(std::move(headline));
  });
  if (!read) {
    return Error(std::move(read.error()));
  }
  std::ranges::reverse(found);
  return found;
}

std::int64_t fall_of_level(std::int64_t level) noexcept {
  return level <= 1 ? 700 : level == 2 ? 1'300 : 2'000;
}

std::expected<std::optional<Pause>, std::string> pause_now(Database& database) {
  auto found = database.prepare(
      "SELECT trading_day, level, at, until, fell_bp FROM whole_pauses WHERE resumed = 0"
      " ORDER BY at DESC LIMIT 1");
  if (!found) {
    return Error(std::move(found.error()));
  }
  const auto row = found->step();
  if (!row) {
    return Error(row.error());
  }
  if (!*row) {
    return std::nullopt;
  }
  return Pause{.trading_day = found->integer(0),
               .level = found->integer(1),
               .at = found->integer(2),
               .until = found->integer(3),
               .fell_bp = found->integer(4)};
}

std::expected<std::int64_t, std::string> level_of(Database& database, std::int64_t trading_day) {
  auto level =
      database.prepare("SELECT COALESCE(MAX(level), 0) FROM whole_pauses WHERE trading_day = ?");
  if (!level) {
    return Error(std::move(level.error()));
  }
  if (const auto row = level->bind(1, trading_day).step(); !row) {
    return Error(row.error());
  }
  return level->integer(0);
}

std::expected<void, std::string> begin_pause(Database& database, const Pause& pause) {
  auto begin = database.prepare(
      "INSERT INTO whole_pauses (trading_day, level, at, until, fell_bp) VALUES (?, ?, ?, ?, ?)"
      " ON CONFLICT DO NOTHING");
  if (!begin) {
    return Error(std::move(begin.error()));
  }
  return begin->bind(1, pause.trading_day)
      .bind(2, pause.level)
      .bind(3, pause.at)
      .bind(4, pause.until)
      .bind(5, pause.fell_bp)
      .run();
}

std::expected<void, std::string> end_pause(Database& database) {
  auto end = database.prepare("UPDATE whole_pauses SET resumed = 1 WHERE resumed = 0");
  if (!end) {
    return Error(std::move(end.error()));
  }
  return end->run();
}

std::expected<std::vector<RecordRow>, std::string> records(Database& database) {
  auto all = database.prepare(
      "SELECT record, value, at, before, trader, symbol FROM records ORDER BY record");
  if (!all) {
    return Error(std::move(all.error()));
  }
  std::vector<RecordRow> found;
  return each(*all,
              [&](const Statement& row) {
                found.push_back({.record = static_cast<Record>(row.integer(0)),
                                 .value = row.integer(1),
                                 .at = row.integer(2),
                                 .before = row.integer(3),
                                 .trader = row.text(4),
                                 .symbol = row.text(5)});
              })
      .transform([&] { return std::move(found); });
}

std::expected<bool, std::string> beat(Database& database, const RecordRow& row) {
  // The worst are the lowest: every other is the highest.
  auto set = database.prepare(
      "INSERT INTO records (record, value, at, trader, symbol) VALUES (?1, ?2, ?3, ?4, ?5)"
      " ON CONFLICT (record) DO UPDATE SET before = value, value = ?2, at = ?3, trader = ?4,"
      " symbol = ?5 WHERE CASE WHEN ?6 THEN ?2 < value ELSE ?2 > value END");
  if (!set) {
    return Error(std::move(set.error()));
  }
  const bool lowest = row.record == Record::worst_day || row.record == Record::biggest_fall;
  auto done = set->bind(1, static_cast<std::int64_t>(row.record))
                  .bind(2, row.value)
                  .bind(3, row.at)
                  .bind(4, row.trader)
                  .bind(5, row.symbol)
                  .bind(6, std::int64_t{lowest ? 1 : 0})
                  .run();
  if (!done) {
    return Error(std::move(done.error()));
  }
  return database.changes() != 0;
}

std::expected<std::optional<wire::DayReport>, std::string> last_day_report(Database& database,
                                                                           std::int64_t now) {
  auto first = database.prepare("SELECT COALESCE(MIN(market_id), 0) FROM markets");
  if (!first) {
    return Error(std::move(first.error()));
  }
  if (const auto row = first->step(); !row) {
    return Error(row.error());
  }
  const auto today = trading_day_of(database, first->integer(0), now);
  if (!today) {
    return Error(today.error());
  }
  const std::optional<TradingDay> found_day = *today;
  if (!found_day) {
    return std::nullopt;
  }
  const std::int64_t now_day = found_day->day;
  auto market = database.prepare(
      "SELECT day, trades FROM firm_market WHERE day < ? ORDER BY day DESC LIMIT 1");
  if (!market) {
    return Error(std::move(market.error()));
  }
  const auto counted = market->bind(1, now_day).step();
  if (!counted) {
    return Error(counted.error());
  }
  if (!*counted) {
    return std::nullopt;
  }
  const std::int64_t day = market->integer(0);
  wire::DayReport report;
  report.trading_day(day);
  report.at(now);
  report.trades(static_cast<std::uint64_t>(market->integer(1)));

  // What each made, at the close: the previous close of now.
  auto made = database.prepare(
      "SELECT a.display_name, SUM(s.cash + s.quantity * COALESCE(p.previous_close,"
      " i.reference_price)) AS made, SUM(s.trades), a.display_name LIKE 'small-%' FROM firm_shares "
      "s"
      " JOIN accounts a ON a.account_id = s.account_id JOIN instruments i ON i.symbol = s.symbol"
      " LEFT JOIN last_prices p ON p.symbol = s.symbol WHERE s.day = ?"
      " GROUP BY s.account_id ORDER BY made DESC, a.display_name");
  auto moved = database.prepare(
      "SELECT d.symbol, d.close, CAST((d.close - d.open) * 10000 / d.open AS INTEGER) AS change,"
      " d.notional FROM day_stats d WHERE d.trading_day = ? AND d.open > 0"
      " AND d.symbol NOT IN (SELECT symbol FROM companies WHERE fund = 1)"
      " ORDER BY change DESC, d.symbol");
  auto largest = database.prepare(
      "SELECT a.display_name, l.symbol, l.side, l.quantity, l.notional FROM firm_largest l"
      " JOIN accounts a ON a.account_id = l.account_id WHERE l.day = ?"
      " ORDER BY l.notional DESC, l.order_id LIMIT 1");
  // The headline of the day: the one that was to move the most, over everything it was about.
  auto told = database.prepare(
      "SELECT id, title, effects FROM headlines WHERE at >= (SELECT MIN(start_time) FROM day_stats"
      " WHERE trading_day = ?1) AND at < ?2 AND kind != 6 ORDER BY at");
  for (auto* statement : {&made, &moved, &largest, &told}) {
    if (!*statement) {
      return Error(std::move(statement->error()));
    }
  }
  std::array<std::vector<wire::DayTrader>, 2> by_result;
  auto read = each(made->bind(1, day), [&](const Statement& row) {
    wire::DayTrader trader;
    trader.name(row.text(0).c_str());
    trader.made(row.integer(1));
    trader.trades(static_cast<std::uint64_t>(row.integer(2)));
    by_result.at(row.integer(3) != 0 ? 1 : 0).push_back(trader);
  });
  const auto rows = std::size_t{wire::DAY_ROWS};
  const auto ends = [&](const std::vector<wire::DayTrader>& all, auto& best, auto& worst) {
    for (std::size_t i = 0; i < std::min(rows, all.size()); ++i) {
      if (all[i].made() > 0) {
        best.push_back(all[i]);
      }
      if (all[all.size() - 1 - i].made() < 0) {
        worst.push_back(all[all.size() - 1 - i]);
      }
    }
  };
  ends(by_result.at(0), report.best(), report.worst());
  ends(by_result.at(1), report.small_best(), report.small_worst());
  std::vector<wire::DayMove> moves;
  std::int64_t notional = 0;
  if (read) {
    read = each(moved->bind(1, day), [&](const Statement& row) {
      wire::DayMove move;
      move.symbol(row.text(0));
      move.close(row.integer(1));
      move.change_bp(static_cast<std::int32_t>(row.integer(2)));
      notional += row.integer(3);
      moves.push_back(move);
    });
  }
  report.notional(notional);
  for (std::size_t i = 0; i < std::min(rows, moves.size()); ++i) {
    if (moves[i].change_bp() > 0) {
      report.up().push_back(moves[i]);
    }
    if (moves[moves.size() - 1 - i].change_bp() < 0) {
      report.down().push_back(moves[moves.size() - 1 - i]);
    }
  }
  if (read) {
    read = each(largest->bind(1, day), [&](const Statement& row) {
      report.largest_trader(row.text(0).c_str());
      report.largest_symbol(row.text(1));
      report.largest_side(static_cast<wire::Side>(static_cast<std::uint32_t>(row.integer(2))));
      report.largest_quantity(row.integer(3));
      report.largest_notional(row.integer(4));
    });
  }
  std::int64_t most = 0;
  if (read) {
    read = each(told->bind(1, day).bind(2, now), [&](const Statement& row) {
      wire::Headline headline;
      read_effects(row.text(2), headline);
      std::int64_t all = 0;
      for (const wire::HeadlineEffect& effect : headline.effects()) {
        all += std::abs(std::int64_t{effect.shift_bp()});
      }
      if (all > most) {
        most = all;
        report.headline(static_cast<std::uint64_t>(row.integer(0)));
        report.headline_title(row.text(1).c_str());
      }
    });
  }
  if (!read) {
    return Error(std::move(read.error()));
  }
  auto realism = database.prepare(
      "SELECT id, value, low, high FROM realism WHERE trading_day = ? ORDER BY place");
  if (!realism) {
    return Error(std::move(realism.error()));
  }
  realism->bind(1, day);
  while (true) {
    const auto more = realism->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      break;
    }
    wire::RealismFigure figure;
    figure.id(realism->text(0).c_str());
    figure.value(realism->integer(1));
    figure.low(realism->integer(2));
    figure.high(realism->integer(3));
    report.realism().push_back(figure);
  }
  return report;
}

}  // namespace dse::data

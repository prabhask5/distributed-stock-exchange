#include "dse/data/night.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <numbers>
#include <string_view>
#include <utility>
#include <variant>

#include "dse/data/accounts.hpp"
#include "dse/data/invented.hpp"
#include "dse/data/realism.hpp"
#include "dse/wire/account.hpp"
#include "dse/world/firms.hpp"
#include "dse/world/weather.hpp"

namespace dse::data {
namespace {

using Error = std::unexpected<std::string>;
using Done = std::expected<void, std::string>;
using Value = std::variant<std::int64_t, std::string>;

constexpr std::int64_t kDollar = 10'000;
/// Trading days in a year, and in a company's quarter.
constexpr std::int64_t kYear = 252;
constexpr std::int64_t kQuarter = 4;

/// Runs a statement with its parameters, and calls `row` with each row that it has.
template <class Row>
Done ask(Database& database, std::string_view sql, const std::vector<Value>& values, Row row) {
  auto statement = database.prepare(sql);
  if (!statement) {
    return Error(std::move(statement.error()));
  }
  int parameter = 0;
  for (const Value& value : values) {
    ++parameter;
    std::visit([&](const auto& one) { statement->bind(parameter, one); }, value);
  }
  while (true) {
    const auto more = statement->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return {};
    }
    row(*statement);
  }
}
Done run(Database& database, std::string_view sql, const std::vector<Value>& values = {}) {
  return ask(database, sql, values, [](Statement& /*row*/) {});
}
std::expected<std::int64_t, std::string> number(Database& database, std::string_view sql,
                                                const std::vector<Value>& values = {}) {
  std::int64_t found = 0;
  if (auto asked = ask(database, sql, values, [&](Statement& row) { found = row.integer(0); });
      !asked) {
    return Error(std::move(asked.error()));
  }
  return found;
}

/// A night's own chances: the same night again has the same.
class Chances {
 public:
  explicit Chances(std::uint64_t seed) : state_(seed) {}
  std::uint64_t next() {
    state_ += 0x9E3779B97F4A7C15ULL;
    std::uint64_t value = state_;
    value = (value ^ (value >> 30U)) * 0xBF58476D1CE4E5B9ULL;
    value = (value ^ (value >> 27U)) * 0x94D049BB133111EBULL;
    return value ^ (value >> 31U);
  }
  double uniform() { return static_cast<double>(next() >> 11U) * 0x1.0p-53; }
  double between(double low, double high) { return low + ((high - low) * uniform()); }
  bool of(double p) { return uniform() < p; }
  double normal() {
    return std::sqrt(-2 * std::log(std::max(uniform(), 1e-12))) *
           std::cos(2 * std::numbers::pi * uniform());
  }
  /// An id that both a double and JavaScript hold.
  std::uint64_t id() { return (next() >> 11U) | 1U; }

 private:
  std::uint64_t state_;
};

constexpr std::string_view kPrices =
    "SELECT i.symbol, CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
    " ELSE COALESCE(NULLIF(p.previous_close, 0), i.reference_price) END AS price"
    " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol";

struct Row {
  std::string symbol;
  std::string name;
  std::string sector;
  std::int64_t market_id = 0;
  std::int64_t volatility = 0;
  std::int64_t price = 0;
  std::int64_t shares = 0;
  std::int64_t base = 0;
  std::int64_t sales = 0;
  std::int64_t margin_bp = 0;
  std::int64_t growth_bp = 0;
  std::int64_t earned = 0;
  std::int64_t expected = 0;
  std::int64_t results_day = 0;
  std::int64_t results_at_bp = 0;
  std::int64_t will_say = 0;
  std::int64_t will_expect = 0;
  std::int64_t losses = 0;
  std::int64_t weak_days = 0;
  std::int64_t dividend = 0;
  std::int64_t dividend_day = 0;
  std::int64_t split_into = 0;
  std::int64_t split_from = 0;
  std::int64_t split_day = 0;
  std::int64_t last_day = 0;
  std::int64_t status = 0;
};

/// The kinds of firm behind the simulator's large accounts.
struct FirmKind {
  std::string_view bot;
  /// What it has to work with, in millions of dollars.
  std::int64_t millions = 0;
  std::string_view second_word;
  /// It trades for others: what that costs is theirs, and they bring more.
  bool customers = false;
};
constexpr std::array<FirmKind, 24> kKinds{{
    {.bot = "maker-1", .millions = 900, .second_word = "Markets"},
    {.bot = "maker-2", .millions = 700, .second_word = "Securities"},
    {.bot = "maker-3", .millions = 500, .second_word = "Trading"},
    {.bot = "noise", .millions = 400, .second_word = "Trust", .customers = true},
    {.bot = "taker", .millions = 600, .second_word = "Brokerage", .customers = true},
    {.bot = "momentum", .millions = 160, .second_word = "Trend"},
    {.bot = "contrarian", .millions = 140, .second_word = "Contrary"},
    {.bot = "auctions", .millions = 120, .second_word = "Brothers", .customers = true},
    {.bot = "steady", .millions = 2'500, .second_word = "Pensions", .customers = true},
    {.bot = "pairs", .millions = 150, .second_word = "Research"},
    {.bot = "fund-speed", .millions = 800, .second_word = "Signal"},
    {.bot = "fund-news", .millions = 1'200, .second_word = "Partners"},
    {.bot = "fund-index", .millions = 1'500, .second_word = "Index", .customers = true},
    {.bot = "fund-short", .millions = 500, .second_word = "Shorts"},
    {.bot = "fund-activist", .millions = 1'600, .second_word = "Activists"},
    {.bot = "fund-macro", .millions = 3'000, .second_word = "Macro"},
    {.bot = "fund-value", .millions = 2'200, .second_word = "Value"},
    {.bot = "fund-growth", .millions = 1'900, .second_word = "Growth"},
    {.bot = "fund-blocks", .millions = 6'000, .second_word = "Bank", .customers = true},
    {.bot = "fund-cautious", .millions = 4'000, .second_word = "Insurance", .customers = true},
    {.bot = "fund-takeovers", .millions = 1'800, .second_word = "Arbitrage"},
    {.bot = "fund-leveraged", .millions = 60, .second_word = "Capital"},
    {.bot = "fund-machine", .millions = 1'100, .second_word = "Quant"},
    {.bot = "fund-giant", .millions = 20'000, .second_word = "State Fund"},
}};

class Settling {
 public:
  Settling(Database& database, std::int64_t day, std::int64_t now)
      : database_(&database),
        day_(day),
        now_(now),
        chances_(static_cast<std::uint64_t>(day) * 0x2545F4914F6CDD1DULL) {}

  std::expected<Night, std::string> all() {
    const auto been =
        number(*database_, "SELECT COUNT(*) FROM nights WHERE trading_day >= ?", {day_});
    if (!been) {
      return Error(been.error());
    }
    if (*been != 0) {
      return Night{};
    }
    const std::array steps{&Settling::read_companies, &Settling::fees,   &Settling::interest,
                           &Settling::dividends,      &Settling::splits, &Settling::leaving,
                           &Settling::arriving,       &Settling::businesses,
                           &Settling::who_fails,      &Settling::write_companies,
                           &Settling::firms,          &Settling::tell_everybody};
    for (const auto step : steps) {
      if (auto done = (this->*step)(); !done) {
        return Error(std::move(done.error()));
      }
    }
    if (auto kept = run(*database_, "INSERT INTO nights (trading_day, at) VALUES (?, ?)",
                        {day_, now_});
        !kept) {
      return Error(std::move(kept.error()));
    }
    night_.done = true;
    return std::move(night_);
  }

  /// The companies that have none yet get a business: an exchange of before there were any has one
  /// from its first moment, and not from its first night.
  Done only_businesses() {
    if (auto done = read_companies(); !done) {
      return done;
    }
    for (Row& one : companies_) {
      if (one.sales == 0) {
        begin_business(one);
      }
    }
    return write_companies();
  }

 private:
  // --- cash and shares ------------------------------------------------------------------------

  /// Gives (or takes) cash and shares, with the reason, and remembers whom to tell.
  Done adjust(std::int64_t account_id, std::string_view reason, std::int64_t cash,
              const std::string& symbol = {}, std::int64_t quantity = 0) {
    if (cash == 0 && quantity == 0) {
      return {};
    }
    auto done = quantity == 0
                    ? run(*database_,
                          "INSERT INTO adjustments (account_id, time, reason, cash)"
                          " VALUES (?, ?, ?, ?)",
                          {account_id, now_, std::string(reason), cash})
                    : run(*database_,
                          "INSERT INTO adjustments (account_id, time, reason, cash, symbol,"
                          " quantity) VALUES (?, ?, ?, ?, ?, ?)",
                          {account_id, now_, std::string(reason), cash, symbol, quantity});
    if (done && cash != 0) {
      done = run(*database_,
                 "INSERT INTO balances (account_id, cash) VALUES (?1, ?2)"
                 " ON CONFLICT (account_id) DO UPDATE SET cash = cash + ?2",
                 {account_id, cash});
    }
    touched_[account_id] = true;
    return done;
  }

  // --- the companies --------------------------------------------------------------------------

  Done read_companies() {
    return ask(*database_,
               std::format("WITH prices AS ({}) SELECT i.symbol, i.display_name, i.sector,"
                           " i.market_id, i.volatility, pr.price, c.shares, c.base, c.sales,"
                           " c.margin_bp, c.growth_bp, c.earned, c.expected, c.results_day,"
                           " c.results_at_bp, c.will_say, c.will_expect, c.losses, c.weak_days,"
                           " c.dividend, c.dividend_day, c.split_into, c.split_from, c.split_day,"
                           " c.last_day, c.status"
                           " FROM instruments i JOIN companies c ON c.symbol = i.symbol"
                           " JOIN prices pr ON pr.symbol = i.symbol"
                           " WHERE c.fund = 0 AND c.status != 2 ORDER BY i.symbol",
                           kPrices),
               {}, [&](Statement& row) {
                 Row one{.symbol = row.text(0), .name = row.text(1), .sector = row.text(2)};
                 int at = 3;
                 for (std::int64_t* const field :
                      {&one.market_id,   &one.volatility, &one.price,        &one.shares,
                       &one.base,        &one.sales,      &one.margin_bp,    &one.growth_bp,
                       &one.earned,      &one.expected,   &one.results_day,  &one.results_at_bp,
                       &one.will_say,    &one.will_expect, &one.losses,      &one.weak_days,
                       &one.dividend,    &one.dividend_day, &one.split_into, &one.split_from,
                       &one.split_day,   &one.last_day,   &one.status}) {
                   *field = row.integer(at++);
                 }
                 companies_.push_back(std::move(one));
               });
  }

  Done write_companies() {
    for (const Row& one : companies_) {
      if (auto done = run(*database_,
                          "UPDATE companies SET shares = ?2, base = ?3, sales = ?4, margin_bp = ?5,"
                          " growth_bp = ?6, earned = ?7, expected = ?8, results_day = ?9,"
                          " results_at_bp = ?10, will_say = ?11, will_expect = ?12, losses = ?13,"
                          " weak_days = ?14, dividend = ?15, dividend_day = ?16, split_into = ?17,"
                          " split_from = ?18, split_day = ?19, last_day = ?20, status = ?21"
                          " WHERE symbol = ?1",
                          {one.symbol, one.shares, one.base, one.sales, one.margin_bp,
                           one.growth_bp, one.earned, one.expected, one.results_day,
                           one.results_at_bp, one.will_say, one.will_expect, one.losses,
                           one.weak_days, one.dividend, one.dividend_day, one.split_into,
                           one.split_from, one.split_day, one.last_day, one.status});
          !done) {
        return done;
      }
    }
    return {};
  }

  // --- what trading, owing and holding came to -------------------------------------------------

  Done fees() {
    std::vector<std::array<std::int64_t, 3>> due;
    if (auto read = ask(*database_,
                        "SELECT f.account_id, SUM(f.amount), COALESCE(b.cash, 0) FROM"
                        " (SELECT COALESCE(a.merged_into, d.account_id) AS account_id, d.amount"
                        "  FROM fees_due d JOIN accounts a ON a.account_id = d.account_id) f"
                        " LEFT JOIN balances b ON b.account_id = f.account_id GROUP BY 1",
                        {},
                        [&](Statement& row) {
                          due.push_back({row.integer(0), row.integer(1), row.integer(2)});
                        });
        !read) {
      return read;
    }
    for (const auto& [account_id, amount, cash] : due) {
      // Nobody has to borrow for its fees.
      const std::int64_t paid =
          amount > 0 ? std::min(amount, std::max<std::int64_t>(cash, 0)) : amount;
      if (auto done = adjust(account_id, "fees", -paid); !done) {
        return done;
      }
    }
    return run(*database_, "DELETE FROM fees_due");
  }

  Done interest() {
    const std::int64_t rate = world::economy_of(day_).rate + kOverTheBank;
    std::vector<std::pair<std::int64_t, std::int64_t>> owed;
    const auto owes = [&](Statement& row) {
      owed.emplace_back(row.integer(0), row.integer(1));
    };
    if (auto read = ask(*database_,
                        "SELECT account_id, CAST(-cash AS REAL) * ?1 / 10000 / ?2 FROM balances"
                        " WHERE cash < 0",
                        {rate, kYear}, owes);
        !read) {
      return read;
    }
    // A share that is owed costs what its company's shares cost to borrow; a market maker borrows
    // for a moment, and is not asked for it.
    const auto lent = lending();
    if (!lent) {
      return Error(lent.error());
    }
    for (const Row& one : companies_) {
      const auto& [lendable, out] = lent->at(one.symbol);
      if (auto read = ask(*database_,
                          "SELECT p.account_id, CAST(-p.quantity AS REAL) * ?2 * ?3 / 10000 / ?4"
                          " FROM positions p JOIN accounts a ON a.account_id = p.account_id"
                          " WHERE p.symbol = ?1 AND p.quantity < 0"
                          " AND a.display_name NOT LIKE 'maker-%'",
                          {one.symbol, one.price, lending_rate(out, lendable), kYear}, owes);
          !read) {
        return read;
      }
    }
    std::map<std::int64_t, std::int64_t> together;
    for (const auto& [account_id, cost] : owed) {
      together[account_id] += cost;
    }
    for (const auto& [account_id, cost] : together) {
      if (auto done = adjust(account_id, "interest", -cost); !done) {
        return done;
      }
    }
    return {};
  }

  /// Of every company, the shares there are to borrow and those that are: whoever holds shares for
  /// long lends a fifth of them.
  std::expected<std::map<std::string, std::pair<std::int64_t, std::int64_t>>, std::string>
  lending() {
    std::map<std::string, std::pair<std::int64_t, std::int64_t>> found;
    for (const Row& one : companies_) {
      found[one.symbol] = {0, 0};
    }
    if (auto read = ask(*database_, kLending, {},
                        [&](Statement& row) {
                          found[row.text(0)] = {row.integer(1), row.integer(2)};
                        });
        !read) {
      return Error(std::move(read.error()));
    }
    return found;
  }

 public:
  static constexpr std::string_view kLending =
      "SELECT symbol, SUM(CASE WHEN quantity > 0 THEN quantity ELSE 0 END) / 5,"
      " SUM(CASE WHEN quantity < 0 THEN -quantity ELSE 0 END) FROM positions GROUP BY symbol";

 private:
  Done dividends() {
    for (Row& one : companies_) {
      if (one.dividend == 0 || one.dividend_day > day_) {
        continue;
      }
      // Who owes shares pays it to whom they belong.
      std::vector<std::pair<std::int64_t, std::int64_t>> holders;
      if (auto read = ask(*database_, "SELECT account_id, quantity FROM positions WHERE symbol = ?",
                          {one.symbol},
                          [&](Statement& row) {
                            holders.emplace_back(row.integer(0), row.integer(1));
                          });
          !read) {
        return read;
      }
      for (const auto& [account_id, quantity] : holders) {
        if (auto done = adjust(account_id, "dividend", quantity * one.dividend); !done) {
          return done;
        }
      }
      // From today a share is worth that much less: it has been paid out.
      const std::int64_t less = -(one.dividend * 10'000 / std::max<std::int64_t>(one.price, 1));
      if (auto done = reprice(one, one.price - one.dividend); !done) {
        return done;
      }
      say(wire::HeadlineKind::EXCHANGE_NEWS, std::format("{} pays its dividend", one.name),
          std::format("{} a share, to whoever had it at yesterday's close. The price begins the "
                      "day that much lower.",
                      money(one.dividend)));
      wire::HeadlineEffect effect;
      effect.symbol(one.symbol);
      effect.shift_bp(static_cast<std::int32_t>(less));
      night_.headlines.back().effects().push_back(effect);
      one.dividend = 0;
      one.dividend_day = 0;
    }
    return {};
  }

  /// Where the company's shares stand as the day begins.
  Done reprice(Row& one, std::int64_t price) {
    // On the exchange's grid: a cent, and a hundredth of one under a dollar.
    const std::int64_t tick = price < kDollar ? 1 : 100;
    one.price = std::max<std::int64_t>(tick, price - (price % tick));
    return run(*database_,
               "INSERT INTO last_prices (symbol, last, previous_close, updated_time)"
               " VALUES (?1, ?2, ?2, ?3) ON CONFLICT (symbol) DO UPDATE"
               " SET last = ?2, previous_close = ?2, updated_time = ?3",
               {one.symbol, one.price, now_});
  }

  Done splits() {
    for (Row& one : companies_) {
      if (one.split_into == 0 || one.split_day > day_) {
        continue;
      }
      if (auto done = split(one, one.split_into, one.split_from); !done) {
        return done;
      }
      say(wire::HeadlineKind::EXCHANGE_NEWS,
          one.split_into > one.split_from
              ? std::format("{} is split: {} shares for each", one.name, one.split_into)
              : std::format("{} puts {} shares together into one", one.name, one.split_from),
          "Everybody has as much of the company as before.");
      one.split_into = 0;
      one.split_from = 0;
      one.split_day = 0;
      if (auto done = run(*database_, "UPDATE companies SET splits = splits + 1 WHERE symbol = ?",
                          {one.symbol});
          !done) {
        return done;
      }
      changed(one.market_id);
    }
    return {};
  }

  Done split(Row& one, std::int64_t into, std::int64_t from) {
    // Of what was given to a simulated trader so many shares become as many more; what its trades
    // left it changes by an adjustment, and what is not a whole share is paid.
    struct Held {
      std::int64_t account_id = 0;
      std::int64_t quantity = 0;
      std::int64_t given = 0;
    };
    std::vector<Held> holders;
    if (auto read = ask(*database_,
                        "SELECT p.account_id, p.quantity, COALESCE((SELECT SUM(j.quantity) FROM"
                        " adjustments j WHERE j.account_id = p.account_id AND j.symbol = p.symbol"
                        " AND j.reason = 'credit'), 0) FROM positions p WHERE p.symbol = ?",
                        {one.symbol},
                        [&](Statement& row) {
                          holders.push_back({row.integer(0), row.integer(1), row.integer(2)});
                        });
        !read) {
      return read;
    }
    // Credits of accounts that hold nothing of it now are scaled with the others.
    if (auto done = run(*database_,
                        "UPDATE adjustments SET quantity = quantity * ?2 / ?3 WHERE symbol = ?1"
                        " AND reason = 'credit' AND quantity * ?2 / ?3 != 0",
                        {one.symbol, into, from});
        !done) {
      return done;
    }
    for (const Held& held : holders) {
      const std::int64_t quantity = held.quantity * into / from;
      const std::int64_t rest = (held.quantity * into) - (quantity * from);
      const auto given = number(*database_,
                                "SELECT COALESCE(SUM(quantity), 0) FROM adjustments WHERE"
                                " account_id = ?1 AND symbol = ?2 AND reason = 'credit'",
                                {held.account_id, one.symbol});
      if (!given) {
        return Error(given.error());
      }
      // Its trades left it `quantity - given` before; now they are to come to the new number.
      const std::int64_t moved = quantity - *given - (held.quantity - held.given);
      if (auto done = adjust(held.account_id, "split", rest * one.price / into, one.symbol, moved);
          !done) {
        return done;
      }
      if (auto done = quantity == 0
                          ? run(*database_,
                                "DELETE FROM positions WHERE account_id = ? AND symbol = ?",
                                {held.account_id, one.symbol})
                          : run(*database_,
                                "UPDATE positions SET quantity = ?3 WHERE account_id = ?1"
                                " AND symbol = ?2",
                                {held.account_id, one.symbol, quantity});
          !done) {
        return done;
      }
    }
    // Its past is told in the shares of today.
    for (const std::string_view sql :
         {"UPDATE candles SET open = MAX(1, open * ?3 / ?2), high = MAX(1, high * ?3 / ?2),"
          " low = MAX(1, low * ?3 / ?2), close = MAX(1, close * ?3 / ?2),"
          " volume = volume * ?2 / ?3 WHERE symbol = ?1",
          "UPDATE day_stats SET open = MAX(1, open * ?3 / ?2), high = MAX(1, high * ?3 / ?2),"
          " low = MAX(1, low * ?3 / ?2), close = MAX(1, close * ?3 / ?2),"
          " volume = volume * ?2 / ?3 WHERE symbol = ?1",
          "UPDATE instruments SET reference_price = MAX(1, reference_price * ?3 / ?2),"
          " revision = revision + 1 WHERE symbol = ?1"}) {
      if (auto done = run(*database_, sql, {one.symbol, into, from}); !done) {
        return done;
      }
    }
    if (auto done = run(*database_, "DELETE FROM trades WHERE symbol = ?", {one.symbol}); !done) {
      return done;
    }
    one.shares = one.shares * into / from;
    one.base = std::max<std::int64_t>(1, one.base * from / into);
    for (std::int64_t* const a_share :
         {&one.earned, &one.expected, &one.will_say, &one.will_expect, &one.dividend}) {
      *a_share = *a_share * from / into;
    }
    return reprice(one, one.price * from / into);
  }

  // --- companies come and go -------------------------------------------------------------------

  /// Those whose last day was yesterday are gone, and what was held of them is worth nothing.
  Done leaving() {
    std::size_t left = 0;
    for (Row& one : companies_) {
      if (one.last_day == 0 || one.last_day >= day_) {
        continue;
      }
      std::vector<std::pair<std::int64_t, std::int64_t>> holders;
      if (auto read = ask(*database_, "SELECT account_id, quantity FROM positions WHERE symbol = ?",
                          {one.symbol},
                          [&](Statement& row) {
                            holders.emplace_back(row.integer(0), row.integer(1));
                          });
          !read) {
        return read;
      }
      for (const auto& [account_id, quantity] : holders) {
        if (auto done = adjust(account_id, "delisted", 0, one.symbol, -quantity); !done) {
          return done;
        }
      }
      if (auto done = run(*database_, "DELETE FROM positions WHERE symbol = ?", {one.symbol});
          !done) {
        return done;
      }
      if (auto done = without(one); !done) {
        return done;
      }
      one.status = 2;
      ++left;
      if (auto done = run(*database_, "UPDATE instruments SET revision = revision + 1"
                          " WHERE symbol = ?", {one.symbol});
          !done) {
        return done;
      }
      changed(one.market_id);
      say(wire::HeadlineKind::EXCHANGE_NEWS, std::format("{} has left the exchange", one.name),
          "Its shares are worth nothing. Whoever owed some owes nothing any more.");
    }
    for (std::size_t each = 0; each < left * static_cast<std::size_t>(kComeForEach); ++each) {
      if (auto done = invite(static_cast<std::int64_t>(each)); !done) {
        return done;
      }
    }
    return {};
  }

  /// The index does not move because a company is no longer in it: what the others had when they
  /// came into it is counted anew.
  Done without(const Row& gone) {
    double worth = 0;
    double base = 0;
    double worth_left = 0;
    double base_left = 0;
    for (const Row& one : companies_) {
      if (one.status == 2) {
        continue;
      }
      const auto shares = static_cast<double>(one.shares);
      worth += shares * static_cast<double>(one.price);
      base += shares * static_cast<double>(one.base);
      if (one.symbol != gone.symbol) {
        worth_left += shares * static_cast<double>(one.price);
        base_left += shares * static_cast<double>(one.base);
      }
    }
    if (base <= 0 || base_left <= 0 || worth <= 0) {
      return {};
    }
    const double factor = (worth_left / base_left) / (worth / base);
    for (Row& one : companies_) {
      one.base = std::max<std::int64_t>(
          1, std::llround(static_cast<double>(one.base) * factor));
    }
    return {};
  }

  /// One of the pool that has never been here is to come in the next days, if there is room.
  Done invite(std::int64_t place) {
    std::map<std::string, std::int64_t> of_sector;
    std::map<std::string, bool> known;
    std::int64_t listed = 1;  // the fund
    for (const Row& one : companies_) {
      if (one.status != 2) {
        ++listed;
        ++of_sector[one.sector];
      }
    }
    if (auto read = ask(*database_, "SELECT symbol FROM instruments", {},
                        [&](Statement& row) { known[row.text(0)] = true; });
        !read) {
      return read;
    }
    if (auto read = ask(*database_, "SELECT symbol FROM coming", {},
                        [&](Statement& row) {
                          known[row.text(0)] = true;
                          ++listed;
                          const auto* const its =
                              std::ranges::find(kInvented, row.text(0), &Invented::symbol);
                          if (its != kInvented.end()) {
                            ++of_sector[std::string(its->sector)];
                          }
                        });
        !read) {
      return read;
    }
    if (listed >= kMostCompanies) {
      return {};
    }
    std::vector<const Invented*> fit;
    for (const Invented& one : kInvented) {
      if (!known.contains(std::string(one.symbol)) &&
          of_sector[std::string(one.sector)] < kMostOfASector) {
        fit.push_back(&one);
      }
    }
    if (fit.empty()) {
      return {};
    }
    const Invented& one = *fit[static_cast<std::size_t>(chances_.next() % fit.size())];
    const std::int64_t price = std::llround(chances_.between(8, 60)) * kDollar;
    const std::int64_t day = day_ + 1 + place;
    say(wire::HeadlineKind::EXCHANGE_NEWS, std::format("{} is coming to the exchange", one.name),
        std::format("Its shares, {}, are offered at {}. They trade {}, from the opening auction on.",
                    one.symbol, money(price), place == 0 ? "tomorrow" : "in a few days"));
    return run(*database_, "INSERT INTO coming (symbol, day, price) VALUES (?, ?, ?)",
               {std::string(one.symbol), day, price});
  }

  Done arriving() {
    std::vector<std::pair<std::string, std::int64_t>> today;
    if (auto read = ask(*database_, "SELECT symbol, price FROM coming WHERE day <= ?", {day_},
                        [&](Statement& row) { today.emplace_back(row.text(0), row.integer(1)); });
        !read) {
      return read;
    }
    for (const auto& [symbol, price] : today) {
      const auto* const its = std::ranges::find(kInvented, symbol, &Invented::symbol);
      // To the market that has the fewest.
      const auto market = number(*database_,
                                 "SELECT m.market_id FROM markets m ORDER BY (SELECT COUNT(*) FROM"
                                 " instruments i JOIN companies c ON c.symbol = i.symbol WHERE"
                                 " i.market_id = m.market_id AND c.status != 2), m.market_id DESC"
                                 " LIMIT 1");
      if (!market) {
        return Error(market.error());
      }
      if (auto gone = run(*database_, "DELETE FROM coming WHERE symbol = ?", {symbol}); !gone) {
        return gone;
      }
      if (its == kInvented.end() || *market == 0) {
        continue;
      }
      Row one{.symbol = symbol,
              .name = std::string(its->name),
              .sector = std::string(its->sector),
              .market_id = *market,
              .volatility = std::llround(chances_.between(3'500, 8'500)),
              .price = price,
              .shares = std::llround(chances_.between(20, 400)) * 1'000'000};
      // Its price when the index was 1,000 would have been: so that the index does not move.
      double worth = 0;
      double base = 0;
      for (const Row& other : companies_) {
        if (other.status != 2) {
          worth += static_cast<double>(other.shares) * static_cast<double>(other.price);
          base += static_cast<double>(other.shares) * static_cast<double>(other.base);
        }
      }
      one.base = worth > 0 && base > 0
                     ? std::max<std::int64_t>(
                           1, std::llround(static_cast<double>(price) * base / worth))
                     : price;
      if (auto done = run(*database_,
                          "INSERT INTO instruments (symbol, market_id, display_name, sector, tier,"
                          " round_lot, reference_price, volatility) VALUES (?, ?, ?, ?, 2, 100, ?,"
                          " ?)",
                          {symbol, *market, one.name, one.sector, price, one.volatility});
          !done) {
        return done;
      }
      if (auto done = run(*database_,
                          "INSERT INTO companies (symbol, shares, base, fund, since_day)"
                          " VALUES (?, ?, ?, 0, ?)",
                          {symbol, one.shares, one.base, day_});
          !done) {
        return done;
      }
      if (auto done = reprice(one, price); !done) {
        return done;
      }
      changed(*market);
      say(wire::HeadlineKind::EXCHANGE_NEWS,
          std::format("{} trades for the first time", one.name),
          std::format("{} begins with the opening auction, around {}.", symbol, money(price)));
      companies_.push_back(std::move(one));
    }
    return {};
  }

  // --- what a company earns ----------------------------------------------------------------------

  void begin_business(Row& one) {
    // A nervous small company often loses money still.
    const bool loses = one.volatility > 6'500 && chances_.of(0.4);
    const double worth = chances_.between(14, 30);
    one.expected = std::llround(static_cast<double>(one.price) / 4 / (loses ? -45 : worth));
    one.earned = one.expected;
    one.margin_bp = loses ? -std::llround(chances_.between(300, 2'500))
                          : std::llround(chances_.between(400, 2'200));
    one.growth_bp = std::llround(chances_.between(-200, loses ? 4'000 : 2'000));
    const double profit = static_cast<double>(one.expected) / 1e4 * static_cast<double>(one.shares);
    one.sales = std::llround(profit / (static_cast<double>(one.margin_bp) / 1e4));
    // A quarter of the companies on each day.
    std::uint64_t turn = 0;
    for (const char letter : one.symbol) {
      turn = (turn * 31) + static_cast<unsigned char>(letter);
    }
    one.results_day = day_ + static_cast<std::int64_t>(turn % kQuarter);
    next_quarter(one);
  }

  void next_quarter(Row& one) {
    one.results_at_bp = 600 + static_cast<std::int64_t>(chances_.next() % 8'600);
    // What an ordinary surprise is of: a sixtieth of the price is a good quarter's earnings.
    const double usual = std::max(std::abs(static_cast<double>(one.expected)),
                                  static_cast<double>(one.price) / 80);
    const double tail = chances_.of(0.12) ? 3 : 1;
    one.will_say = std::llround(static_cast<double>(one.expected) +
                                (usual * 0.09 * tail * chances_.normal()));
    // Business goes with the times, and back to where it usually is.
    const world::Climate climate = world::weather_of(day_).climate;
    const double times = climate == world::Climate::boom    ? 250
                         : climate == world::Climate::slump ? -450
                         : climate == world::Climate::crash ? -900
                                                            : 0;
    one.growth_bp = std::clamp<std::int64_t>(
        one.growth_bp + std::llround((0.12 * static_cast<double>(600 - one.growth_bp)) + times +
                                     (350 * chances_.normal())),
        -4'000, 5'000);
    const double grown = static_cast<double>(one.growth_bp) / 10'000 / 4;
    one.will_expect = std::llround(static_cast<double>(one.will_say) +
                                   (usual * (grown + (0.03 * chances_.normal()))));
  }

  Done businesses() {
    for (Row& one : companies_) {
      if (one.status == 2) {
        continue;
      }
      if (one.sales == 0) {
        begin_business(one);
      }
      if (one.results_day < day_) {
        // It said so yesterday.
        one.earned = one.will_say;
        one.expected = one.will_expect;
        one.losses = one.earned < 0 ? one.losses + 1 : 0;
        one.sales = std::llround(static_cast<double>(one.sales) *
                                 (1 + (static_cast<double>(one.growth_bp) / 40'000)));
        one.margin_bp = std::clamp<std::int64_t>(
            std::llround(static_cast<double>(one.earned) / 1e4 * static_cast<double>(one.shares) /
                         static_cast<double>(std::max<std::int64_t>(one.sales, 1)) * 1e4),
            -20'000, 20'000);
        while (one.results_day < day_) {
          one.results_day += kQuarter;
        }
        // The calmer ones pay out a third.
        if (one.earned > 0 && one.volatility < 5'000 && one.dividend == 0) {
          one.dividend = one.earned * 35 / 100 / 100 * 100;
          one.dividend_day = one.dividend == 0 ? 0 : day_ + 2;
          if (one.dividend != 0) {
            say(wire::HeadlineKind::EXCHANGE_NEWS,
                std::format("{} will pay {} a share", one.name, money(one.dividend)),
                "Whoever has it at the close of the day after next gets it.");
          }
        }
        next_quarter(one);
      }
      one.weak_days = one.price < kDollar ? one.weak_days + 1 : 0;
      mind_the_price(one);
    }
    return {};
  }

  /// A share that has become too dear for most is split; many of a cheap one are put together.
  void mind_the_price(Row& one) {
    if (one.split_into != 0 || one.last_day != 0) {
      return;
    }
    constexpr std::int64_t kDear = 500 * kDollar;
    constexpr std::int64_t kWeakDays = 5;
    if (one.price > kDear) {
      const std::int64_t wanted = one.price / (80 * kDollar);
      one.split_into = wanted >= 18 ? 20 : wanted >= 9 ? 10 : 5;
      one.split_from = 1;
    } else if (one.weak_days >= kWeakDays && one.price >= kDollar / 8 &&
               one.shares >= 5'000'000) {
      one.split_into = 1;
      one.split_from = 10;
    } else {
      return;
    }
    one.split_day = day_ + 3;
    say(wire::HeadlineKind::EXCHANGE_NEWS,
        one.split_from == 1
            ? std::format("{} will split its shares {} for 1", one.name, one.split_into)
            : std::format("{} will put {} shares together into one", one.name, one.split_from),
        "In three trading days. It changes what a share costs, and not what anybody has.");
  }

  /// Now and then a company cannot pay its lenders: one that keeps losing money sooner, and a
  /// large calm one hardly ever.
  Done who_fails() {
    const auto lately = number(*database_,
                               "SELECT COALESCE(MAX(last_day), 0) FROM companies");
    if (!lately) {
      return Error(lately.error());
    }
    constexpr std::int64_t kApart = 6;
    if (*lately != 0 && day_ - *lately < kApart) {
      return {};
    }
    for (Row& one : companies_) {
      if (one.status != 0 || one.last_day != 0) {
        continue;
      }
      const double nervous = static_cast<double>(one.volatility) / 5'000;
      const double risk = (0.0009 * nervous * nervous) + (one.losses >= 3 ? 0.02 : 0) +
                          (one.weak_days >= 12 ? 0.05 : 0) +
                          (one.price < kDollar / 8 ? 0.3 : 0);
      if (!chances_.of(risk)) {
        continue;
      }
      one.status = 1;
      one.last_day = day_;
      one.dividend = 0;
      one.dividend_day = 0;
      one.split_into = 0;
      one.split_from = 0;
      one.split_day = 0;
      wire::Headline headline = say(
          wire::HeadlineKind::COMPANY_NEWS, std::format("{} cannot pay its lenders", one.name),
          "It goes to court to be wound up. Today is the last day on which its shares trade.");
      wire::HeadlineEffect effect;
      effect.symbol(one.symbol);
      effect.shift_bp(-8'800);
      night_.headlines.back().effects().push_back(effect);
      night_.headlines.back().mood_bp(-1'500);
      return {};
    }
    return {};
  }

  // --- the firms ---------------------------------------------------------------------------------

  /// Everything a firm has is sold at the last prices, and it has `cash` afterwards.
  Done wind_up(std::int64_t account_id, std::int64_t cash) {
    struct Held {
      std::string symbol;
      std::int64_t quantity = 0;
      std::int64_t given = 0;
      std::int64_t price = 0;
    };
    std::vector<Held> all;
    if (auto read = ask(*database_,
                        std::format("WITH prices AS ({}), given AS (SELECT symbol, SUM(quantity) AS"
                                    " quantity FROM adjustments WHERE account_id = ?1 AND symbol IS"
                                    " NOT NULL AND reason = 'credit' GROUP BY symbol)"
                                    " SELECT pr.symbol, COALESCE(p.quantity, 0),"
                                    " COALESCE(g.quantity, 0), pr.price FROM prices pr"
                                    " LEFT JOIN positions p ON p.symbol = pr.symbol"
                                    "  AND p.account_id = ?1"
                                    " LEFT JOIN given g ON g.symbol = pr.symbol"
                                    " WHERE p.quantity IS NOT NULL OR g.quantity IS NOT NULL",
                                    kPrices),
                        {account_id},
                        [&](Statement& row) {
                          all.push_back({row.text(0), row.integer(1), row.integer(2),
                                         row.integer(3)});
                        });
        !read) {
      return read;
    }
    for (const Held& held : all) {
      // What it was given as shares it was given as what they are worth: what it made with its
      // trades does not change when they are sold.
      if (held.given != 0) {
        if (auto done = run(*database_,
                            "UPDATE adjustments SET cash = cash + quantity * ?3, symbol = NULL,"
                            " quantity = 0 WHERE account_id = ?1 AND symbol = ?2"
                            " AND reason = 'credit'",
                            {account_id, held.symbol, held.price});
            !done) {
          return done;
        }
        if (auto done = run(*database_, "UPDATE balances SET cash = cash + ?2 WHERE account_id = ?1",
                            {account_id, held.given * held.price});
            !done) {
          return done;
        }
      }
      const std::int64_t traded = held.quantity - held.given;
      if (auto done =
              adjust(account_id, "delisted", traded * held.price, held.symbol, -traded);
          !done) {
        return done;
      }
    }
    if (auto done = run(*database_, "DELETE FROM positions WHERE account_id = ?", {account_id});
        !done) {
      return done;
    }
    const auto left = number(*database_, "SELECT cash FROM balances WHERE account_id = ?",
                             {account_id});
    if (!left) {
      return Error(left.error());
    }
    return adjust(account_id, "capital", cash - *left);
  }

  Done firms() {
    struct Known {
      std::int64_t account_id = 0;
      std::string bot;
      std::int64_t equity = 0;
      std::int64_t life = 0;
      std::int64_t capital = 0;
      std::int64_t began = 0;
      std::string name;
      std::string id;
    };
    std::vector<Known> all;
    if (auto read = ask(
            *database_,
            std::format("WITH prices AS ({}) SELECT a.account_id, a.display_name,"
                        " COALESCE(b.cash, 0) + COALESCE((SELECT SUM(p.quantity * pr.price) FROM"
                        "  positions p JOIN prices pr ON pr.symbol = p.symbol WHERE p.account_id ="
                        "  a.account_id), 0), COALESCE(l.life, 0), COALESCE(l.capital, 0),"
                        " COALESCE(l.began, 0), COALESCE(l.name, ''), COALESCE(l.id, '')"
                        " FROM accounts a LEFT JOIN balances b ON b.account_id = a.account_id"
                        " LEFT JOIN firm_lives l ON l.bot = a.display_name AND l.ended IS NULL"
                        " WHERE a.kind = 'bot' AND a.display_name NOT LIKE 'small-%'"
                        " ORDER BY a.account_id",
                        kPrices),
            {},
            [&](Statement& row) {
              all.push_back({row.integer(0), row.text(1), row.integer(2), row.integer(3),
                             row.integer(4), row.integer(5), row.text(6), row.text(7)});
            });
        !read) {
      return read;
    }
    for (const Known& firm : all) {
      const auto* const kind = std::ranges::find(kKinds, firm.bot, &FirmKind::bot);
      if (kind == kKinds.end()) {
        continue;
      }
      const std::int64_t capital = kind->millions * 1'000'000 * kDollar;
      if (firm.life == 0) {
        // The first of its kind. One that was given more than any firm has gives the rest back.
        std::int64_t has = firm.equity;
        if (firm.equity > 20 * capital || firm.equity <= 0) {
          if (auto done = wind_up(firm.account_id, capital); !done) {
            return done;
          }
          has = capital;
        }
        const auto* const first = std::ranges::find(world::kFirms, firm.bot, &world::FirmName::bot);
        if (auto done = run(*database_,
                            "INSERT INTO firm_lives (bot, life, name, id, began, capital)"
                            " VALUES (?, 1, ?, ?, ?, ?)",
                            {firm.bot, std::string{first->name}, std::string{first->id}, now_, has});
            !done) {
          return done;
        }
        continue;
      }
      constexpr std::int64_t kGone = 8;
      if (firm.equity * kGone >= firm.capital) {
        if (auto done = owners(*kind, firm.account_id, firm.equity, firm.capital); !done) {
          return done;
        }
        continue;
      }
      // Without what others brought it or took out of it since it began.
      const auto brought = number(*database_,
                                  "SELECT COALESCE(SUM(cash), 0) FROM adjustments WHERE"
                                  " account_id = ?1 AND reason = 'capital' AND time > ?2 + 1",
                                  {firm.account_id, firm.began});
      if (!brought) {
        return Error(brought.error());
      }
      if (auto done = succeed(firm.account_id, *kind, firm.life,
                              firm.equity - firm.capital - *brought,
                              firm.name, capital);
          !done) {
        return done;
      }
    }
    return {};
  }

  /// Whose money a firm trades with: customers bring some when it has less than it began with, and
  /// its owners take out a part of what it has far more than that. Neither is made or lost.
  Done owners(const FirmKind& kind, std::int64_t account_id, std::int64_t equity,
              std::int64_t capital) {
    constexpr std::int64_t kBring = 4;
    constexpr std::int64_t kPlenty = 2;
    constexpr std::int64_t kTake = 10;
    const std::int64_t brought = kind.customers && equity < capital ? (capital - equity) / kBring
                                 : equity > kPlenty * capital
                                     ? -((equity - (kPlenty * capital)) / kTake)
                                     : 0;
    return adjust(account_id, "capital", brought);
  }

  /// The firm has lost what it had: it is wound up, and another of its kind begins.
  Done succeed(std::int64_t account_id, const FirmKind& kind, std::int64_t life, std::int64_t made,
               const std::string& name, std::int64_t capital) {
    std::map<std::string, bool> used;
    if (auto read = ask(*database_, "SELECT name FROM firm_lives", {},
                        [&](Statement& row) { used[row.text(0)] = true; });
        !read) {
      return read;
    }
    std::string next;
    for (std::size_t tries = 0; tries < 4 * kFirmNames.size() && next.empty(); ++tries) {
      std::string drawn = std::format(
          "{} {}", kFirmNames.at(static_cast<std::size_t>(chances_.next() % kFirmNames.size())),
          kind.second_word);
      next = used.contains(drawn) ? "" : std::move(drawn);
    }
    if (next.empty()) {
      next = std::format("{} {} {}", kFirmNames.at(0), kind.second_word, life + 1);
    }
    std::string id;
    for (const char letter : next) {
      id += letter == ' ' ? '-' : static_cast<char>(std::tolower(static_cast<unsigned char>(letter)));
    }
    if (auto done = wind_up(account_id, capital); !done) {
      return done;
    }
    // What it makes from here is the new firm's.
    for (const auto& [sql, values] : std::initializer_list<std::pair<std::string_view, std::vector<Value>>>{
             {"UPDATE firm_lives SET ended = ?3, made = ?4 WHERE bot = ?1 AND life = ?2",
              {std::string(kind.bot), life, now_, made}},
             {"INSERT INTO firm_lives (bot, life, name, id, began, capital) VALUES (?, ?, ?, ?, ?,"
              " ?)",
              {std::string(kind.bot), life + 1, next, id, now_, capital}},
             {"DELETE FROM fortunes WHERE account_id = ?", {account_id}},
             {"INSERT INTO made_before (account_id, made, at, times) VALUES (?1, 0, ?2, 1)"
              " ON CONFLICT (account_id) DO UPDATE SET made = 0, at = ?2, times = times + 1",
              {account_id, now_}},
             // What it had when it began, against which what it makes is counted.
             {"INSERT INTO adjustments (account_id, time, reason, cash)"
              " SELECT ?1, ?2 + 1, 'capital', ?3 - starting_balance FROM accounts"
              " WHERE account_id = ?1 AND ?3 != starting_balance",
              {account_id, now_, capital}},
             {"INSERT INTO adjustments (account_id, time, reason, cash)"
              " SELECT ?1, ?2, 'reset', starting_balance - ?3 FROM accounts"
              " WHERE account_id = ?1 AND ?3 != starting_balance",
              {account_id, now_, capital}}}) {
      if (auto done = run(*database_, sql, values); !done) {
        return done;
      }
    }
    say(wire::HeadlineKind::TRADER_NEWS,
        std::format("{} has gone under", name),
        std::format("It has lost nearly everything. What it had was sold. {} begins in its place "
                    "with {}.",
                    next, money(capital)));
    night_.headlines.back().trader(std::string(kind.bot).c_str());
    return {};
  }

  // --- telling ------------------------------------------------------------------------------------

  Done tell_everybody() {
    constexpr std::int64_t kAccountChanged =
        static_cast<std::int64_t>(wire::AccountEventKind::ACCOUNT_CHANGED);
    for (const auto& [account_id, changed] : touched_) {
      if (auto told = tell_gateway(*database_, account_id, kAccountChanged, 0); !told) {
        return told;
      }
    }
    for (const auto& [market_id, changed] : markets_) {
      if (auto done = run(*database_,
                          "UPDATE markets SET revision = revision + 1 WHERE market_id = ?",
                          {market_id});
          !done) {
        return done;
      }
    }
    night_.listing_changed = !markets_.empty();
    return {};
  }

  wire::Headline say(wire::HeadlineKind kind, const std::string& title, const std::string& detail) {
    wire::Headline headline;
    headline.id(chances_.id());
    headline.kind(kind);
    headline.title(title.c_str());
    headline.detail(detail.c_str());
    night_.headlines.push_back(headline);
    return headline;
  }
  static std::string money(std::int64_t amount) {
    if (amount >= 1'000'000 * kDollar) {
      return std::format("${} million", amount / (1'000'000 * kDollar));
    }
    return std::format("${}.{:02}", amount / kDollar, amount % kDollar / 100);
  }
  void changed(std::int64_t market_id) { markets_[market_id] = true; }

  static constexpr std::int64_t kOverTheBank = 150;

  Database* database_;
  std::int64_t day_;
  std::int64_t now_;
  Chances chances_;
  Night night_;
  std::vector<Row> companies_;
  std::map<std::int64_t, bool> touched_;
  std::map<std::int64_t, bool> markets_;
};

}  // namespace

std::expected<Night, std::string> settle_the_night(Database& database, std::int64_t trading_day,
                                                   std::int64_t now) {
  return Settling(database, trading_day, now).all();
}

std::int64_t lending_rate(std::int64_t lent, std::int64_t lendable) noexcept {
  // A third of a percent while there are plenty, and very much for the last ones.
  constexpr double kPlenty = 30;
  const double used =
      lendable <= 0 ? 1 : std::clamp(static_cast<double>(lent) / static_cast<double>(lendable), 0.0, 1.0);
  return std::llround(kPlenty + (8'000 * std::pow(used, 6)));
}

std::expected<void, std::string> begin_businesses(Database& database, std::int64_t trading_day,
                                                  std::int64_t now) {
  return Settling(database, trading_day, now).only_businesses();
}

std::expected<std::vector<wire::Company>, std::string> companies_of(Database& database,
                                                                    std::int64_t trading_day) {
  std::vector<wire::Company> all;
  if (auto read = ask(database,
                      std::format("SELECT c.symbol, c.shares, c.base, c.fund, c.earned, c.expected,"
                                  " c.sales, c.results_day, c.results_at_bp, c.will_say,"
                                  " c.will_expect, c.dividend, c.dividend_day, c.split_into,"
                                  " c.split_from, c.split_day, c.last_day, c.since_day,"
                                  " COALESCE(l.lendable, 0), COALESCE(l.lent, 0) FROM companies c"
                                  " LEFT JOIN (SELECT symbol, SUM(CASE WHEN quantity > 0 THEN"
                                  "  quantity ELSE 0 END) / 5 AS lendable, SUM(CASE WHEN quantity"
                                  "  < 0 THEN -quantity ELSE 0 END) AS lent FROM positions GROUP BY"
                                  "  symbol) l ON l.symbol = c.symbol WHERE c.status != 2"),
                      {},
                      [&](Statement& row) {
                        wire::Company one;
                        one.symbol(row.text(0));
                        one.shares(row.integer(1));
                        one.base(row.integer(2));
                        one.fund(row.integer(3) != 0);
                        one.earned(row.integer(4));
                        one.expected(row.integer(5));
                        one.sales(row.integer(6));
                        one.results_day(row.integer(7));
                        one.results_at_bp(static_cast<std::uint32_t>(row.integer(8)));
                        one.will_say(row.integer(9));
                        one.will_expect(row.integer(10));
                        one.dividend(row.integer(11));
                        one.dividend_day(row.integer(12));
                        one.split_into(static_cast<std::uint32_t>(row.integer(13)));
                        one.split_from(static_cast<std::uint32_t>(row.integer(14)));
                        one.split_day(row.integer(15));
                        one.last_day(row.integer(16) >= trading_day ? row.integer(16) : 0);
                        one.since_day(row.integer(17));
                        one.lendable(row.integer(18));
                        one.lent(row.integer(19));
                        one.lending_bp(static_cast<std::uint32_t>(
                            lending_rate(row.integer(19), row.integer(18))));
                        all.push_back(one);
                      });
      !read) {
    return Error(std::move(read.error()));
  }
  return all;
}

std::expected<wire::ClosedFirms, std::string> closed_firms(Database& database) {
  wire::ClosedFirms closed;
  if (auto read = ask(database,
                      "SELECT bot, name, id, began, ended, made, capital FROM firm_lives"
                      " WHERE ended IS NOT NULL ORDER BY ended DESC, bot LIMIT ?",
                      {std::int64_t{wire::CLOSED_FIRMS}},
                      [&](Statement& row) {
                        wire::ClosedFirm one;
                        one.name(row.text(0).c_str());
                        one.firm_name(row.text(1).c_str());
                        one.firm_id(row.text(2).c_str());
                        one.began(row.integer(3));
                        one.ended(row.integer(4));
                        one.made(row.integer(5));
                        one.capital(row.integer(6));
                        closed.firms().push_back(one);
                      });
      !read) {
    return Error(std::move(read.error()));
  }
  return closed;
}

std::expected<void, std::string> keep_realism(Database& database, std::int64_t trading_day,
                                              std::int64_t opened, std::int64_t closed) {
  const auto been =
      number(database, "SELECT COUNT(*) FROM realism WHERE trading_day = ?", {trading_day});
  if (!been || *been != 0) {
    return been ? Done{} : Error(been.error());
  }
  constexpr std::int64_t kMinute = 60'000'000'000;
  const auto minutes = static_cast<std::size_t>(std::max<std::int64_t>(0, (closed - opened) / kMinute));
  std::map<std::string, SymbolDay> days;
  if (auto read = ask(database,
                      "SELECT k.symbol, k.start_time, k.close, k.volume, k.notional, c.fund"
                      " FROM companies c JOIN candles k ON k.symbol = c.symbol"
                      " AND k.interval_seconds = 60 AND k.start_time >= ?1 AND k.start_time < ?2"
                      " ORDER BY k.symbol, k.start_time",
                      {opened, closed},
                      [&](Statement& row) {
                        SymbolDay& day = days[row.text(0)];
                        day.fund = row.integer(5) != 0;
                        const auto at = static_cast<std::size_t>((row.integer(1) - opened) / kMinute);
                        // A minute without a trade: the price is where it was.
                        while (day.closes.size() < std::min(at, minutes)) {
                          day.closes.push_back(day.closes.empty()
                                                   ? static_cast<double>(row.integer(2))
                                                   : day.closes.back());
                          day.volumes.push_back(0);
                        }
                        day.closes.push_back(static_cast<double>(row.integer(2)));
                        day.volumes.push_back(static_cast<double>(row.integer(3)));
                        day.dollars += static_cast<double>(row.integer(4)) / 1e4;
                      });
      !read) {
    return read;
  }
  std::vector<SymbolDay> all;
  all.reserve(days.size());
  for (auto& [symbol, day] : days) {
    all.push_back(std::move(day));
  }
  std::int64_t place = 0;
  constexpr double kParts = 10'000;
  for (const RealismFigure& figure : realism_of(all)) {
    if (auto kept = run(database,
                        "INSERT INTO realism (trading_day, place, id, value, low, high)"
                        " VALUES (?, ?, ?, ?, ?, ?)",
                        {trading_day, ++place, std::string(figure.id),
                         std::int64_t{std::llround(figure.value * kParts)},
                         std::int64_t{std::llround(figure.low * kParts)},
                         std::int64_t{std::llround(figure.high * kParts)}});
        !kept) {
      return kept;
    }
  }
  return {};
}

}  // namespace dse::data

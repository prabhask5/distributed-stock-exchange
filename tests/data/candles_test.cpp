#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <map>
#include <random>
#include <tuple>

#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service: candles are built as the prints are recorded, and are exactly
// what the list of trades gives.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kStart = 1'800'000'000 * kSecond;

struct Bar {
  std::int64_t open = 0;
  std::int64_t high = 0;
  std::int64_t low = 0;
  std::int64_t close = 0;
  std::int64_t volume = 0;
  std::int64_t notional = 0;

  void add(std::int64_t price, std::int64_t quantity) {
    if (volume == 0) {
      open = high = low = price;
    }
    high = std::max(high, price);
    low = std::min(low, price);
    close = price;
    volume += quantity;
    notional += price * quantity;
  }
  friend bool operator==(const Bar&, const Bar&) = default;
};

/// A database with market 1 on a compressed day of 450 s and market 2 on the real schedule.
struct Books {
  Books() : database(migrated(scratch)), ledger(with_markets(database)) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  [[nodiscard]] static Ledger with_markets(Database& database) {
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 100, 20, 300, 30, 10, 90),"
        " (2, 'night', 'real', 1200, 600, 22800, 600, 120, 90)"));
    return std::move(Ledger::on(database).value());
  }

  void print(std::int64_t market, std::int64_t trade_id, const std::string& symbol,
             std::int64_t time, std::int64_t price, std::int64_t quantity) {
    ASSERT_TRUE(ledger.apply(Print{.market_id = market,
                                   .stream_seq = ++stream_seq,
                                   .trade_id = trade_id,
                                   .symbol = symbol,
                                   .time = time,
                                   .price = price,
                                   .quantity = quantity}));
  }

  /// The candles kept, by symbol, interval and start.
  [[nodiscard]] std::map<std::tuple<std::string, std::int64_t, std::int64_t>, Bar> candles() {
    auto rows = database.prepare(
        "SELECT symbol, interval_seconds, start_time, open, high, low, close, volume, notional"
        " FROM candles");
    std::map<std::tuple<std::string, std::int64_t, std::int64_t>, Bar> kept;
    while (rows->step().value_or(false)) {
      kept[{rows->text(0), rows->integer(1), rows->integer(2)}] = {
          rows->integer(3), rows->integer(4), rows->integer(5),
          rows->integer(6), rows->integer(7), rows->integer(8)};
    }
    return kept;
  }

  /// The day statistics kept, by symbol and trading day, with each day's start.
  [[nodiscard]] std::map<std::pair<std::string, std::int64_t>, std::pair<std::int64_t, Bar>>
  days() {
    auto rows = database.prepare(
        "SELECT symbol, trading_day, start_time, open, high, low, close, volume, notional"
        " FROM day_stats");
    std::map<std::pair<std::string, std::int64_t>, std::pair<std::int64_t, Bar>> kept;
    while (rows->step().value_or(false)) {
      kept[{rows->text(0), rows->integer(1)}] = {
          rows->integer(2), Bar{rows->integer(3), rows->integer(4), rows->integer(5),
                                rows->integer(6), rows->integer(7), rows->integer(8)}};
    }
    return kept;
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::int64_t stream_seq = 0;
};

TEST(Candles, APrintOpensItsCandlesAndTheNextAddsToThem) {
  Books books;
  // 13:20:00.5 and 13:20:00.9 of one second, then the next minute.
  const std::int64_t second = kStart - (kStart % (3600 * kSecond));
  books.print(1, 1, "QUILO", second + (kSecond / 2), 480'000, 10);
  books.print(1, 2, "QUILO", second + (9 * kSecond / 10), 481'000, 5);
  books.print(1, 3, "QUILO", second + (61 * kSecond), 479'000, 20);

  const auto candles = books.candles();
  EXPECT_EQ(candles.size(), 2U + 2U + 1U + 1U) << "two seconds, two minutes, one of each longer";
  const Bar first_second{480'000, 481'000, 480'000, 481'000, 15, (480'000 * 10) + (481'000 * 5)};
  EXPECT_EQ(candles.at({"QUILO", 1, second}), first_second);
  EXPECT_EQ(candles.at({"QUILO", 60, second}), first_second);
  EXPECT_EQ(candles.at({"QUILO", 60, second + (60 * kSecond)}),
            (Bar{479'000, 479'000, 479'000, 479'000, 20, 9'580'000}));
  const Bar hour{480'000, 481'000, 479'000,
                 479'000, 35,      (480'000 * 10) + (481'000 * 5) + (479'000 * 20)};
  EXPECT_EQ(candles.at({"QUILO", 300, second}), hour);
  EXPECT_EQ(candles.at({"QUILO", 3600, second}), hour);

  // A print recorded a second time is not counted again.
  books.print(1, 2, "QUILO", second + (9 * kSecond / 10), 481'000, 5);
  EXPECT_EQ(books.candles(), candles);
}

TEST(Candles, ADaysStatisticsAreOfTheTradingDayItsMarketsScheduleGives) {
  Books books;
  // Market 1's day is 450 s, counted from the epoch.
  const std::int64_t day = kStart / (450 * kSecond);
  const std::int64_t begins = day * 450 * kSecond;
  books.print(1, 1, "QUILO", begins + (130 * kSecond), 480'000, 10);
  books.print(1, 2, "QUILO", begins + (400 * kSecond), 482'000, 10);
  books.print(1, 3, "QUILO", begins + (450 * kSecond) + (130 * kSecond), 470'000, 1);
  const auto days = books.days();
  ASSERT_EQ(days.size(), 2U);
  EXPECT_EQ(days.at({"QUILO", day}),
            std::pair(begins, Bar{480'000, 482'000, 480'000, 482'000, 20, 9'620'000}));
  EXPECT_EQ(
      days.at({"QUILO", day + 1}),
      std::pair(begins + (450 * kSecond), Bar{470'000, 470'000, 470'000, 470'000, 1, 470'000}));
  EXPECT_EQ(trading_day_of(books.database, 1, begins + kSecond).value(),
            (TradingDay{.day = day, .start_time = begins}));

  // Market 2 keeps US Eastern days: 2027-01-15 12:00 Eastern is day 20,833 since 1970.
  const std::int64_t noon = 1'800'032'400 * kSecond;
  books.print(2, 1, "NIGHT", noon, 51'250, 100);
  const TradingDay eastern = trading_day_of(books.database, 2, noon).value().value_or(TradingDay{});
  EXPECT_EQ(eastern.day, 20'833);
  EXPECT_EQ(eastern.start_time, std::int64_t{20'833} * 86'400 * kSecond);
  EXPECT_EQ(books.days().at({"NIGHT", 20'833}).second.volume, 100);
  EXPECT_FALSE(trading_day_of(books.database, 9, noon).value().has_value());
}

// The criterion: for random streams of trades, with prints delivered twice,
// the candles of every interval and the day statistics are exactly what a
// reference built from the list of trades gives.
TEST(Candles, RandomTradeStreamsGiveExactlyTheCandlesOfTheTradeList) {
  for (const std::uint64_t seed : {1U, 2U, 3U}) {
    Books books;
    std::mt19937_64 random(seed);
    const std::array<std::string, 3> symbols{"QUILO", "MIRRW", "ZEPHA"};
    std::map<std::tuple<std::string, std::int64_t, std::int64_t>, Bar> candles;
    std::map<std::pair<std::string, std::int64_t>, std::pair<std::int64_t, Bar>> days;
    std::int64_t time = kStart;
    std::int64_t last_id = 0;
    for (std::int64_t id = 1; id <= 4000; ++id) {
      // Bursts within a second, and gaps of up to two minutes.
      time += static_cast<std::int64_t>(random() % 4 == 0 ? random() % (120 * kSecond)
                                                          : random() % (kSecond / 4));
      const std::string& symbol = symbols.at(random() % symbols.size());
      const auto price = static_cast<std::int64_t>(400'000 + (random() % 2000 * 100));
      const auto quantity = static_cast<std::int64_t>(1 + (random() % 500));
      books.print(1, id, symbol, time, price, quantity);
      for (const std::int64_t interval : kCandleIntervals) {
        const std::int64_t length = interval * kSecond;
        candles[{symbol, interval, time - (time % length)}].add(price, quantity);
      }
      const std::int64_t day = time / (450 * kSecond);
      auto& of_day = days[{symbol, day}];
      of_day.first = day * 450 * kSecond;
      of_day.second.add(price, quantity);
      if (random() % 10 == 0) {
        // Delivered again, as after a retransmission that overlapped.
        books.print(1, id, symbol, time, price, quantity);
      }
      if (random() % 25 == 0 && last_id != 0) {
        books.print(1, last_id, symbol, time, price + 100, quantity);
      }
      last_id = id;
    }
    EXPECT_EQ(books.candles(), candles) << "seed " << seed;
    EXPECT_EQ(books.days(), days) << "seed " << seed;
    EXPECT_GT(candles.size(), 4000U);
    EXPECT_GT(days.size(), 100U);
  }
}

}  // namespace
}  // namespace dse::data

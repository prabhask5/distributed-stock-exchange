#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <array>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/history.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, history: what was recorded is read back newest first, a page at a
// time, and going through the pages gives every row once.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::IsEmpty;

constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::int64_t kMinute = 60 * kSecond;
// On a minute, so that the minutes of the tests are whole.
constexpr std::int64_t kStart = 1'800'000'000 * kSecond;
constexpr std::int64_t kBuy = 0;
// The wire's number of a refused cancel (`ExecType::CANCEL_REJECTED`).
constexpr std::int64_t kCancelRejected = 7;

struct Books {
  Books() : database(migrated(scratch)), ledger(with_market(database)) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  [[nodiscard]] static Ledger with_market(Database& database) {
    EXPECT_TRUE(database.execute(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (1, 'main', 'compressed', 600, 600, 12000, 1200, 120, 90),"
        " (2, 'other', 'compressed', 600, 600, 12000, 1200, 120, 90)"));
    return std::move(Ledger::on(database).value());
  }

  void print(std::int64_t trade_id, std::int64_t time, std::int64_t price,
             const std::string& symbol = "QUILO") {
    ASSERT_TRUE(ledger.apply(Print{.market_id = 1,
                                   .stream_seq = trade_id,
                                   .trade_id = trade_id,
                                   .symbol = symbol,
                                   .time = time,
                                   .price = price,
                                   .quantity = 10,
                                   .aggressor = trade_id % 2,
                                   .condition = 0}));
  }

  /// The next report of `market`, about `order_id` of `account`, at `time`.
  Execution report(std::int64_t market, std::int64_t account, std::int64_t order_id,
                   std::int64_t exec_type, std::int64_t time, std::int64_t status = 0,
                   const std::string& symbol = "QUILO") {
    Execution e;
    e.market_id = market;
    e.report_seq = ++report_seq.at(static_cast<std::size_t>(market));
    e.market_seq = e.report_seq;
    e.stream_seq = e.report_seq;
    e.time = time;
    e.gateway_id = 7;
    e.account_id = account;
    e.client_order_id = order_id;
    e.order_id = order_id;
    e.exec_id = e.report_seq;
    e.exec_type = exec_type;
    e.order_status = status;
    e.symbol = symbol;
    e.side = kBuy;
    e.price = 480'000;
    e.quantity = 100;
    e.leaves_quantity = status == 0 ? 100 : status == 1 ? 40 : 0;
    e.cumulative_quantity = 100 - e.leaves_quantity;
    if (exec_type == code::kTrade) {
      e.last_price = 480'000;
      e.last_quantity = 60;
      e.trade_id = e.report_seq;
    }
    EXPECT_EQ(ledger.apply(e), true);
    return e;
  }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::array<std::int64_t, 3> report_seq{};
};

/// Every page of a read, one after the other, with how many pages there were.
template <class Row, class Read>
std::pair<std::vector<Row>, int> all_pages(Read read) {
  std::vector<Row> rows;
  int pages = 0;
  std::uint64_t cursor = 0;
  do {
    const Page<Row> page = read(cursor).value();
    rows.insert(rows.end(), page.rows.begin(), page.rows.end());
    cursor = page.next_cursor;
    ++pages;
  } while (cursor != 0 && pages < 1000);
  return {rows, pages};
}

TEST(History, CandlesAreReadNewestFirstAPageAtATimeWithinTheTimesAsked) {
  Books books;
  for (std::int64_t i = 0; i < 150; ++i) {
    books.print(i + 1, kStart + (i * kMinute) + kSecond, 480'000 + (i * 100));
  }
  const auto [minutes, pages] = all_pages<CandleRow>([&](std::uint64_t cursor) {
    return candles(books.database, "QUILO", 60, {.cursor = cursor}, 64);
  });
  EXPECT_EQ(pages, 3);
  ASSERT_EQ(minutes.size(), 150U);
  EXPECT_EQ(minutes.front().start_time, kStart + (149 * kMinute));
  EXPECT_EQ(minutes.front().close, 480'000 + (149 * 100));
  EXPECT_EQ(minutes.back().start_time, kStart);
  EXPECT_TRUE(std::ranges::is_sorted(minutes, std::greater{}, &CandleRow::start_time));

  // [from, to): the minute that starts at `to` is not in it.
  const Window ten{.from_time = kStart + (10 * kMinute), .to_time = kStart + (20 * kMinute)};
  const Page<CandleRow> some = candles(books.database, "QUILO", 60, ten, 64).value();
  ASSERT_EQ(some.rows.size(), 10U);
  EXPECT_EQ(some.rows.front().start_time, kStart + (19 * kMinute));
  EXPECT_EQ(some.rows.back().start_time, kStart + (10 * kMinute));
  EXPECT_EQ(some.next_cursor, 0U);

  // Other intervals are other candles; a page that is exactly full is the last.
  EXPECT_EQ(candles(books.database, "QUILO", 3600, {}, 64).value().rows.size(), 3U);
  const Page<CandleRow> exact = candles(books.database, "QUILO", 60, {}, 150).value();
  EXPECT_EQ(exact.rows.size(), 150U);
  EXPECT_EQ(exact.next_cursor, 0U);
  EXPECT_THAT(candles(books.database, "MIRRW", 60, {}, 64).value().rows, IsEmpty());
  EXPECT_TRUE(is_candle_interval(300));
  EXPECT_FALSE(is_candle_interval(7));
  EXPECT_FALSE(is_candle_interval(86'400)) << "a day is a day statistic";
}

TEST(History, TradingDaysAreReadNewestFirst) {
  Books books;
  // A day of this market is 14,400 s; one print in each of five days.
  for (std::int64_t day = 0; day < 5; ++day) {
    books.print(day + 1, kStart + (day * 14'400 * kSecond) + (2000 * kSecond),
                480'000 + (day * 1000));
  }
  const Page<CandleRow> days = day_stats(books.database, "QUILO", {}, 3).value();
  ASSERT_EQ(days.rows.size(), 3U);
  EXPECT_EQ(days.rows[0].open, 484'000);
  EXPECT_EQ(days.rows[0].start_time % (14'400 * kSecond), 0);
  EXPECT_NE(days.next_cursor, 0U);
  const Page<CandleRow> rest =
      day_stats(books.database, "QUILO", {.cursor = days.next_cursor}, 3).value();
  ASSERT_EQ(rest.rows.size(), 2U);
  EXPECT_EQ(rest.rows[1].open, 480'000);
  EXPECT_EQ(rest.next_cursor, 0U);
}

TEST(History, PrintsAreReadNewestFirst) {
  Books books;
  for (std::int64_t id = 1; id <= 100; ++id) {
    // Several in one moment: the order is that of the trades, not of the clock alone.
    books.print(id, kStart + ((id / 4) * kSecond), 480'000 + id);
  }
  books.print(500, kStart, 1, "MIRRW");
  const auto [prints, pages] = all_pages<TradeRow>([&](std::uint64_t cursor) {
    return trades(books.database, "QUILO", {.cursor = cursor}, 30);
  });
  EXPECT_EQ(pages, 4);
  ASSERT_EQ(prints.size(), 100U);
  EXPECT_EQ(prints.front(), (TradeRow{100, kStart + (25 * kSecond), 480'100, 10, 0, 0}));
  EXPECT_EQ(prints.back().trade_id, 1);
  EXPECT_TRUE(std::ranges::is_sorted(prints, std::greater{}, &TradeRow::trade_id));

  const Window window{.from_time = kStart + (5 * kSecond), .to_time = kStart + (6 * kSecond)};
  const Page<TradeRow> one_second = trades(books.database, "QUILO", window, 30).value();
  EXPECT_THAT(one_second.rows, ::testing::SizeIs(4));
  EXPECT_EQ(one_second.rows.front().trade_id, 23);
}

TEST(History, AnAccountsExecutionsAreItsOwnAndThoseOfTheGuestsMergedIntoIt) {
  Books books;
  const std::int64_t github = change_account(books.database,
                                             {.action = AccountAction::sign_in_github,
                                              .request_key = 1,
                                              .github_id = 9,
                                              .github_login = "octocat"},
                                             kStart)
                                  .value()
                                  .account_id;
  const std::int64_t guest =
      change_account(books.database, {.action = AccountAction::create_guest, .request_key = 2},
                     kStart)
          .value()
          .account_id;
  const std::int64_t stranger =
      change_account(books.database, {.action = AccountAction::create_guest, .request_key = 3},
                     kStart)
          .value()
          .account_id;
  // Reports of two markets, many in the same moment, for the three accounts in turn.
  std::vector<Execution> expected;
  for (std::int64_t i = 0; i < 90; ++i) {
    const std::int64_t account = i % 3 == 0 ? github : i % 3 == 1 ? guest : stranger;
    const Execution e =
        books.report(1 + (i % 2), account, 100 + i, code::kOrderAccepted,
                     kStart + ((i / 7) * kSecond), 0, i % 5 == 0 ? "MIRRW" : "QUILO");
    if (account != stranger) {
      expected.push_back(e);
    }
  }
  ASSERT_EQ(change_account(books.database,
                           {.action = AccountAction::merge,
                            .request_key = 4,
                            .account_id = guest,
                            .other_account_id = github,
                            .keep = MergeKeep::both},
                           kStart)
                .value()
                .status,
            ChangeStatus::done);
  // Newest first; of one moment, the later market and number first.
  std::ranges::sort(expected, [](const Execution& a, const Execution& b) {
    return std::tuple(a.time, a.market_id, a.report_seq) >
           std::tuple(b.time, b.market_id, b.report_seq);
  });

  const auto [reports, pages] = all_pages<Execution>([&](std::uint64_t cursor) {
    return executions(books.database, github, "", {.cursor = cursor}, 7);
  });
  EXPECT_EQ(reports, expected) << "every report once, across pages that end inside a moment";
  EXPECT_EQ(pages, 9);

  // One symbol's, and a window of time.
  const auto [mirrw, mirrw_pages] = all_pages<Execution>([&](std::uint64_t cursor) {
    return executions(books.database, github, "MIRRW", {.cursor = cursor}, 64);
  });
  EXPECT_EQ(mirrw.size(), static_cast<std::size_t>(std::ranges::count(
                              expected, std::string("MIRRW"), &Execution::symbol)));
  const Window window{.from_time = kStart + (2 * kSecond), .to_time = kStart + (4 * kSecond)};
  const Page<Execution> two_seconds = executions(books.database, github, "", window, 64).value();
  EXPECT_EQ(two_seconds.rows.size(),
            static_cast<std::size_t>(std::ranges::count_if(expected, [&](const Execution& e) {
              return e.time >= window.from_time && e.time < window.to_time;
            })));
  // The stranger's are its own; a cursor that names no report gives nothing.
  EXPECT_EQ(executions(books.database, stranger, "", {}, 64).value().rows.size(), 30U);
  EXPECT_THAT(executions(books.database, github, "", {.cursor = 999}, 64).value().rows, IsEmpty());
}

TEST(History, OrderStatusIsTheLastReportThatChangedEachOrder) {
  Books books;
  const std::int64_t account = 42;
  // Order 1 rests; order 2 is partly filled; order 3 is filled; order 4 is cancelled.
  books.report(1, account, 1, code::kOrderAccepted, kStart);
  books.report(1, account, 2, code::kOrderAccepted, kStart);
  const Execution partly = books.report(1, account, 2, code::kTrade, kStart + 1, 1);
  books.report(1, account, 3, code::kOrderAccepted, kStart);
  const Execution filled = books.report(1, account, 3, code::kTrade, kStart + 2, 2);
  books.report(1, account, 4, code::kOrderAccepted, kStart);
  const Execution cancelled = books.report(1, account, 4, code::kCanceled, kStart + 3, 4);
  // A cancel that was refused is about order 1 and changes nothing of it.
  books.report(1, account, 1, kCancelRejected, kStart + 4);
  books.report(1, 77, 5, code::kOrderAccepted, kStart);

  const Page<Execution> open = order_status(books.database, account, true, 0, 64).value();
  ASSERT_EQ(open.rows.size(), 2U);
  EXPECT_EQ(open.rows[0].order_id, 1);
  EXPECT_EQ(open.rows[0].exec_type, code::kOrderAccepted);
  EXPECT_EQ(open.rows[1], partly);
  EXPECT_EQ(open.next_cursor, 0U);

  const auto [all, pages] = all_pages<Execution>([&](std::uint64_t cursor) {
    return order_status(books.database, account, false, cursor, 3);
  });
  EXPECT_EQ(pages, 2);
  ASSERT_EQ(all.size(), 4U);
  EXPECT_EQ(all[2], filled);
  EXPECT_EQ(all[3], cancelled);
  EXPECT_THAT(order_status(books.database, 5, true, 0, 64).value().rows, IsEmpty());
}

// § Matching engine: what an engine asks for whose journal is lost.
TEST(History, AMarketsOpenOrdersAreThoseOfEveryAccountUnderTheGatewayThatHasItNow) {
  Books books;
  constexpr std::int64_t kFirst = std::int64_t{1} << 48;
  constexpr std::int64_t kOther = std::int64_t{2} << 48;
  constexpr std::int64_t kAccepted = 0;
  constexpr std::int64_t kFilled = 2;
  EXPECT_EQ(recorded(books.database, 1).value(), 0U) << "nothing yet";
  for (const auto& [market, account, order, status] :
       std::vector<std::array<std::int64_t, 4>>{{1, 11, kFirst + 1, 0},
                                                {1, 12, kFirst + 2, kFilled},
                                                {1, 12, kFirst + 3, 1},
                                                {2, 11, kOther + 1, 0},
                                                {1, 13, kFirst + 4, 0}}) {
    ASSERT_TRUE(
        books.ledger.apply(books.report(market, account, order, kAccepted, kStart, status)));
  }
  ASSERT_TRUE(books.database.execute(
      "INSERT INTO leases (account_id, gateway_id, expires_at) VALUES (12, 99, 0)"));

  const Page<Execution> all = open_orders(books.database, 1, 0, 64).value();
  ASSERT_EQ(all.rows.size(), 3U);
  EXPECT_EQ(all.next_cursor, 0U);
  EXPECT_EQ(all.rows[0].order_id, kFirst + 1);
  EXPECT_EQ(all.rows[0].gateway_id, 7) << "nobody holds the account: the gateway it came from";
  EXPECT_EQ(all.rows[1].order_id, kFirst + 3);
  EXPECT_EQ(all.rows[1].gateway_id, 99) << "the gateway that holds it";
  EXPECT_EQ(all.rows[2].account_id, 13);
  const Page<Execution> page = open_orders(books.database, 1, 0, 2).value();
  ASSERT_EQ(page.rows.size(), 2U);
  const Page<Execution> rest = open_orders(books.database, 1, page.next_cursor, 2).value();
  ASSERT_EQ(rest.rows.size(), 1U);
  EXPECT_EQ(rest.rows[0].order_id, kFirst + 4);

  EXPECT_EQ(recorded(books.database, 1).value(), 4U);
  EXPECT_EQ(recorded(books.database, 2).value(), 1U);
  books.print(9, kStart, 480'000);
  EXPECT_EQ(recorded(books.database, 1).value(), 9U) << "market data is numbered too";
}

}  // namespace
}  // namespace dse::data

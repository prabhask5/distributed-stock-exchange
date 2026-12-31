#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/credentials.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/leases.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/retention.hpp"
#include "dse/data/seed.hpp"
#include "dse/data/store.hpp"
#include "support.hpp"

// § Data service, "Copies": a database that makes the commits of another is the same as that one.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kStart = 1'800'000'000'000'000'000;

/// Everything in the database but when its migrations were applied.
std::map<std::string, std::vector<std::string>> everything(Store& store) {
  return store.read([](Database& database) {
    std::map<std::string, std::vector<std::string>> all;
    auto tables = database.prepare(
        "SELECT name, (SELECT group_concat(name) FROM pragma_table_info(m.name)) FROM sqlite_master"
        " m WHERE type = 'table' AND name != 'schema_version' ORDER BY name");
    EXPECT_TRUE(tables.has_value());
    while (tables->step().value_or(false)) {
      const std::string name = tables->text(0);
      std::string columns = tables->text(1);
      std::string row = "quote(";
      for (const char c : columns) {
        row += c == ',' ? std::string(") || ',' || quote(") : std::string(1, c);
      }
      auto rows = database.prepare(std::format("SELECT {}) FROM {} ORDER BY 1", row, name));
      EXPECT_TRUE(rows.has_value()) << rows.error();
      while (rows->step().value_or(false)) {
        all[name].push_back(rows->text(0));
      }
    }
    return all;
  });
}

std::unique_ptr<Store> opened(const std::filesystem::path& file) {
  auto store = Store::open(file, {.kept_commits = std::size_t{64} << 20U});
  EXPECT_TRUE(store.has_value()) << store.error();
  return std::move(*store);
}

void well(const std::expected<void, std::string>& done) {
  EXPECT_TRUE(done.has_value()) << done.error();
}

/// Everything the service writes, at random.
class Work {
 public:
  explicit Work(std::uint64_t seed) : random_(seed) {}

  void some(Store& store, int steps) {
    for (int step = 0; step < steps; ++step) {
      now_ += static_cast<std::int64_t>(draw(3'000'000'000));
      switch (draw(12)) {
        case 0:
          well(store.write_for_good([&](Database& database) {
            return change_account(database,
                                  {.action = AccountAction::create_guest, .request_key = ++key_},
                                  now_)
                .transform(
                    [&](const AccountChanged& made) { accounts_.push_back(made.account_id); });
          }));
          break;
        case 1:
          if (!accounts_.empty()) {
            well(store.write_now([&](Database& database) {
              return lease(database, draw(4) == 0 ? LeaseAction::release : LeaseAction::acquire,
                           any(), 501 + static_cast<std::int64_t>(draw(3)), now_, 501)
                  .transform([](const LeaseAnswer&) {});
            }));
          }
          break;
        case 2:
          if (!accounts_.empty()) {
            well(store.write_for_good([&](Database& database) {
              return change_account(database,
                                    {.action = AccountAction::reset,
                                     .request_key = ++key_,
                                     .account_id = any()},
                                    now_)
                  .transform([](const AccountChanged&) {});
            }));
          }
          break;
        case 3:
          if (accounts_.size() > 1) {
            // A GitHub user, new or known, and a guest that becomes one with it.
            well(store.write_for_good([&](Database& database) -> std::expected<void, std::string> {
              const std::int64_t user = 1 + static_cast<std::int64_t>(draw(4));
              const auto signed_in =
                  change_account(database,
                                 {.action = AccountAction::sign_in_github,
                                  .request_key = ++key_,
                                  .github_id = user,
                                  .github_login = "user-" + std::to_string(user)},
                                 now_);
              if (!signed_in) {
                return std::unexpected(signed_in.error());
              }
              const std::size_t kind = draw(3);
              return change_account(database,
                                    {.action = AccountAction::merge,
                                     .request_key = ++key_,
                                     .account_id = any(),
                                     .other_account_id = signed_in->account_id,
                                     .keep = kind == 0   ? MergeKeep::github
                                             : kind == 1 ? MergeKeep::both
                                                         : MergeKeep::guest},
                                    now_)
                  .transform([](const AccountChanged&) {});
            }));
          }
          break;
        case 4:
          store.write(
              [now = now_](Database& database) { return refresh_leaderboard(database, now); });
          break;
        case 5:
          store.write([now = now_](Database& database) {
            return prune(database, now + (400 * kDay),
                         {.guest_idle = kDay, .history = kDay, .prints = kDay})
                .transform([](const Pruned&) {});
          });
          store.flush();
          store.read([&](Database& database) {
            accounts_.clear();
            auto left = database.prepare("SELECT account_id FROM accounts WHERE closed_at IS NULL");
            while (left->step().value_or(false)) {
              accounts_.push_back(left->integer(0));
            }
          });
          break;
        default:
          // Fills, between any two.
          for (std::size_t more = draw(8); more > 0 && accounts_.size() > 1; --more) {
            trade(store, any(), any());
          }
          break;
      }
    }
    store.flush();
  }

 private:
  std::size_t draw(std::size_t below) {
    return std::uniform_int_distribution<std::size_t>(0, below - 1)(random_);
  }
  std::int64_t any() { return accounts_[draw(accounts_.size())]; }

  void trade(Store& store, std::int64_t buyer, std::int64_t seller) {
    const auto price = 10'000 * static_cast<std::int64_t>(20 + draw(20));
    const auto quantity = static_cast<std::int64_t>(1 + draw(50));
    ++trade_;
    for (const bool buys : {true, false}) {
      Execution fill;
      fill.market_id = 1;
      fill.report_seq = ++report_;
      fill.stream_seq = report_;
      fill.time = now_;
      fill.account_id = buys ? buyer : seller;
      fill.client_order_id = report_;
      fill.order_id = report_;
      fill.exec_id = report_;
      fill.exec_type = 1;
      fill.symbol = "QUILO";
      fill.side = buys ? 0 : 1;
      fill.order_status = 2;
      fill.price = price;
      fill.quantity = quantity;
      fill.last_price = price;
      fill.last_quantity = quantity;
      fill.trade_id = trade_;
      store.write([fill](Database& database) -> std::expected<void, std::string> {
        auto ledger = Ledger::on(database);
        if (!ledger) {
          return std::unexpected(ledger.error());
        }
        return ledger->apply(fill).transform([](bool) {});
      });
    }
  }

  std::mt19937_64 random_;
  std::int64_t now_ = kStart;
  std::uint64_t key_ = 0;
  std::int64_t report_ = 0;
  std::int64_t trade_ = 0;
  std::vector<std::int64_t> accounts_;
};

void follow(Store& leader, Store& copy) {
  while (copy.point().seq < leader.point().seq) {
    const auto next = leader.commits_after(copy.point().seq, 100'000, 1'000);
    ASSERT_FALSE(next.empty());
    for (const Commit& commit : next) {
      const auto made = copy.make(commit);
      ASSERT_TRUE(made.has_value()) << made.error();
    }
  }
}

TEST(StoreCopy, EveryTableHasAKeyWithoutWhichItsRowsWouldNotReachTheCopies) {
  const Scratch scratch;
  const auto store = opened(scratch.file("one.db"));
  const std::string without = store->read([](Database& database) {
    auto rows = database.prepare(
        "SELECT group_concat(name) FROM sqlite_master m WHERE type = 'table'"
        " AND name NOT LIKE 'sqlite_%' AND NOT EXISTS"
        " (SELECT 1 FROM pragma_table_info(m.name) WHERE pk > 0)");
    EXPECT_TRUE(rows.has_value() && rows->step().value_or(false));
    return std::string(rows->text(0));
  });
  EXPECT_EQ(without, "");
}

// SQLite keeps the pages that a commit changes as they were, some of them in memory and more in a
// file. Told to keep 16 MB in memory it could not write the rest to the file, and said that the
// disk was full: a copy that was sent such a commit ended, and ended again each time it had
// started.
TEST(StoreCopy, ACommitThatChangesMuchOfALargeDatabaseIsMadeInACopyToo) {
  const Scratch scratch;
  const auto leader = opened(scratch.directory() / "leader.db");
  const auto copy = opened(scratch.directory() / "copy.db");
  well(leader->begin_term(1, kStart));
  // Some 26 MB in the table and its index.
  well(leader->write_now([](Database& database) {
    return database.execute(
        "WITH RECURSIVE n (i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 300000)"
        " INSERT INTO trades (market_id, trade_id, symbol, time, price, quantity, aggressor,"
        " condition) SELECT 1, i, 'QUILO', i * 7919 % 300007, 480000, 100, 0, 0 FROM n");
  }));
  follow(*leader, *copy);
  // One row on every page.
  well(leader->write_now([](Database& database) {
    return database.execute("DELETE FROM trades WHERE trade_id % 20 = 0");
  }));
  follow(*leader, *copy);
  EXPECT_EQ(copy->point(), leader->point());
  EXPECT_FALSE(copy->broken());
  // And one that the leader itself may have to take back in the middle.
  well(leader->write_now([](Database& database) {
    return database.execute("UPDATE trades SET trade_id = -trade_id, quantity = quantity + 1");
  }));
  follow(*leader, *copy);
  EXPECT_EQ(copy->point(), leader->point());
  EXPECT_FALSE(copy->broken());
}

TEST(StoreCopy, ACopyThatMakesEveryCommitIsTheSameDatabase) {
  for (std::uint64_t seed = 1; seed <= 6; ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    const Scratch scratch;
    const auto leader = opened(scratch.file("leader.db"));
    const auto copy = opened(scratch.file("copy.db"));
    ASSERT_TRUE(leader->begin_term(77, kStart).has_value());
    EXPECT_EQ(leader->point(), (Point{.term = 1, .leader = 77, .seq = 1}));
    Work work(seed);
    for (int round = 0; round < 8; ++round) {
      work.some(*leader, 40);
      follow(*leader, *copy);
      ASSERT_EQ(copy->point(), leader->point());
      ASSERT_EQ(everything(*copy), everything(*leader));
      EXPECT_TRUE(leader->has_been(copy->point()));
    }
    EXPECT_GT(leader->point().seq, 100);
  }
}

}  // namespace
}  // namespace dse::data

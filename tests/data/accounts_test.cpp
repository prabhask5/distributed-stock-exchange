#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <format>

#include <random>
#include <regex>
#include <set>

#include "dse/data/accounts.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/migrations.hpp"
#include "support.hpp"

// § Data service, accounts: guests, GitHub sign-in, reset and merge. Whatever is
// done to an account, its cash and positions stay what its starting balance,
// its trades and its adjustments give, which `rebuild` checks.

namespace dse::data {
namespace {

using test::Scratch;
using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::int64_t kDollar = 10'000;
constexpr std::int64_t kBuy = 0;
constexpr std::int64_t kSell = 1;
constexpr std::int64_t kNow = 1'800'000'000'000'000'000;

struct Books {
  Books() : database(migrated(scratch)), ledger(std::move(Ledger::on(database).value())) {}

  [[nodiscard]] static Database migrated(const Scratch& scratch) {
    Database made = std::move(Database::open(scratch.file()).value());
    EXPECT_TRUE(migrate(made, built_in_migrations(), 0).has_value());
    return made;
  }

  /// Makes the change with the next key, at the next moment.
  AccountChanged change(AccountChange asked) {
    if (asked.request_key == 0) {
      asked.request_key = ++key;
    }
    const auto changed = change_account(database, asked, kNow + ++moment);
    EXPECT_TRUE(changed.has_value()) << changed.error();
    return changed.value_or(AccountChanged{});
  }

  std::int64_t guest() { return change({.action = AccountAction::create_guest}).account_id; }

  AccountChanged sign_in(std::int64_t github_id, const std::string& login,
                         std::int64_t guest_id = 0) {
    return change({.action = AccountAction::sign_in_github,
                   .account_id = guest_id,
                   .github_id = github_id,
                   .github_login = login});
  }

  AccountChanged merge(std::int64_t guest_id, std::int64_t github_id, MergeKeep keep) {
    return change({.action = AccountAction::merge,
                   .account_id = guest_id,
                   .other_account_id = github_id,
                   .keep = keep});
  }

  /// The account buys or sells `quantity` of `symbol` at `dollars`.
  void trade(std::int64_t account, std::int64_t side, const std::string& symbol,
             std::int64_t quantity, std::int64_t dollars) {
    Execution e;
    e.market_id = 1;
    e.report_seq = ++report_seq;
    e.market_seq = report_seq;
    e.stream_seq = report_seq;
    e.time = kNow;
    e.account_id = account;
    e.order_id = report_seq;
    e.exec_id = report_seq;
    e.exec_type = code::kTrade;
    e.symbol = symbol;
    e.side = side;
    e.quantity = quantity;
    e.last_quantity = quantity;
    e.last_price = dollars * kDollar;
    e.cumulative_quantity = quantity;
    e.trade_id = report_seq;
    ASSERT_EQ(ledger.apply(e), true);
  }

  [[nodiscard]] Account account(std::int64_t account_id) {
    const auto found = find_account(database, account_id);
    if (!found.has_value() || !found->has_value()) {
      ADD_FAILURE() << "no account " << account_id;
      return {};
    }
    return found->value_or(Account{});
  }
  [[nodiscard]] std::int64_t cash(std::int64_t account) {
    return cash_of(database, account).value_or(-1);
  }
  [[nodiscard]] std::vector<Position> positions(std::int64_t account) {
    return positions_of(database, account).value();
  }
  [[nodiscard]] std::int64_t number(const std::string& sql) {
    auto rows = database.prepare(sql);
    EXPECT_EQ(rows->step(), true) << sql;
    return rows->integer(0);
  }
  /// The books are what the accounts, the executions and the adjustments give.
  [[nodiscard]] bool consistent() { return ledger_is_consistent(database).value_or(false); }

  Scratch scratch;
  Database database;
  Ledger ledger;
  std::uint64_t key = 0;
  std::int64_t moment = 0;
  std::int64_t report_seq = 0;
};

TEST(Accounts, AnAccountThatOnlyALostLeaderKnewKeepsItsNumberToItself) {
  Books books;
  const auto term = [&](std::int64_t number) {
    ASSERT_TRUE(books.database.execute(
        std::format("INSERT INTO terms (term, leader, began, at) VALUES ({}, 7, 1, 1)", number)));
  };
  term(3);
  const std::int64_t known = books.guest();
  EXPECT_EQ(known, kFirstAccountId + (3 * kAccountsOfATerm));
  EXPECT_EQ(books.guest(), known + 1);
  // The leader made one more, was lost with its disk, and what the account did is recorded here.
  Execution fill;
  fill.market_id = 1;
  fill.report_seq = 1;
  fill.account_id = known + 2;
  fill.order_id = 5;
  fill.exec_type = code::kTrade;
  fill.symbol = "QUILO";
  fill.last_quantity = 10;
  fill.last_price = 48 * kDollar;
  fill.trade_id = 1;
  ASSERT_TRUE(books.ledger.apply(fill));
  term(4);
  const std::int64_t next = books.guest();
  EXPECT_EQ(next, kFirstAccountId + (4 * kAccountsOfATerm));
  EXPECT_EQ(cash_of(books.database, next), 100'000 * kDollar);
}

TEST(Accounts, AGuestStartsWithTheStartingBalanceAndAGeneratedName) {
  Books books;
  const std::int64_t first = books.guest();
  const std::int64_t second = books.guest();
  EXPECT_EQ(first, kFirstAccountId);
  EXPECT_EQ(second, kFirstAccountId + 1);

  const auto account = books.account(first);
  EXPECT_EQ(account.kind, "guest");
  EXPECT_EQ(account.starting_balance, 100'000 * kDollar);
  EXPECT_EQ(account.created_at, kNow + 1);
  EXPECT_TRUE(std::regex_match(account.display_name, std::regex("[a-z]+-[a-z]+-[0-9]{4}")))
      << account.display_name;
  EXPECT_EQ(books.cash(first), 100'000 * kDollar);
  EXPECT_THAT(books.positions(first), IsEmpty());
  EXPECT_TRUE(books.consistent());
}

TEST(Accounts, GuestNamesAreManyAndTheSameForTheSameNumber) {
  std::set<std::string> names;
  for (std::uint64_t from = 1; from <= 2000; ++from) {
    names.insert(guest_name(from));
  }
  EXPECT_GT(names.size(), 1990U);
  EXPECT_EQ(guest_name(77), guest_name(77));
}

TEST(Accounts, TheSameKeyAgainIsTheSameChangeAndIsNotMadeTwice) {
  Books books;
  const AccountChanged first =
      books.change({.action = AccountAction::create_guest, .request_key = 900});
  const AccountChanged again =
      books.change({.action = AccountAction::create_guest, .request_key = 900});
  EXPECT_EQ(again, first);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM accounts"), 1);

  // A reset asked twice with one key takes the account back once.
  books.trade(first.account_id, kBuy, "QUILO", 10, 50);
  const AccountChange reset{
      .action = AccountAction::reset, .request_key = 901, .account_id = first.account_id};
  EXPECT_EQ(books.change(reset).status, ChangeStatus::done);
  books.trade(first.account_id, kBuy, "QUILO", 5, 50);
  EXPECT_EQ(books.change(reset).status, ChangeStatus::done);
  EXPECT_THAT(books.positions(first.account_id), ElementsAre(Position{"QUILO", 5, 250 * kDollar}))
      << "the five bought since, at what they cost; what the reset took cost nothing any more";
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM account_events"), 1);

  // A key is one change's: used for another, it is refused; and there is no key 0.
  EXPECT_EQ(books.change({.action = AccountAction::create_guest, .request_key = 901}).status,
            ChangeStatus::invalid);
  const auto no_key = change_account(books.database, {.action = AccountAction::create_guest}, kNow);
  ASSERT_TRUE(no_key.has_value());
  EXPECT_EQ(no_key->status, ChangeStatus::invalid);
}

// A request that arrives a second time long after the first (§ Messaging) must
// not do then what it could not do before.
TEST(Accounts, AChangeThatWasRefusedIsRefusedAgainThoughItCouldBeMadeNow) {
  Books books;
  const std::int64_t guest = books.guest();
  const std::int64_t other = books.guest();
  // A merge into an account that is still a guest: refused.
  const AccountChange merge{.action = AccountAction::merge,
                            .request_key = 700,
                            .account_id = guest,
                            .other_account_id = other,
                            .keep = MergeKeep::both};
  ASSERT_EQ(books.change(merge).status, ChangeStatus::invalid);
  // The other signs in with GitHub: the same merge asked anew would now be made.
  ASSERT_EQ(books.sign_in(583231, "octocat", other).account_id, other);
  EXPECT_EQ(books.change(merge).status, ChangeStatus::invalid) << "the old request, again";
  EXPECT_EQ(books.account(guest).kind, "guest");
  EXPECT_EQ(books.cash(guest), 100'000 * kDollar);
  AccountChange anew = merge;
  anew.request_key = 701;
  EXPECT_EQ(books.change(anew).status, ChangeStatus::done);

  // The same for an account that was not there when it was asked for.
  const AccountChange reset{
      .action = AccountAction::reset, .request_key = 702, .account_id = kFirstAccountId + 2};
  ASSERT_EQ(books.change(reset).status, ChangeStatus::not_found);
  ASSERT_EQ(books.guest(), kFirstAccountId + 2);
  EXPECT_EQ(books.change(reset).status, ChangeStatus::not_found);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM account_events WHERE kind = 0"), 0);
}

TEST(Accounts, ResetTakesTheAccountBackToItsStartingBalanceWithNoPositions) {
  Books books;
  const std::int64_t account = books.guest();
  books.trade(account, kBuy, "QUILO", 100, 48);
  books.trade(account, kSell, "MIRRW", 30, 35);
  ASSERT_EQ(books.cash(account), (100'000 - 4'800 + 1'050) * kDollar);

  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = account}),
            (AccountChanged{.account_id = account}));
  EXPECT_EQ(books.cash(account), 100'000 * kDollar);
  EXPECT_THAT(books.positions(account), IsEmpty());
  EXPECT_TRUE(books.consistent()) << "the reset is in the books as adjustments";
  // The trades are still there: history is not undone.
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM executions"), 2);

  // Trading goes on from the starting balance, and a second reset works the same.
  books.trade(account, kBuy, "QUILO", 1, 50);
  EXPECT_EQ(books.cash(account), (100'000 - 50) * kDollar);
  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = account}).status,
            ChangeStatus::done);
  EXPECT_EQ(books.cash(account), 100'000 * kDollar);
  EXPECT_TRUE(books.consistent());

  const auto events = unpublished_events(books.database).value();
  EXPECT_THAT(
      events,
      ElementsAre(
          AccountEventRow{.account_id = account, .event_seq = 1, .kind = event_kind::kReset},
          AccountEventRow{.account_id = account, .event_seq = 2, .kind = event_kind::kReset}));
  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = 5}).status,
            ChangeStatus::not_found);
}

TEST(Accounts, AGuestWhoSignsInWithGitHubForTheFirstTimeKeepsTheAccount) {
  Books books;
  const std::int64_t guest = books.guest();
  books.trade(guest, kBuy, "QUILO", 100, 48);

  const AccountChanged signed_in = books.sign_in(583231, "octocat", guest);
  EXPECT_EQ(signed_in, (AccountChanged{.account_id = guest, .existed = false}));
  const auto account = books.account(guest);
  EXPECT_EQ(account.kind, "github");
  EXPECT_EQ(account.github_id, 583231);
  EXPECT_EQ(account.github_login, "octocat");
  EXPECT_EQ(account.display_name, "octocat");
  // Same id, so the same cash, positions, orders and history.
  EXPECT_EQ(books.cash(guest), (100'000 - 4'800) * kDollar);
  EXPECT_THAT(books.positions(guest), ElementsAre(Position{"QUILO", 100, 4'800 * kDollar}));
  EXPECT_TRUE(books.consistent());
}

TEST(Accounts, AGitHubUserHasOneAccountWhereverTheySignIn) {
  Books books;
  const AccountChanged first = books.sign_in(583231, "octocat");
  EXPECT_FALSE(first.existed);
  EXPECT_EQ(books.cash(first.account_id), 100'000 * kDollar);

  // Again, on another device with a guest account: theirs is found, the guest
  // is left as it is, and the asker is told so that it can offer the merge.
  const std::int64_t guest = books.guest();
  const AccountChanged again = books.sign_in(583231, "octocat-renamed", guest);
  EXPECT_EQ(again, (AccountChanged{.account_id = first.account_id, .existed = true}));
  EXPECT_EQ(books.account(guest).kind, "guest");
  EXPECT_EQ(books.account(first.account_id).display_name, "octocat-renamed");
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM accounts"), 2);

  // What is not a GitHub user, or not a guest to make theirs, is refused.
  EXPECT_EQ(books.sign_in(0, "octocat").status, ChangeStatus::invalid);
  EXPECT_EQ(books.sign_in(7, "not a login").status, ChangeStatus::invalid);
  EXPECT_EQ(books.sign_in(7, "").status, ChangeStatus::invalid);
  EXPECT_EQ(books.sign_in(7, "hubot", 12345).status, ChangeStatus::not_found);
  EXPECT_EQ(books.sign_in(7, "hubot", first.account_id).status, ChangeStatus::invalid);
}

/// A guest and a GitHub account that have both traded.
struct TwoAccounts : Books {
  TwoAccounts() : github(sign_in(583231, "octocat").account_id), guest(Books::guest()) {
    trade(github, kBuy, "QUILO", 100, 48);
    trade(github, kBuy, "MIRRW", 10, 35);
    trade(guest, kBuy, "QUILO", 20, 50);
    trade(guest, kSell, "MIRRW", 10, 36);
    trade(guest, kBuy, "ZEPHA", 5, 100);
  }
  std::int64_t github;
  std::int64_t guest;
};

TEST(Accounts, MergingBothGivesTheGitHubAccountWhatBothHad) {
  TwoAccounts books;
  const std::int64_t github_cash = books.cash(books.github);
  const std::int64_t guest_cash = books.cash(books.guest);

  EXPECT_EQ(books.merge(books.guest, books.github, MergeKeep::both),
            (AccountChanged{.account_id = books.github, .existed = true}));
  EXPECT_EQ(books.cash(books.github), github_cash + guest_cash);
  // 10 MIRRW bought and 10 sold come to nothing, which is no position. What the guest's
  // shares cost comes with them: 100 at $48 and 20 at $50.
  EXPECT_THAT(books.positions(books.github), ElementsAre(Position{"QUILO", 120, 5'800 * kDollar},
                                                         Position{"ZEPHA", 5, 500 * kDollar}));
  EXPECT_THAT(books.positions(books.guest), IsEmpty());
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM balances WHERE account_id = " +
                         std::to_string(books.guest)),
            0)
      << "the guest has no balance of its own any more";
  EXPECT_TRUE(books.consistent());

  // What the guest's open orders still trade is the GitHub account's.
  books.trade(books.guest, kSell, "ZEPHA", 5, 110);
  EXPECT_EQ(books.cash(books.github), github_cash + guest_cash + (550 * kDollar));
  EXPECT_THAT(books.positions(books.github), ElementsAre(Position{"QUILO", 120, 5'800 * kDollar}));
  EXPECT_TRUE(books.consistent());

  // A reset is to what both started with.
  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = books.github}).status,
            ChangeStatus::done);
  EXPECT_EQ(books.cash(books.github), 200'000 * kDollar);
  EXPECT_TRUE(books.consistent());

  // The guest is nobody's any more.
  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = books.guest}).status,
            ChangeStatus::not_found);
  EXPECT_EQ(books.merge(books.guest, books.github, MergeKeep::both).status,
            ChangeStatus::not_found);
}

TEST(Accounts, MergingToKeepTheGuestPutsWhatItHasInPlaceOfTheGitHubAccounts) {
  TwoAccounts books;
  const std::int64_t guest_cash = books.cash(books.guest);
  const std::vector<Position> guest_positions = books.positions(books.guest);

  EXPECT_EQ(books.merge(books.guest, books.github, MergeKeep::guest).status, ChangeStatus::done);
  EXPECT_EQ(books.cash(books.github), guest_cash);
  EXPECT_EQ(books.positions(books.github), guest_positions);
  EXPECT_TRUE(books.consistent());

  const auto events = unpublished_events(books.database).value();
  EXPECT_THAT(events, ElementsAre(AccountEventRow{.account_id = books.github,
                                                  .event_seq = 1,
                                                  .kind = event_kind::kChanged,
                                                  .other_account_id = books.guest},
                                  AccountEventRow{.account_id = books.guest,
                                                  .event_seq = 1,
                                                  .kind = event_kind::kMerged,
                                                  .other_account_id = books.github}));
}

TEST(Accounts, MergingToKeepTheGitHubAccountClosesTheGuest) {
  TwoAccounts books;
  const std::int64_t github_cash = books.cash(books.github);
  const std::int64_t guest_cash = books.cash(books.guest);

  EXPECT_EQ(books.merge(books.guest, books.github, MergeKeep::github).status, ChangeStatus::done);
  EXPECT_EQ(books.cash(books.github), github_cash);
  EXPECT_THAT(books.positions(books.github), ElementsAre(Position{"MIRRW", 10, 350 * kDollar},
                                                         Position{"QUILO", 100, 4'800 * kDollar}));
  // What it had stays in the books under its own id; nobody can use it.
  EXPECT_EQ(books.cash(books.guest), guest_cash);
  EXPECT_TRUE(books.consistent());
  EXPECT_EQ(books.change({.action = AccountAction::reset, .account_id = books.guest}).status,
            ChangeStatus::not_found);
  EXPECT_EQ(books.sign_in(99, "hubot", books.guest).status, ChangeStatus::not_found);

  const auto events = unpublished_events(books.database).value();
  EXPECT_THAT(events, ElementsAre(AccountEventRow{.account_id = books.guest,
                                                  .event_seq = 1,
                                                  .kind = event_kind::kMerged,
                                                  .other_account_id = books.github}));
}

TEST(Accounts, OnlyAGuestIsMergedAndOnlyIntoAGitHubAccount) {
  TwoAccounts books;
  const std::int64_t other_guest = books.guest;
  const std::int64_t another = books.Books::guest();
  EXPECT_EQ(books.merge(other_guest, another, MergeKeep::both).status, ChangeStatus::invalid);
  EXPECT_EQ(books.merge(books.github, books.github, MergeKeep::both).status, ChangeStatus::invalid);
  EXPECT_EQ(books.merge(other_guest, 12345, MergeKeep::both).status, ChangeStatus::not_found);
  EXPECT_EQ(books.merge(12345, books.github, MergeKeep::both).status, ChangeStatus::not_found);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM account_events"), 0);
  EXPECT_TRUE(books.consistent());
}

TEST(Accounts, AnEventIsPublishedOnce) {
  Books books;
  const std::int64_t account = books.guest();
  ASSERT_EQ(books.change({.action = AccountAction::reset, .account_id = account}).status,
            ChangeStatus::done);
  const auto events = unpublished_events(books.database).value();
  ASSERT_EQ(events.size(), 1U);
  ASSERT_TRUE(mark_published(books.database, events[0]));
  EXPECT_THAT(unpublished_events(books.database).value(), IsEmpty());
}

// Whatever is done in whatever order, the books stay what the accounts, the
// executions and the adjustments give, and a rebuild changes nothing.
TEST(Accounts, RandomTradingResetsAndMergesKeepTheBooksConsistent) {
  Books books;
  std::mt19937 random(31);
  const std::array<std::string, 3> symbols{"QUILO", "MIRRW", "ZEPHA"};
  std::vector<std::int64_t> guests;
  std::vector<std::int64_t> githubs;
  // Guests that were merged still have orders that trade.
  std::vector<std::int64_t> merged;
  for (int step = 0; step < 1500; ++step) {
    const auto pick = [&](const std::vector<std::int64_t>& from) {
      return from[random() % from.size()];
    };
    switch (random() % 10) {
      case 0:
        guests.push_back(books.guest());
        break;
      case 1:
        githubs.push_back(books.sign_in(1000 + step, "user-" + std::to_string(step)).account_id);
        break;
      case 2:
        if (!guests.empty() && !githubs.empty()) {
          const std::size_t which = random() % guests.size();
          const auto keep = static_cast<MergeKeep>(random() % 3);
          ASSERT_EQ(books.merge(guests[which], pick(githubs), keep).status, ChangeStatus::done);
          if (keep != MergeKeep::github) {
            merged.push_back(guests[which]);
          }
          guests.erase(guests.begin() + static_cast<std::ptrdiff_t>(which));
        }
        break;
      case 3:
        if (!githubs.empty()) {
          ASSERT_EQ(
              books.change({.action = AccountAction::reset, .account_id = pick(githubs)}).status,
              ChangeStatus::done);
        }
        break;
      default: {
        std::vector<std::int64_t> traders = guests;
        traders.insert(traders.end(), githubs.begin(), githubs.end());
        traders.insert(traders.end(), merged.begin(), merged.end());
        if (!traders.empty()) {
          books.trade(pick(traders), static_cast<std::int64_t>(random() % 2),
                      symbols[random() % symbols.size()],
                      static_cast<std::int64_t>(1 + (random() % 50)),
                      static_cast<std::int64_t>(10 + (random() % 90)));
        }
        break;
      }
    }
    if (step % 100 == 99) {
      ASSERT_TRUE(books.consistent()) << "after step " << step;
    }
  }
  ASSERT_TRUE(books.consistent());
  EXPECT_GT(merged.size(), 5U);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM balances b JOIN accounts a USING (account_id)"
                         " WHERE a.merged_into IS NOT NULL"),
            0)
      << "a merged account has no balance of its own";
  const std::int64_t cash_before = books.number("SELECT SUM(cash) FROM balances");
  ASSERT_TRUE(rebuild(books.database));
  EXPECT_EQ(books.number("SELECT SUM(cash) FROM balances"), cash_before);
  EXPECT_TRUE(books.consistent());
}

// § Market rules: what an order of the account does about meeting the account's own, when it does
// not say.
TEST(Accounts, AnAccountsSelfTradeSettingIsOneOfTheFourModesAndItsGatewayIsToldOfIt) {
  Books books;
  const std::int64_t guest = books.guest();
  EXPECT_EQ(books.account(guest).self_trade_prevention, 1) << "cancel the newer one, until chosen";
  const auto set = [&](std::int64_t account, std::int64_t mode) {
    return books
        .change({.action = AccountAction::set_self_trade_prevention,
                 .account_id = account,
                 .self_trade_prevention = mode})
        .status;
  };
  EXPECT_EQ(set(guest, 3), ChangeStatus::done);
  EXPECT_EQ(books.account(guest).self_trade_prevention, 3);
  // "The account's own" is no setting, and neither is a mode there is not.
  EXPECT_EQ(set(guest, 0), ChangeStatus::invalid);
  EXPECT_EQ(set(guest, 5), ChangeStatus::invalid);
  EXPECT_EQ(set(guest, -1), ChangeStatus::invalid);
  EXPECT_EQ(set(guest + 100, 2), ChangeStatus::not_found);
  EXPECT_EQ(books.account(guest).self_trade_prevention, 3);
  // The gateway that holds the account is told, once for the one change that was made.
  const auto events = unpublished_events(books.database).value();
  ASSERT_EQ(events.size(), 1U);
  EXPECT_EQ(events[0].account_id, guest);
  EXPECT_EQ(events[0].kind, event_kind::kChanged);
  // Its cash and positions are what they were.
  EXPECT_EQ(books.cash(guest), 100'000 * kDollar);
  EXPECT_TRUE(books.consistent());
}

}  // namespace
// § Simulator: the simulator's accounts. Made once by name, with a large balance and shares of
// every instrument; asked for again, the same account, credited only for what is new.
TEST(Accounts, ABotIsMadeOnceWithABalanceAndSharesOfEveryInstrument) {
  Books books;
  ASSERT_TRUE(
      books.database
          .execute("INSERT INTO markets (market_id, name, schedule_kind, closed_seconds,"
                   " pre_open_seconds, continuous_seconds, closing_call_seconds,"
                   " closing_cutoff_seconds, max_gtc_days) VALUES (1, 'main', 'compressed',"
                   " 1, 1, 86400, 1, 0, 90);"
                   " INSERT INTO instruments (symbol, market_id, display_name, sector, tier,"
                   " round_lot, reference_price, volatility) VALUES"
                   " ('QUILO', 1, 'FAKE', 'Tech', 1, 100, 482000, 3000),"
                   " ('ZEPHA', 1, 'FAKE', 'Tech', 1, 100, 8725000, 3000)")
          .has_value());
  const AccountChanged made =
      books.change({.action = AccountAction::create_bot, .bot_name = "some-bot"});
  ASSERT_EQ(made.status, ChangeStatus::done);
  EXPECT_FALSE(made.existed);
  const Account bot = books.account(made.account_id);
  EXPECT_EQ(bot.kind, "bot");
  EXPECT_EQ(bot.display_name, "some-bot");
  EXPECT_EQ(books.cash(made.account_id), kBotCash);
  EXPECT_THAT(
      books.positions(made.account_id),
      ElementsAre(
          Position{.symbol = "QUILO", .quantity = kBotShares, .cost = kBotShares * 482'000},
          Position{.symbol = "ZEPHA", .quantity = kBotShares, .cost = kBotShares * 8'725'000}));
  EXPECT_TRUE(books.consistent());

  // It trades; asked for again (a gateway that started again), it is the same account, as it is.
  books.trade(made.account_id, kSell, "QUILO", 300, 48);
  const AccountChanged again =
      books.change({.action = AccountAction::create_bot, .bot_name = "some-bot"});
  EXPECT_EQ(again.account_id, made.account_id);
  EXPECT_TRUE(again.existed);
  EXPECT_EQ(
      books.positions(made.account_id).front(),
      (Position{
          .symbol = "QUILO", .quantity = kBotShares - 300, .cost = (kBotShares - 300) * 482'000}));
  // An instrument listed since is credited then, and only it.
  ASSERT_TRUE(books.database
                  .execute("INSERT INTO instruments (symbol, market_id, display_name, sector, tier,"
                           " round_lot, reference_price, volatility) VALUES ('KORVI', 1, 'FAKE',"
                           " 'Health', 1, 100, 640500, 3000)")
                  .has_value());
  books.change({.action = AccountAction::create_bot, .bot_name = "some-bot"});
  EXPECT_EQ(books.positions(made.account_id).size(), 3U);
  EXPECT_EQ(books.number("SELECT COUNT(*) FROM adjustments WHERE reason = 'credit'"), 3);
  EXPECT_TRUE(books.consistent());

  // Another name is another bot; a name that is none is refused.
  EXPECT_NE(books.change({.action = AccountAction::create_bot, .bot_name = "noise"}).account_id,
            made.account_id);
  for (const char* name : {"", "Maker", "maker 1", "a-name-of-more-than-thirty-two-chars"}) {
    EXPECT_EQ(books.change({.action = AccountAction::create_bot, .bot_name = name}).status,
              ChangeStatus::invalid)
        << name;
  }
}

}  // namespace dse::data

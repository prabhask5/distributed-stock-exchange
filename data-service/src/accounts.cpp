#include "dse/data/accounts.hpp"

#include <algorithm>
#include <array>
#include <format>
#include <optional>
#include <string_view>
#include <utility>

#include "dse/data/fortunes.hpp"
#include "dse/data/ledger.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

constexpr std::array<std::string_view, 32> kAdjectives{
    "amber", "bold",   "brisk", "calm",   "clever", "cosmic", "crisp",   "daring",
    "eager", "fair",   "fleet", "gentle", "glad",   "golden", "hardy",   "keen",
    "kind",  "lively", "lucky", "mellow", "merry",  "nimble", "patient", "proud",
    "quick", "quiet",  "rapid", "steady", "sunny",  "swift",  "witty",   "zesty"};
constexpr std::array<std::string_view, 32> kAnimals{
    "badger", "beaver", "bison", "crane",  "dolphin", "eagle", "falcon", "ferret",
    "finch",  "gecko",  "heron", "ibis",   "jaguar",  "koala", "lemur",  "lynx",
    "marten", "moose",  "newt",  "ocelot", "osprey",  "otter", "panda",  "puffin",
    "quail",  "raven",  "robin", "seal",   "stoat",   "tapir", "walrus", "wombat"};

/// What an account is, as far as a change needs to know.
struct Known {
  std::string kind;
  bool merged = false;
  bool closed = false;
  /// Its own and those of the guests merged into it.
  std::int64_t starting_total = 0;
};

std::expected<std::optional<Known>, std::string> known(Database& database,
                                                       std::int64_t account_id) {
  auto row = database.prepare(
      "SELECT kind, merged_into IS NOT NULL, closed_at IS NOT NULL,"
      " (SELECT SUM(starting_balance) FROM accounts m"
      "  WHERE m.account_id = a.account_id OR m.merged_into = a.account_id)"
      " FROM accounts a WHERE account_id = ?");
  if (!row) {
    return Error(std::move(row.error()));
  }
  row->bind(1, account_id);
  const auto found = row->step();
  if (!found) {
    return Error(found.error());
  }
  if (!*found) {
    return std::nullopt;
  }
  return Known{.kind = row->text(0),
               .merged = row->integer(1) != 0,
               .closed = row->integer(2) != 0,
               .starting_total = row->integer(3)};
}

std::expected<void, std::string> run(Database& database, std::string_view sql,
                                     std::initializer_list<std::int64_t> numbers) {
  auto statement = database.prepare(sql);
  if (!statement) {
    return Error(std::move(statement.error()));
  }
  int parameter = 0;
  for (const std::int64_t number : numbers) {
    statement->bind(++parameter, number);
  }
  return statement->run();
}

/// Tells the gateways: the account's next event.
std::expected<void, std::string> tell(Database& database, std::int64_t account_id,
                                      std::int64_t kind, std::int64_t other_account_id,
                                      std::int64_t gateway_id = 0) {
  if (auto counted =
          run(database, "UPDATE accounts SET event_seq = event_seq + 1 WHERE account_id = ?",
              {account_id});
      !counted) {
    return counted;
  }
  return run(database,
             "INSERT INTO account_events (account_id, event_seq, kind, other_account_id,"
             " gateway_id) SELECT account_id, event_seq, ?2, ?3, ?4 FROM accounts"
             " WHERE account_id = ?1",
             {account_id, kind, other_account_id, gateway_id});
}

/// Takes from the account, as adjustments, everything it has beyond `cash_left`.
std::expected<void, std::string> take_all(Database& database, std::int64_t account_id,
                                          std::int64_t cash_left, std::string_view reason,
                                          std::int64_t now) {
  const auto cash = cash_of(database, account_id);
  const auto positions = positions_of(database, account_id);
  if (!cash || !positions) {
    return Error(!cash ? cash.error() : positions.error());
  }
  auto adjust = database.prepare(
      "INSERT INTO adjustments (account_id, time, reason, cash, symbol, quantity)"
      " VALUES (?, ?, ?, ?, ?, ?)");
  if (!adjust) {
    return Error(std::move(adjust.error()));
  }
  if (*cash != cash_left) {
    adjust->bind(1, account_id).bind(2, now).bind(3, reason).bind(4, cash_left - *cash);
    adjust->bind_null(5).bind(6, std::int64_t{0});
    if (auto written = adjust->run(); !written) {
      return written;
    }
  }
  for (const Position& position : *positions) {
    adjust->bind(1, account_id).bind(2, now).bind(3, reason).bind(4, std::int64_t{0});
    adjust->bind(5, position.symbol).bind(6, -position.quantity);
    if (auto written = adjust->run(); !written) {
      return written;
    }
  }
  if (auto set = run(database,
                     "INSERT INTO balances (account_id, cash) VALUES (?1, ?2)"
                     " ON CONFLICT (account_id) DO UPDATE SET cash = ?2",
                     {account_id, cash_left});
      !set) {
    return set;
  }
  return run(database, "DELETE FROM positions WHERE account_id = ?", {account_id});
}

std::expected<std::int64_t, std::string> insert_account(Database& database, std::string_view kind,
                                                        std::string_view name,
                                                        std::int64_t github_id,
                                                        std::string_view login, std::int64_t now) {
  // Each term of a leading copy has numbers of its own. An account made by a leader that was lost
  // with its disk may be in no copy, and its orders are in the engines all the same: its number
  // must not become another's.
  auto next = database.prepare(
      "SELECT MAX(COALESCE(MAX(account_id) + 1, 0), ?1 + ?2 *"
      " (SELECT COALESCE(MAX(term), 0) FROM terms)) FROM accounts");
  if (!next) {
    return Error(std::move(next.error()));
  }
  next->bind(1, kFirstAccountId).bind(2, kAccountsOfATerm);
  const auto row = next->step();
  if (!row) {
    return Error(row.error());
  }
  const std::int64_t account_id = std::max(next->integer(0), kFirstAccountId);
  auto insert = database.prepare(
      "INSERT INTO accounts (account_id, kind, display_name, github_id, github_login,"
      " starting_balance, created_at, last_seen_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
  if (!insert) {
    return Error(std::move(insert.error()));
  }
  insert->bind(1, account_id).bind(2, kind).bind(3, name);
  if (github_id != 0) {
    insert->bind(4, github_id);
  } else {
    insert->bind_null(4);
  }
  insert->bind(5, login).bind(6, kStartingBalance).bind(7, now).bind(8, now);
  if (auto inserted = insert->run(); !inserted) {
    return Error(std::move(inserted.error()));
  }
  if (auto funded = run(database, "INSERT INTO balances (account_id, cash) VALUES (?, ?)",
                        {account_id, kStartingBalance});
      !funded) {
    return Error(std::move(funded.error()));
  }
  return account_id;
}

/// A GitHub login: 1 to 39 letters, digits and hyphens.
bool is_login(std::string_view login) {
  return !login.empty() && login.size() <= 39 && std::ranges::all_of(login, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
  });
}

std::expected<AccountChanged, std::string> sign_in(Database& database, const AccountChange& change,
                                                   std::int64_t now) {
  if (change.github_id <= 0 || !is_login(change.github_login)) {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  auto theirs =
      database.prepare("SELECT account_id FROM accounts WHERE github_id = ? AND closed_at IS NULL");
  if (!theirs) {
    return Error(std::move(theirs.error()));
  }
  theirs->bind(1, change.github_id);
  const auto found = theirs->step();
  if (!found) {
    return Error(found.error());
  }
  auto renamed = database.prepare(
      "UPDATE accounts SET kind = 'github', github_id = ?2, github_login = ?3,"
      " display_name = ?3, last_seen_at = ?4 WHERE account_id = ?1");
  if (!renamed) {
    return Error(std::move(renamed.error()));
  }
  if (*found) {
    // Their account, under the login they have now.
    const std::int64_t account_id = theirs->integer(0);
    renamed->bind(1, account_id).bind(2, change.github_id).bind(3, change.github_login);
    if (auto done = renamed->bind(4, now).run(); !done) {
      return Error(std::move(done.error()));
    }
    return AccountChanged{.account_id = account_id, .existed = true};
  }
  if (change.account_id == 0) {
    const auto made = insert_account(database, "github", change.github_login, change.github_id,
                                     change.github_login, now);
    if (!made) {
      return Error(made.error());
    }
    return AccountChanged{.account_id = *made};
  }
  // The guest they were becomes their account: same id, same orders, same history.
  const auto looked = known(database, change.account_id);
  if (!looked) {
    return Error(looked.error());
  }
  const std::optional<Known>& guest = *looked;
  if (!guest.has_value() || guest->merged || guest->closed) {
    return AccountChanged{.status = ChangeStatus::not_found};
  }
  if (guest->kind != "guest") {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  renamed->bind(1, change.account_id).bind(2, change.github_id).bind(3, change.github_login);
  if (auto done = renamed->bind(4, now).run(); !done) {
    return Error(std::move(done.error()));
  }
  return AccountChanged{.account_id = change.account_id};
}

std::expected<AccountChanged, std::string> reset(Database& database, const AccountChange& change,
                                                 std::int64_t now) {
  const auto looked = known(database, change.account_id);
  if (!looked) {
    return Error(looked.error());
  }
  const std::optional<Known>& account = *looked;
  if (!account.has_value() || account->merged || account->closed) {
    return AccountChanged{.status = ChangeStatus::not_found};
  }
  if (account->kind == "bot") {
    // What it lost is still what it made in all.
    if (auto kept = went_broke(database, change.account_id, now); !kept) {
      return Error(std::move(kept.error()));
    }
  } else if (auto anew =
                 run(database, "DELETE FROM fortunes WHERE account_id = ?", {change.account_id});
             !anew) {
    return Error(std::move(anew.error()));
  }
  if (auto taken = take_all(database, change.account_id, account->starting_total, "reset", now);
      !taken) {
    return Error(std::move(taken.error()));
  }
  // Its return over the day is measured from here.
  if (auto unmarked =
          run(database, "DELETE FROM equity_marks WHERE account_id = ?", {change.account_id});
      !unmarked) {
    return Error(std::move(unmarked.error()));
  }
  // And so is how it does against the simulated traders.
  if (auto begun =
          run(database, "DELETE FROM firm_results WHERE account_id = ?", {change.account_id});
      !begun) {
    return Error(std::move(begun.error()));
  }
  if (auto told = tell(database, change.account_id, event_kind::kReset, 0); !told) {
    return Error(std::move(told.error()));
  }
  return AccountChanged{.account_id = change.account_id};
}

/// What an order of the account does about meeting the account's own, when it does not say.
std::expected<AccountChanged, std::string> set_self_trade_prevention(Database& database,
                                                                     const AccountChange& change) {
  constexpr std::int64_t kModes = 4;
  if (change.self_trade_prevention < 1 || change.self_trade_prevention > kModes) {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  const auto looked = known(database, change.account_id);
  if (!looked) {
    return Error(looked.error());
  }
  const std::optional<Known>& account = *looked;
  if (!account.has_value() || account->merged || account->closed) {
    return AccountChanged{.status = ChangeStatus::not_found};
  }
  if (auto set =
          run(database, "UPDATE accounts SET self_trade_prevention = ?2 WHERE account_id = ?1",
              {change.account_id, change.self_trade_prevention});
      !set) {
    return Error(std::move(set.error()));
  }
  // The gateway that holds the account loads it again, and with it the setting.
  if (auto told = tell(database, change.account_id, event_kind::kChanged, 0); !told) {
    return Error(std::move(told.error()));
  }
  return AccountChanged{.account_id = change.account_id};
}

std::expected<AccountChanged, std::string> merge(Database& database, const AccountChange& change,
                                                 std::int64_t now) {
  const std::int64_t guest_id = change.account_id;
  const std::int64_t github_id = change.other_account_id;
  const auto looked_guest = known(database, guest_id);
  const auto looked_github = known(database, github_id);
  if (!looked_guest || !looked_github) {
    return Error(!looked_guest ? looked_guest.error() : looked_github.error());
  }
  const std::optional<Known>& guest = *looked_guest;
  const std::optional<Known>& github = *looked_github;
  if (!guest.has_value() || !github.has_value() || guest->merged || guest->closed ||
      github->closed) {
    return AccountChanged{.status = ChangeStatus::not_found};
  }
  if (guest->kind != "guest" || github->kind != "github") {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  if (change.keep == MergeKeep::github) {
    // The guest is given up; what it had stays in the books under its own id.
    if (auto closed = run(database, "UPDATE accounts SET closed_at = ?2 WHERE account_id = ?1",
                          {guest_id, now});
        !closed) {
      return Error(std::move(closed.error()));
    }
  } else {
    if (change.keep == MergeKeep::guest) {
      // In place of its own: the GitHub account is emptied first.
      if (auto emptied = take_all(database, github_id, 0, "merge", now); !emptied) {
        return Error(std::move(emptied.error()));
      }
    }
    // From here the guest's starting balance, trades and adjustments count for
    // the GitHub account, and so does whatever its open orders still trade.
    const auto cash = cash_of(database, guest_id);
    const auto positions = positions_of(database, guest_id);
    if (!cash || !positions) {
      return Error(!cash ? cash.error() : positions.error());
    }
    if (auto moved =
            run(database, "UPDATE accounts SET merged_into = ?2 WHERE account_id = ?1",
                {guest_id, github_id})
                .and_then([&] {
                  return run(database,
                             "INSERT INTO balances (account_id, cash) VALUES (?1, ?2)"
                             " ON CONFLICT (account_id) DO UPDATE SET cash = cash + ?2",
                             {github_id, *cash});
                })
                .and_then([&] {
                  return run(database, "DELETE FROM balances WHERE account_id = ?", {guest_id});
                })
                .and_then([&] {
                  return run(database, "DELETE FROM positions WHERE account_id = ?", {guest_id});
                });
        !moved) {
      return Error(std::move(moved.error()));
    }
    auto add = database.prepare(
        "INSERT INTO positions (account_id, symbol, quantity, cost) VALUES (?1, ?2, ?3, ?4)"
        " ON CONFLICT (account_id, symbol) DO UPDATE SET quantity = quantity + ?3,"
        " cost = cost + ?4");
    auto drop = database.prepare("DELETE FROM positions WHERE account_id = ? AND symbol = ?");
    auto held =
        database.prepare("SELECT quantity FROM positions WHERE account_id = ? AND symbol = ?");
    if (!add || !drop || !held) {
      return Error(!add ? add.error() : !drop ? drop.error() : held.error());
    }
    for (const Position& position : *positions) {
      // A position that comes to nothing is no row: the table has none of 0.
      held->bind(1, github_id).bind(2, position.symbol);
      const auto has = held->step();
      if (!has) {
        return Error(has.error());
      }
      const std::int64_t before = *has ? held->integer(0) : 0;
      held->reset();
      Statement& write = before + position.quantity == 0 ? *drop : *add;
      write.bind(1, github_id).bind(2, position.symbol);
      if (&write == &*add) {
        // What the guest's shares cost comes with them.
        write.bind(3, position.quantity).bind(4, position.cost);
      }
      if (auto written = write.run(); !written) {
        return Error(std::move(written.error()));
      }
    }
    if (auto told = tell(database, github_id, event_kind::kChanged, guest_id); !told) {
      return Error(std::move(told.error()));
    }
  }
  // The guest's trades with the simulated traders are the account's from now on, beside its own or
  // in their place.
  if (change.keep == MergeKeep::guest) {
    if (auto begun = run(database, "DELETE FROM firm_results WHERE account_id = ?", {github_id});
        !begun) {
      return Error(std::move(begun.error()));
    }
  }
  // The GitHub account's return over the day is measured from what it has now.
  if (auto unmarked = run(database, "DELETE FROM equity_marks WHERE account_id IN (?, ?)",
                          {guest_id, github_id});
      !unmarked) {
    return Error(std::move(unmarked.error()));
  }
  if (auto told = tell(database, guest_id, event_kind::kMerged, github_id); !told) {
    return Error(std::move(told.error()));
  }
  return AccountChanged{.account_id = github_id, .existed = true};
}

}  // namespace

std::string guest_name(std::uint64_t from) {
  // Spread first: keys that differ little give names that differ much.
  from *= 0x9E3779B97F4A7C15ULL;
  from ^= from >> 29U;
  return std::format("{}-{}-{:04}", kAdjectives.at(from % kAdjectives.size()),
                     kAnimals.at((from >> 8U) % kAnimals.size()), (from >> 16U) % 10'000);
}

std::expected<std::optional<KeyOutcome>, std::string> key_outcome(Database& database,
                                                                  std::uint64_t key) {
  auto row = database.prepare(
      "SELECT action, account_id, existed, status FROM account_requests WHERE request_key = ?");
  if (!row) {
    return Error(std::move(row.error()));
  }
  const auto seen = row->bind(1, static_cast<std::int64_t>(key)).step();
  if (!seen) {
    return Error(seen.error());
  }
  if (!*seen) {
    return std::nullopt;
  }
  return KeyOutcome{.action = row->integer(0),
                    .account_id = row->integer(1),
                    .existed = row->integer(2) != 0,
                    .status = static_cast<ChangeStatus>(row->integer(3))};
}

std::expected<void, std::string> remember_key(Database& database, std::uint64_t key,
                                              const KeyOutcome& outcome, std::int64_t now) {
  return run(database,
             "INSERT INTO account_requests (request_key, action, account_id, existed, time,"
             " status) VALUES (?, ?, ?, ?, ?, ?)",
             {static_cast<std::int64_t>(key), outcome.action, outcome.account_id,
              std::int64_t{outcome.existed ? 1 : 0}, now,
              std::int64_t{std::to_underlying(outcome.status)}});
}

namespace {

/// A bot's name: 1 to 32 lower-case letters, digits and hyphens.
bool is_bot_name(std::string_view name) {
  constexpr std::size_t kLongest = 32;
  return !name.empty() && name.size() <= kLongest && std::ranges::all_of(name, [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

/// The bot of that name, made the first time: kind `bot`, with what `beginnings_of` gives it, its
/// shares of every instrument as a credit at its reference price. Made again for a name that is
/// there, it is that account (`existed`); an instrument added since is credited then.
std::expected<AccountChanged, std::string> create_bot(Database& database,
                                                      const AccountChange& change,
                                                      std::int64_t now) {
  if (!is_bot_name(change.bot_name)) {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  auto found =
      database.prepare("SELECT account_id FROM accounts WHERE kind = 'bot' AND display_name = ?");
  if (!found) {
    return Error(std::move(found.error()));
  }
  found->bind(1, change.bot_name);
  const auto row = found->step();
  if (!row) {
    return Error(row.error());
  }
  const bool existed = *row;
  const Beginnings begins = beginnings_of(change.bot_name);
  std::int64_t account_id = existed ? found->integer(0) : 0;
  if (!existed) {
    const auto made = insert_account(database, "bot", change.bot_name, 0, "", now);
    if (!made) {
      return Error(made.error());
    }
    account_id = *made;
    if (auto rich = run(database, "UPDATE accounts SET starting_balance = ?2 WHERE account_id = ?1",
                        {account_id, begins.cash});
        !rich) {
      return Error(std::move(rich.error()));
    }
    if (auto cash = run(database, "UPDATE balances SET cash = ?2 WHERE account_id = ?1",
                        {account_id, begins.cash});
        !cash) {
      return Error(std::move(cash.error()));
    }
  }
  if (begins.shares == 0) {
    return AccountChanged{.account_id = account_id, .existed = existed};
  }
  // Shares of each instrument it has never been credited with: the position first, then the
  // credit that says why it is there (what `rebuild` counts it from).
  if (auto held = run(database,
                      "INSERT INTO positions (account_id, symbol, quantity, cost)"
                      " SELECT ?1, i.symbol, ?2, ?2 * i.reference_price FROM instruments i"
                      " WHERE NOT EXISTS (SELECT 1 FROM adjustments j WHERE j.account_id = ?1"
                      "  AND j.reason = 'credit' AND j.symbol = i.symbol)"
                      " AND NOT EXISTS (SELECT 1 FROM companies c WHERE c.symbol = i.symbol"
                      "  AND c.status = 2)"
                      " ON CONFLICT (account_id, symbol) DO UPDATE"
                      " SET quantity = quantity + excluded.quantity, cost = cost + excluded.cost",
                      {account_id, begins.shares});
      !held) {
    return Error(std::move(held.error()));
  }
  if (auto credited =
          run(database,
              "INSERT INTO adjustments (account_id, time, reason, cash, symbol, quantity)"
              " SELECT ?1, ?2, 'credit', 0, i.symbol, ?3 FROM instruments i"
              " WHERE NOT EXISTS (SELECT 1 FROM adjustments j WHERE j.account_id = ?1"
              "  AND j.reason = 'credit' AND j.symbol = i.symbol)"
              " AND NOT EXISTS (SELECT 1 FROM companies c WHERE c.symbol = i.symbol"
              "  AND c.status = 2)",
              {account_id, now, begins.shares});
      !credited) {
    return Error(std::move(credited.error()));
  }
  return AccountChanged{.account_id = account_id, .existed = existed};
}

}  // namespace

std::expected<AccountChanged, std::string> change_account(Database& database,
                                                          const AccountChange& change,
                                                          std::int64_t now) {
  if (change.request_key == 0) {
    return AccountChanged{.status = ChangeStatus::invalid};
  }
  const auto seen = key_outcome(database, change.request_key);
  if (!seen) {
    return Error(seen.error());
  }
  const auto action = std::int64_t{std::to_underlying(change.action)};
  if (const std::optional<KeyOutcome>& before = *seen; before.has_value()) {
    if (before->action != action) {
      return AccountChanged{.status = ChangeStatus::invalid};
    }
    return AccountChanged{
        .status = before->status, .account_id = before->account_id, .existed = before->existed};
  }

  std::expected<AccountChanged, std::string> changed = AccountChanged{};
  switch (change.action) {
    case AccountAction::create_guest: {
      const auto made =
          insert_account(database, "guest", guest_name(change.request_key), 0, "", now);
      changed = made.transform([](std::int64_t id) { return AccountChanged{.account_id = id}; });
      break;
    }
    case AccountAction::sign_in_github:
      changed = sign_in(database, change, now);
      break;
    case AccountAction::reset:
      changed = reset(database, change, now);
      break;
    case AccountAction::merge:
      changed = merge(database, change, now);
      break;
    case AccountAction::set_self_trade_prevention:
      changed = set_self_trade_prevention(database, change);
      break;
    case AccountAction::create_bot:
      changed = create_bot(database, change, now);
      break;
  }
  if (!changed) {
    return changed;
  }
  // Refused or made, it is this key's outcome from now on.
  if (auto remembered = remember_key(database, change.request_key,
                                     {.action = action,
                                      .account_id = changed->account_id,
                                      .existed = changed->existed,
                                      .status = changed->status},
                                     now);
      !remembered) {
    return Error(std::move(remembered.error()));
  }
  return changed;
}

std::expected<void, std::string> tell_gateway(Database& database, std::int64_t account_id,
                                              std::int64_t kind, std::int64_t gateway_id) {
  return tell(database, account_id, kind, 0, gateway_id);
}

std::expected<std::vector<AccountEventRow>, std::string> unpublished_events(Database& database) {
  auto rows = database.prepare(
      "SELECT account_id, event_seq, kind, other_account_id, amount, gateway_id"
      " FROM account_events"
      " WHERE published = 0 ORDER BY account_id, event_seq");
  if (!rows) {
    return Error(std::move(rows.error()));
  }
  std::vector<AccountEventRow> events;
  while (true) {
    const auto more = rows->step();
    if (!more) {
      return Error(more.error());
    }
    if (!*more) {
      return events;
    }
    events.push_back({.account_id = rows->integer(0),
                      .event_seq = rows->integer(1),
                      .kind = rows->integer(2),
                      .other_account_id = rows->integer(3),
                      .amount = rows->integer(4),
                      .gateway_id = rows->integer(5)});
  }
}

std::expected<void, std::string> mark_published(Database& database, const AccountEventRow& event) {
  return run(database,
             "UPDATE account_events SET published = 1 WHERE account_id = ? AND event_seq = ?",
             {event.account_id, event.event_seq});
}

Beginnings beginnings_of(std::string_view bot_name) noexcept {
  constexpr std::int64_t kDollar = 10'000;
  if (bot_name.starts_with("small-")) {
    // From $2,000 to $60,000, by its number.
    constexpr std::array<std::int64_t, 10> kThousands{12, 5, 25, 8, 60, 3, 15, 40, 2, 20};
    const std::size_t last = static_cast<std::size_t>(bot_name.back() - '0') % kThousands.size();
    return {.cash = kThousands.at(last) * 1'000 * kDollar, .shares = 0};
  }
  // Millions of dollars, and thousands of shares of every company: no two funds are of a size.
  struct Fund {
    std::string_view name;
    std::int64_t millions = 0;
    std::int64_t thousands = 0;
  };
  constexpr std::array<Fund, 24> kFunds{{
      // The first ten borrow what they need of shares, for as long as they need it.
      {.name = "maker-1", .millions = 900, .thousands = 0},
      {.name = "maker-2", .millions = 700, .thousands = 0},
      {.name = "maker-3", .millions = 500, .thousands = 0},
      {.name = "noise", .millions = 400, .thousands = 0},
      {.name = "taker", .millions = 600, .thousands = 0},
      {.name = "momentum", .millions = 160, .thousands = 0},
      {.name = "contrarian", .millions = 140, .thousands = 0},
      {.name = "auctions", .millions = 120, .thousands = 0},
      {.name = "steady", .millions = 2'500, .thousands = 0},
      {.name = "pairs", .millions = 150, .thousands = 0},
      {.name = "fund-speed", .millions = 800, .thousands = 600},
      {.name = "fund-news", .millions = 1'200, .thousands = 400},
      {.name = "fund-index", .millions = 1'500, .thousands = 9'000},
      {.name = "fund-short", .millions = 500, .thousands = 0},
      {.name = "fund-activist", .millions = 1'600, .thousands = 900},
      {.name = "fund-macro", .millions = 3'000, .thousands = 1'500},
      {.name = "fund-value", .millions = 2'200, .thousands = 3'500},
      {.name = "fund-growth", .millions = 1'900, .thousands = 2'800},
      {.name = "fund-blocks", .millions = 6'000, .thousands = 5'000},
      {.name = "fund-cautious", .millions = 4'000, .thousands = 3'000},
      {.name = "fund-takeovers", .millions = 1'800, .thousands = 1'100},
      {.name = "fund-leveraged", .millions = 60, .thousands = 0},
      {.name = "fund-machine", .millions = 1'100, .thousands = 1'300},
      {.name = "fund-giant", .millions = 20'000, .thousands = 14'000},
  }};
  if (const auto* const fund = std::ranges::find(kFunds, bot_name, &Fund::name);
      fund != kFunds.end()) {
    return {.cash = fund->millions * 1'000'000 * kDollar, .shares = fund->thousands * 1'000};
  }
  return {};
}

}  // namespace dse::data

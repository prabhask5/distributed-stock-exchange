#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "dse/common/log.hpp"
#include "dse/data/accounts.hpp"
#include "dse/data/copies.hpp"
#include "dse/data/pulse.hpp"
#include "dse/data/standstill.hpp"
#include "dse/data/store.hpp"
#include "support.hpp"

// § Data service, "Copies": a data service that is two or three. Whatever the order in which things
// come about, and also when messages are lost and copies die, one of them leads, the others become
// the same as it, and nothing that someone was told is gone while a copy that had it is there.

namespace dse::data {
namespace {

using test::Scratch;

constexpr std::int64_t kMs = 1'000'000;

/// Copies on a network that delays and loses, on real databases.
class Together {
 public:
  Together(std::uint64_t seed, std::size_t copies, bool rough)
      : random_(seed), rough_(rough), copies_(copies) {
    for (std::size_t i = 0; i < copies; ++i) {
      std::filesystem::create_directories(directory(i));
      start(i);
    }
  }

  struct Node {
    std::unique_ptr<Store> store;
    std::unique_ptr<Copies> copies;
    /// The next report of an engine that it records while it leads; 0 when it does not.
    std::int64_t next = 0;
    /// Down until then; 0 when it runs.
    std::int64_t back_at = 0;
    std::map<std::size_t, std::deque<wire::CopyMessage>> inbox;
  };

  /// `steps` turns of a few milliseconds each. With `trouble`, copies die and come back.
  void run(int steps, bool trouble) {
    for (int step = 0; step < steps; ++step) {
      now_ += static_cast<std::int64_t>(1 + draw(20)) * kMs;
      deliver();
      for (std::size_t i = 0; i < copies_; ++i) {
        Node& node = nodes_[i];
        if (node.back_at != 0) {
          if (now_ >= node.back_at) {
            start(i);
          }
          continue;
        }
        node.copies->tick(now_);
        swap(i);
        record(node);
      }
      if (draw(4) == 0) {
        work();
      }
      tell();
      if (trouble && draw(300) == 0) {
        die(draw(copies_));
      }
      watch();
    }
  }

  /// Nothing is lost any more and nobody dies: all are there, one leads and the others follow.
  void settle() {
    rough_ = false;
    for (int round = 0; round < 400 && !settled(); ++round) {
      run(40, false);
    }
    tell();
  }

  [[nodiscard]] bool settled() const {
    std::size_t leading = 0;
    std::size_t in_step = 0;
    for (const auto& [i, node] : nodes_) {
      if (node.back_at != 0) {
        return false;
      }
      leading += node.copies->role() == Copies::Role::leading ? 1 : 0;
      in_step += node.copies->in_step() ? 1 : 0;
    }
    return leading == 1 && in_step == copies_ - 1;
  }

  void expect_right() {
    ASSERT_TRUE(settled()) << describe();
    // What is still on its way arrives.
    record(nodes_.at(leading()));
    nodes_.at(leading()).store->flush();
    for (int i = 0; i < 3000; ++i) {
      now_ += kMs;
      deliver();
      for (auto& [at, node] : nodes_) {
        node.copies->tick(now_);
      }
    }
    Node& leader = nodes_.at(leading());
    for (auto& [i, node] : nodes_) {
      EXPECT_EQ(node.store->point(), leader.store->point());
      EXPECT_EQ(names(*node.store), names(*leader.store));
      EXPECT_EQ(recorded(*node.store),
                (Recorded{.last = reported_, .applied = reported_, .count = reported_}));
    }
    const std::set<std::string> have = names(*leader.store);
    for (const std::string& promised : told_) {
      EXPECT_TRUE(have.contains(promised)) << promised << " was told and is gone";
    }
    EXPECT_GT(told_.size(), 0U);
  }

  [[nodiscard]] std::size_t leading() const {
    for (const auto& [i, node] : nodes_) {
      if (node.back_at == 0 && node.copies->role() == Copies::Role::leading) {
        return i;
      }
    }
    return copies_;
  }
  [[nodiscard]] std::string describe() const {
    std::string all;
    for (const auto& [i, node] : nodes_) {
      all += "copy " + std::to_string(i + 1);
      if (node.back_at != 0) {
        all += " is down; ";
        continue;
      }
      const Point at = node.store->point();
      all += " role " + std::to_string(static_cast<int>(node.copies->role())) + " follows " +
             std::to_string(node.copies->leader()) + " at " + std::to_string(at.term) + "/" +
             std::to_string(at.leader) + "/" + std::to_string(at.seq) +
             (node.copies->in_step() ? " in step; " : "; ");
    }
    return all;
  }

  /// The copy stops as a service that is told to.
  void leave(std::size_t i) {
    Node& node = nodes_[i];
    node.store->flush();
    for (int turn = 0; turn < 1000 && !node.copies->leave(now_); ++turn) {
      now_ += kMs;
      deliver();
      for (auto& [at, other] : nodes_) {
        if (at != i && other.back_at == 0) {
          other.copies->tick(now_);
        }
      }
    }
    // Its last word is on its way for a moment more.
    for (int turn = 0; turn < 50; ++turn) {
      deliver();
    }
    down(i, 3'600'000);
  }
  void kill(std::size_t i, std::int64_t milliseconds) { down(i, milliseconds); }

  [[nodiscard]] std::int64_t now() const { return now_; }
  [[nodiscard]] Node& node(std::size_t i) { return nodes_.at(i); }
  [[nodiscard]] std::size_t takeovers() const { return takeovers_; }
  /// How many times a whole database was fetched.
  [[nodiscard]] std::size_t files() const { return files_; }

 private:
  std::size_t draw(std::size_t below) {
    return std::uniform_int_distribution<std::size_t>(0, below - 1)(random_);
  }
  [[nodiscard]] std::filesystem::path directory(std::size_t i) const {
    return scratch_.directory() / std::to_string(i + 1);
  }

  void open(std::size_t i) {
    auto store =
        Store::open(directory(i) / "dse.db", {.kept_commits = std::size_t{20'000} + draw(200'000)});
    ASSERT_TRUE(store.has_value()) << store.error();
    nodes_[i].store = std::move(*store);
  }

  void start(std::size_t i) {
    open(i);
    Node& node = nodes_[i];
    node.back_at = 0;
    node.copies = std::make_unique<Copies>(
        CopiesOptions{.id = i + 1, .of = copies_, .directory = directory(i), .file_window = 65'536},
        *node.store,
        [this, i](const wire::CopyMessage& message) {
          for (auto& [to, other] : nodes_) {
            if (to != i && other.back_at == 0 && (!rough_ || draw(50) != 0)) {
              other.inbox[i].push_back(message);
            }
          }
        },
        now_);
  }

  /// A few of what waits on each way arrives, in its order.
  void deliver() {
    for (auto& [to, node] : nodes_) {
      for (auto& [from, waiting] : node.inbox) {
        for (std::size_t some = draw(12); some > 0 && !waiting.empty() && node.back_at == 0;
             --some) {
          const wire::CopyMessage message = std::move(waiting.front());
          waiting.pop_front();
          node.copies->hear(message, now_);
          swap(to);
        }
      }
    }
  }

  /// The leader's database takes the place of this copy's.
  void swap(std::size_t i) {
    Node& node = nodes_[i];
    if (const auto arrived = node.copies->arrived()) {
      node.store.reset();
      for (const char* const beside : {"-wal", "-shm"}) {
        std::filesystem::remove(directory(i) / (std::string("dse.db") + beside));
      }
      std::filesystem::rename(*arrived, directory(i) / "dse.db");
      open(i);
      node.copies->reopened(*node.store);
      ++files_;
    }
  }

  /// The leader makes an account, which is told of once that is allowed; and something nobody
  /// waits for.
  void work() {
    const std::size_t i = leading();
    if (i == copies_) {
      return;
    }
    Store& store = *nodes_[i].store;
    if (draw(3) == 0) {
      const std::uint64_t key = ++key_;
      std::string name;
      const auto made = store.write_now([&](Database& database) {
        return change_account(database, {.action = AccountAction::create_guest, .request_key = key},
                              now_)
            .transform([&](const AccountChanged& account) {
              name = std::to_string(account.account_id) + "/" + std::to_string(key);
            });
      });
      ASSERT_TRUE(made.has_value()) << made.error();
      waiting_.push_back({.by = i, .seq = store.point().seq, .name = name, .since = now_});
      return;
    }
    reported_ += static_cast<std::int64_t>(1 + draw(5));
  }

  /// Whoever leads records what an engine reports, from where its database is when it begins, as
  /// the service does: nobody waits for these writes.
  void record(Node& node) const {
    if (node.copies->role() != Copies::Role::leading) {
      node.next = 0;
      return;
    }
    if (node.next == 0) {
      node.store->flush();
      node.next = recorded(*node.store).last + 1;
    }
    for (; node.next <= reported_; ++node.next) {
      node.store->write([seq = node.next](Database& database) -> std::expected<void, std::string> {
        auto applied = database.prepare(
            "INSERT INTO applied (market_id, report_seq) VALUES (1, ?1) ON CONFLICT (market_id) DO"
            " UPDATE SET report_seq = ?1 WHERE report_seq < ?1");
        if (auto counted = applied->bind(1, seq).run(); !counted || database.changes() == 0) {
          return counted;
        }
        auto row = database.prepare(
            "INSERT INTO trades (market_id, trade_id, symbol, time, price, quantity, aggressor,"
            " condition) VALUES (1, ?1, 'QUILO', 1, 1, 1, 0, 0)");
        return row->bind(1, seq).run();
      });
    }
  }
  struct Recorded {
    std::int64_t last = 0;
    std::int64_t applied = 0;
    std::int64_t count = 0;
    friend bool operator==(const Recorded&, const Recorded&) = default;
  };
  static Recorded recorded(Store& store) {
    return store.read([](Database& database) {
      auto row = database.prepare(
          "SELECT COALESCE(MAX(trade_id), 0), COALESCE((SELECT report_seq FROM applied), 0),"
          " COUNT(*) FROM trades");
      EXPECT_TRUE(row->step().value_or(false));
      return Recorded{
          .last = row->integer(0), .applied = row->integer(1), .count = row->integer(2)};
    });
  }

  /// Whoever asked for an account is told that they have it, as soon as the leader may.
  void tell() {
    std::erase_if(waiting_, [&](const Waiting& one) {
      Node& node = nodes_[one.by];
      if (node.back_at != 0 || node.copies->role() != Copies::Role::leading) {
        return true;  // whoever asked has no answer, and asks again
      }
      if (now_ - one.since > 1'000 * kMs) {
        node.copies->go_on_without(one.seq);
      }
      if (!node.copies->kept_by_another(one.seq)) {
        return false;
      }
      told_.insert(one.name);
      return true;
    });
  }

  void down(std::size_t i, std::int64_t milliseconds) {
    Node& node = nodes_[i];
    node.copies.reset();
    node.next = 0;
    node.store.reset();
    node.inbox.clear();
    for (auto& [at, other] : nodes_) {
      other.inbox[i].clear();
    }
    node.back_at = now_ + (milliseconds * kMs);
  }

  /// A copy dies; not when it is the only one that has everything.
  void die(std::size_t i) {
    if (nodes_[i].back_at != 0) {
      return;
    }
    const std::size_t leader = leading();
    for (const auto& [at, node] : nodes_) {
      if (node.back_at != 0) {
        return;  // one at a time
      }
    }
    if (leader == copies_ || (i == leader && nodes_[i].copies->copies_in_step() == 0)) {
      return;
    }
    down(i, static_cast<std::int64_t>(100 + draw(30'000)));
  }

  /// Two never lead for longer than they need to hear of each other.
  void watch() {
    std::size_t now_leading = 0;
    for (const auto& [i, node] : nodes_) {
      now_leading += node.back_at == 0 && node.copies->role() == Copies::Role::leading ? 1 : 0;
    }
    two_since_ = now_leading < 2 ? 0 : two_since_ == 0 ? now_ : two_since_;
    ASSERT_TRUE(two_since_ == 0 || now_ - two_since_ < 3'000 * kMs) << describe();
    const std::size_t who = leading();
    if (who != copies_ && who != led_last_) {
      takeovers_ += led_last_ != copies_ + 1 ? 1 : 0;
      led_last_ = who;
    }
  }

  static std::set<std::string> names(Store& store) {
    return store.read([](Database& database) {
      std::set<std::string> all;
      auto rows = database.prepare("SELECT account_id || '/' || request_key FROM account_requests");
      while (rows->step().value_or(false)) {
        all.insert(rows->text(0));
      }
      return all;
    });
  }

  struct Waiting {
    std::size_t by = 0;
    std::int64_t seq = 0;
    std::string name;
    std::int64_t since = 0;
  };

  std::int64_t now_ = 1'000'000'000;
  std::size_t takeovers_ = 0;
  std::size_t files_ = 0;
  std::map<std::size_t, Node> nodes_;
  Scratch scratch_;
  std::mt19937_64 random_;
  bool rough_;
  std::size_t copies_;
  std::uint64_t key_ = 0;
  std::int64_t reported_ = 0;
  std::vector<Waiting> waiting_;
  std::set<std::string> told_;
  std::int64_t two_since_ = 0;
  std::size_t led_last_ = copies_ + 1;
};

std::uint64_t setting(const char* name, std::uint64_t usual) {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while tests run
  const char* const given = std::getenv(name);
  return given != nullptr ? std::strtoull(given, nullptr, 10) : usual;
}

/// What the copies say goes to the process's log, which `DSE_COPIES_LOG` shows.
const bool kLogs = [] {
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while tests run
  const bool shown = std::getenv("DSE_COPIES_LOG") != nullptr;
  log::start("data-service", shown ? LogLevel::info : LogLevel::error);
  return true;
}();

TEST(Copies, WhateverDiesAndIsLostNothingThatWasToldIsGoneAndAllAreTheSame) {
  std::size_t takeovers = 0;
  std::size_t files = 0;
  for (std::uint64_t seed = setting("DSE_COPIES_FIRST", 1); seed <= setting("DSE_COPIES_DRAWS", 25);
       ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    Together together(seed, 2 + (seed % 2), true);
    together.run(3000, true);
    together.settle();
    together.expect_right();
    takeovers += together.takeovers();
    files += together.files();
    if (HasFatalFailure() || HasNonfatalFailure()) {
      return;
    }
  }
  EXPECT_GT(takeovers, 0U);
  EXPECT_GT(files, 0U);
}

/// Two copies that have found each other, the first of which leads.
void two_in_step(Together& two) {
  two.run(3'000, false);
  ASSERT_TRUE(two.settled()) << two.describe();
}

TEST(Copies, TheFirstStartWaitsForAllOfThemAndNoLonger) {
  Together two(1, 2, false);
  // A second and a half: they have said twice how far they are.
  two.run(150, false);
  EXPECT_NE(two.leading(), 2U) << two.describe();
  // One that comes up alone has nothing, and somebody else may have everything.
  Together one(2, 2, false);
  one.kill(1, 60'000);
  one.run(1'500, false);
  EXPECT_EQ(one.leading(), 2U) << "15 s later it still waits: " << one.describe();
  one.run(1'000, false);
  EXPECT_EQ(one.leading(), 0U) << "but not for ever";
}

TEST(Copies, ALeaderThatIsKilledIsReplacedInTwoSeconds) {
  Together two(3, 2, false);
  two_in_step(two);
  const std::size_t led = two.leading();
  const std::int64_t killed = two.now();
  two.kill(led, 3'600'000);
  while (two.leading() == 2 && two.now() - killed < 10'000 * kMs) {
    two.run(1, false);
  }
  EXPECT_EQ(two.leading(), 1 - led);
  EXPECT_LT(two.now() - killed, 2'500 * kMs);
}

TEST(Copies, ALeaderThatStopsHandsOverAtOnceAndComesBackAsACopyWithoutAWholeFile) {
  Together two(4, 2, false);
  two_in_step(two);
  const std::size_t led = two.leading();
  const std::size_t files = two.files();
  two.leave(led);
  EXPECT_EQ(two.leading(), 1 - led) << two.describe();
  two.node(led).back_at = two.now() + (2'000 * kMs);
  two.run(3'000, false);
  EXPECT_EQ(two.leading(), 1 - led);
  EXPECT_TRUE(two.settled()) << two.describe();
  EXPECT_EQ(two.files(), files) << "the commits it missed are enough";
  two.expect_right();
}

TEST(Copies, ACopyThatIsStoppedIsNotWaitedFor) {
  Together two(5, 2, false);
  two_in_step(two);
  const std::size_t led = two.leading();
  two.leave(1 - led);
  two.run(20, false);
  EXPECT_EQ(two.node(led).copies->copies_in_step(), 0U);
  EXPECT_TRUE(two.node(led).copies->kept_by_another(two.node(led).store->point().seq));
}

// On a slow machine a copy that was away goes through what it missed one commit at a time.
TEST(Copies, ACopyFarBehindIsSentALittleAtATimeAndNotTheSameAgainAndAgain) {
  const Scratch scratch;
  auto store =
      Store::open(scratch.directory() / "dse.db", {.kept_commits = std::size_t{64} << 20U});
  ASSERT_TRUE(store.has_value()) << store.error();
  std::int64_t now = 1'000'000'000;
  std::vector<std::uint64_t> sent;
  Copies leader(
      {.id = 1, .of = 2, .directory = scratch.directory(), .patience = 1'000 * kMs}, **store,
      [&](const wire::CopyMessage& message) {
        if (message.body()._d() == wire::CopyKind::COPY_CHANGE) {
          sent.push_back(message.body().change().seq());
        }
      },
      now);
  for (int turn = 0; turn < 40 && leader.role() != Copies::Role::leading; ++turn) {
    now += 250 * kMs;
    leader.tick(now);
  }
  ASSERT_EQ(leader.role(), Copies::Role::leading);
  const Point missed = (*store)->point();
  for (std::uint64_t key = 1; key <= 1500; ++key) {
    ASSERT_TRUE((*store)
                    ->write_now([&](Database& database) {
                      return change_account(
                                 database,
                                 {.action = AccountAction::create_guest, .request_key = key}, now)
                          .transform([](const AccountChanged&) {});
                    })
                    .has_value());
  }
  const auto stands_at = [&](std::int64_t seq) {
    wire::CopyPosition position;
    position.term(static_cast<std::uint64_t>(missed.term));
    position.leader(static_cast<std::uint64_t>(missed.leader));
    position.seq(static_cast<std::uint64_t>(seq));
    wire::CopyStands stands;
    stands.position(position);
    stands.schema(static_cast<std::uint32_t>(Store::schema()));
    stands.following(1);
    wire::CopyMessage message;
    message.protocol_version(wire::PROTOCOL_VERSION);
    message.from_copy(2);
    message.from_life(7);
    message.body().stands(stands);
    leader.hear(message, now);
  };
  stands_at(missed.seq);
  ASSERT_EQ(sent.size(), 256U);
  // Ten seconds in which it says that it is there and has got no further.
  for (int turn = 0; turn < 40; ++turn) {
    now += 250 * kMs;
    stands_at(missed.seq);
    leader.tick(now);
  }
  EXPECT_LE(sent.size(), 6U * 256U);
  EXPECT_GE(sent.size(), 2U * 256U) << "what was lost is sent again";
  // It has some: as many more follow, and no more.
  sent.clear();
  stands_at(missed.seq + 100);
  ASSERT_EQ(sent.size(), 100U);
  EXPECT_EQ(sent.front(), static_cast<std::uint64_t>(missed.seq) + 257U);
}

TEST(Copies, ALeaderThatRunsAloneLeadsAgainWithoutWaitingLong) {
  Together two(6, 2, false);
  two_in_step(two);
  const std::size_t led = two.leading();
  two.kill(1 - led, 3'600'000);
  two.run(300, false);
  two.kill(led, 100);
  const std::int64_t killed = two.now();
  while (two.leading() == 2 && two.now() - killed < 30'000 * kMs) {
    two.run(1, false);
  }
  EXPECT_LT(two.now() - killed, 3'000 * kMs) << "nobody else can have what it has not";
}

TEST(Copies, ACopyThatIsCutOffFromItsLeaderDoesNotTakeItsPlaceWhileOthersHearIt) {
  const Scratch scratch;
  const auto store = Store::open(scratch.file(), {.kept_commits = 1'000'000}).value();
  std::vector<wire::CopyMessage> said;
  Copies copy(
      {.id = 2, .of = 2, .directory = scratch.directory()}, *store,
      [&](const wire::CopyMessage& message) { said.push_back(message); }, 0);
  wire::CopyLeads leads;
  leads.position().term(1);
  leads.position().leader(1);
  leads.in_step().push_back(2);
  wire::CopyMessage message;
  message.protocol_version(wire::PROTOCOL_VERSION);
  message.from_copy(1);
  message.body().leads(leads);
  copy.hear(message, 100 * kMs);
  ASSERT_EQ(copy.role(), Copies::Role::following);
  std::int64_t now = 100 * kMs;
  for (; now < 10'000 * kMs; now += 100 * kMs) {
    copy.witnessed(1, now);  // a gateway: it still hears the leader
    copy.tick(now);
    ASSERT_EQ(copy.role(), Copies::Role::following);
  }
  for (; now < 13'000 * kMs; now += 100 * kMs) {
    copy.witnessed(0, now);
    copy.tick(now);
  }
  EXPECT_EQ(copy.role(), Copies::Role::leading);
}

TEST(Copies, OneThatKnowsOfALeaderThatDoesNotKnowOfItWaits) {
  const Scratch scratch;
  const auto store = Store::open(scratch.file(), {.kept_commits = 1'000'000}).value();
  Copies copy(
      {.id = 2, .life = 7, .of = 2, .directory = scratch.directory()}, *store,
      [](const wire::CopyMessage& /*message*/) {}, 0);
  std::int64_t now = 0;
  for (; now < 60'000 * kMs; now += 200 * kMs) {
    copy.witnessed(1, now);  // a data service by itself, which says nothing to copies
    copy.tick(now);
    ASSERT_EQ(copy.role(), Copies::Role::looking);
  }
  for (; now < 70'000 * kMs; now += 200 * kMs) {
    copy.tick(now);
  }
  EXPECT_EQ(copy.role(), Copies::Role::leading) << "and it is gone";
}

/// What a leader of term 1 says, at its first commit.
wire::CopyMessage from_leader(std::uint64_t copy, std::uint32_t schema) {
  wire::CopyLeads leads;
  leads.position().term(1);
  leads.position().leader(copy);
  leads.schema(schema);
  wire::CopyMessage message;
  message.protocol_version(wire::PROTOCOL_VERSION);
  message.from_copy(copy);
  message.from_life(1);
  message.body().leads(leads);
  return message;
}

TEST(Copies, OneThatStoodStillDoesNotTakeThatForTheLeadersSilence) {
  const Scratch scratch;
  const auto store = Store::open(scratch.file(), {.kept_commits = 1'000'000}).value();
  Copies copy(
      {.id = 2, .life = 7, .of = 2, .directory = scratch.directory()}, *store,
      [](const wire::CopyMessage& /*message*/) {}, 0);
  std::int64_t now = 100 * kMs;
  copy.hear(from_leader(1, static_cast<std::uint32_t>(Store::schema())), now);
  copy.tick(now);
  ASSERT_EQ(copy.role(), Copies::Role::following);
  // Busy with something of its own for much longer than anyone waits for a leader.
  now += 60'000 * kMs;
  copy.tick(now);
  EXPECT_EQ(copy.role(), Copies::Role::following);
  // From here on it listens, and the leader does not say anything.
  const std::int64_t back = now;
  while (copy.role() == Copies::Role::following && now - back < 60'000 * kMs) {
    now += 20 * kMs;
    copy.tick(now);
  }
  EXPECT_EQ(copy.role(), Copies::Role::leading);
  EXPECT_GE(now - back, 19'000 * kMs) << "it lacks what the leader had, and waits for it";
}

/// What a pulse has sent, from its own thread too.
struct Sent {
  std::mutex mutex;
  std::size_t count = 0;
  LeaderPulse::Send send() {
    return [this](const wire::CopyMessage& /*message*/) {
      const std::scoped_lock lock(mutex);
      ++count;
    };
  }
  std::size_t so_far() {
    const std::scoped_lock lock(mutex);
    return count;
  }
};

TEST(LeaderPulse, ALeaderThatWaitsForItsDiskIsStillHeardAndNotForEver) {
  Sent sent;
  LeaderPulse pulse(sent.send(), {.every = std::chrono::milliseconds(10),
                                  .longest = std::chrono::milliseconds(300)});
  pulse.say(from_leader(1, 1));
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_GE(sent.so_far(), 3U);
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  const std::size_t then = sent.so_far();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(sent.so_far(), then) << "one that does not come back is let go of";
}

TEST(LeaderPulse, OneThatLeadsNoMoreIsQuiet) {
  Sent sent;
  LeaderPulse pulse(sent.send(), {.every = std::chrono::milliseconds(10),
                                  .longest = std::chrono::milliseconds(10'000)});
  pulse.say(from_leader(1, 1));
  wire::CopyMessage stands;
  stands.body().stands(wire::CopyStands{});
  pulse.say(stands);
  const std::size_t then = sent.so_far();
  std::this_thread::sleep_for(std::chrono::milliseconds(200));
  EXPECT_EQ(sent.so_far(), then);
}

TEST(Standstill, IsNoticedOnceAndABusyThreadIsNone) {
  using std::chrono::milliseconds;
  Standstill standstill(milliseconds(2'000), milliseconds(20));
  std::this_thread::sleep_for(milliseconds(2'200));
  EXPECT_FALSE(standstill.happened()) << "only this thread was away";
  Standstill late(milliseconds(100), milliseconds(60'000));  // its thread comes much too late
  std::this_thread::sleep_for(milliseconds(150));
  EXPECT_TRUE(late.happened());
  EXPECT_FALSE(late.happened());
}

TEST(Copies, OneThatHearsItsOwnNumberFromAnotherSaysSo) {
  const Scratch scratch;
  const auto store = Store::open(scratch.file(), {.kept_commits = 1'000'000}).value();
  Copies copy(
      {.id = 2, .life = 7, .of = 2, .directory = scratch.directory()}, *store,
      [](const wire::CopyMessage& /*message*/) {}, 0);
  copy.hear(from_leader(1, 0), 100 * kMs);
  EXPECT_FALSE(copy.has_a_twin());
  copy.hear(from_leader(2, 0), 200 * kMs);
  EXPECT_TRUE(copy.has_a_twin());
}

TEST(Copies, OneWhoseProgramIsOlderThanTheLeadersDatabaseDoesNotFollowItAndDoesNotLead) {
  const Scratch scratch;
  const auto store = Store::open(scratch.file(), {.kept_commits = 1'000'000}).value();
  Copies copy(
      {.id = 2, .life = 7, .of = 2, .directory = scratch.directory()}, *store,
      [](const wire::CopyMessage& /*message*/) {}, 0);
  const auto newer = static_cast<std::uint32_t>(Store::schema() + 1);
  for (std::int64_t now = 0; now < 40'000 * kMs; now += 200 * kMs) {
    copy.hear(from_leader(1, newer), now);
    copy.tick(now);
    ASSERT_NE(copy.role(), Copies::Role::leading);
    ASSERT_FALSE(copy.in_step());
  }
  EXPECT_TRUE(copy.outdated());
}

}  // namespace
}  // namespace dse::data

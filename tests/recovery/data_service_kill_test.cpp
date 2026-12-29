#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <csignal>
#include <map>
#include <random>
#include <thread>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/data/database.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/store.hpp"
#include "process.hpp"
#include "support.hpp"

// § Data service: crash at random points under load (kill -9 in a loop): no
// acknowledged execution is lost or applied twice, and the balances equal a
// rebuild from the executions.
//
// The load is an engine's real publisher (`dse-exec-feeder`) putting out a
// thousand trades a second. The data service is killed while it records them
// and started again on the same database, six times.
//
// The discovery server is a process of its own here, not the one the data
// service can host: a participant that dies together with its discovery
// server is never announced as gone (§ Messaging), and what that does to the
// survivors is another test's subject.

namespace dse::data {
namespace {

using dse::test::Process;
using test::Scratch;
using ::testing::HasSubstr;

constexpr int kKills = 6;
// The feed has to outlast the kills: 40 s of it, where a life of the service
// is two seconds on a laptop and over three on the CI runner (which ran out
// of a feed of 20 s before the sixth kill). Under a sanitizer a life takes
// several times as long, so fewer trades come more slowly there: 100 s.
#ifdef DSE_SANITIZED
constexpr std::int64_t kTrades = 20'000;
constexpr const char* kTradesPerSecond = "200";
#else
constexpr std::int64_t kTrades = 40'000;
constexpr const char* kTradesPerSecond = "1000";
#endif

/// The end of what a process said: enough of it to see what it was doing.
std::string last_of(const std::string& text) {
  constexpr std::size_t kShown = 6000;
  return text.size() <= kShown ? text : "…" + text.substr(text.size() - kShown);
}

std::int64_t number(Database& database, const std::string& sql) {
  auto rows = database.prepare(sql);
  if (!rows || !rows->step().value_or(false)) {
    return -1;
  }
  return rows->integer(0);
}

TEST(DataServiceRecovery, KilledAgainAndAgainUnderLoadItKeepsEveryExecutionExactlyOnce) {
  const Scratch scratch;
  const std::string discovery = "127.0.0.1:" + std::to_string(dse::test::free_port());
  const std::string domain = std::to_string(dse::test::own_domain());
  const std::uint16_t health_port = dse::test::free_port();
  const Process server(DSE_DDS_PROBE_BINARY, {"server"},
                       {{"DSE_DISCOVERY_SERVER", discovery},
                        {"DSE_DISCOVERY", discovery},
                        {"DSE_DOMAIN_ID", domain}});
  const std::map<std::string, std::string> service_environment{
      {"DSE_DATA_DIR", scratch.directory().string()},
      {"DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed"},
      {"DSE_DISCOVERY_SERVER", "off"},
      {"DSE_DISCOVERY", discovery},
      {"DSE_DOMAIN_ID", domain},
      {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health_port)}};
  const auto start_service = [&] {
    auto process = std::make_unique<Process>(DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
                                             service_environment);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (std::chrono::steady_clock::now() < deadline) {
      const auto health =
          http_get({.host = "127.0.0.1", .port = health_port}, "/health", std::chrono::seconds(2));
      if (health && health->status == 200) {
        return process;
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    ADD_FAILURE() << "the data service did not become ready: " << process->standard_error();
    return process;
  };
  // What the database holds, read from outside while the service runs.
  const auto recorded = [&] {
    auto database = Database::open(scratch.file("dse.db"), Database::Access::read_only);
    return database ? number(*database, "SELECT COUNT(*) FROM executions") : -1;
  };
  const auto wait_for = [&](std::int64_t at_least, std::chrono::seconds within) {
    const auto deadline = std::chrono::steady_clock::now() + within;
    while (recorded() < at_least && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return recorded() >= at_least;
  };

  auto service = start_service();
  const Process feeder(DSE_EXEC_FEEDER_BINARY, {std::to_string(kTrades), kTradesPerSecond},
                       {{"DSE_DISCOVERY", discovery}, {"DSE_DOMAIN_ID", domain}});

  std::mt19937 random(23);
  std::int64_t killed_with_work_under_way = 0;
  for (int kill = 0; kill < kKills; ++kill) {
    // Let it record something of this life first, then kill it somewhere in the next second.
    const std::int64_t before = recorded();
    ASSERT_TRUE(wait_for(before + 200, std::chrono::seconds(60)))
        << "life " << kill << " recorded nothing: " << service->standard_error()
        << last_of(service->standard_output())
        // what the feeder says each second: trades published, writes refused, and how many
        // readers it has; whether the stall is the writer's or the new life's
        << "\nthe feeder: " << feeder.standard_error() << last_of(feeder.standard_output());
    std::this_thread::sleep_for(std::chrono::milliseconds(random() % 1000));
    service->send_signal(SIGKILL);
    ASSERT_EQ(service->wait_for_exit(std::chrono::seconds(20)), 128 + SIGKILL);
    killed_with_work_under_way += recorded() < 2 * kTrades ? 1 : 0;
    service = start_service();
  }
  EXPECT_GE(killed_with_work_under_way, kKills - 1) << "the kills came while reports were flowing";

  // The feeder finishes; the last life catches up with everything it and its predecessors missed.
  ASSERT_TRUE(wait_for(2 * kTrades, std::chrono::seconds(300)))
      << recorded() << " of " << 2 * kTrades << " reports; " << service->standard_error()
      << last_of(service->standard_output()) << "\nthe feeder: " << feeder.standard_error()
      << last_of(feeder.standard_output());
  {
    auto database = Database::open(scratch.file("dse.db"), Database::Access::read_only);
    ASSERT_TRUE(database.has_value());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (number(*database, "SELECT COUNT(*) FROM trades") < kTrades &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
  }
  service->send_signal(SIGTERM);
  EXPECT_EQ(service->wait_for_exit(std::chrono::seconds(30)), 0) << service->standard_error();

  Database database = std::move(*Database::open(scratch.file("dse.db")));
  // Every report once: as many as were published, numbered 1 to that without a hole.
  EXPECT_EQ(number(database, "SELECT COUNT(*) FROM executions"), 2 * kTrades);
  EXPECT_EQ(number(database, "SELECT MIN(report_seq) FROM executions"), 1);
  EXPECT_EQ(number(database, "SELECT MAX(report_seq) FROM executions"), 2 * kTrades);
  EXPECT_EQ(number(database, "SELECT COUNT(DISTINCT trade_id) FROM executions"), kTrades);
  EXPECT_EQ(number(database, "SELECT COUNT(*) FROM trades"), kTrades);
  EXPECT_EQ(number(database, "SELECT COUNT(*) FROM orders"), 2 * kTrades);
  // Nothing applied twice: the buyer paid for exactly what was traded, the seller received it.
  EXPECT_EQ(cash_of(database, 1), -kTrades * 10 * 480'000);
  EXPECT_EQ(cash_of(database, 2), kTrades * 10 * 480'000);
  EXPECT_EQ(*positions_of(database, 1),
            (std::vector<Position>{{"QUILO", kTrades * 10, kTrades * 10 * 480'000}}))
      << "and what the shares cost is what was paid, once";
  EXPECT_EQ(*positions_of(database, 2),
            (std::vector<Position>{{"QUILO", -kTrades * 10, -kTrades * 10 * 480'000}}))
      << "and what it owes, what it was sold for";
  EXPECT_EQ(ledger_is_consistent(database), true);

  // And the service's own check says the same.
  Process rebuild(DSE_DATA_SERVICE_BINARY, {"rebuild"}, service_environment);
  EXPECT_EQ(rebuild.wait_for_exit(std::chrono::seconds(30)), 0);
  EXPECT_EQ(rebuild.standard_output(), "balances and positions match the executions\n");
}

// § Messaging and § Data service: a data service that stood still for longer than its lease (a host
// that was suspended, a machine out of breath) is let go of by the others, and does not know it: it
// believes itself matched, and nobody hears it. It joins anew, and has every report.
TEST(DataServiceRecovery, FrozenForLongerThanItsLeaseItIsHeardAgainAndMissesNothing) {
  const Scratch scratch;
  // The discovery server is the data service's own, as it is deployed.
  const std::string discovery = "127.0.0.1:" + std::to_string(dse::test::free_port());
  const std::string domain = std::to_string(dse::test::own_domain());
  Process service(DSE_DATA_SERVICE_BINARY, {},
                  {{"DSE_DATA_DIR", scratch.directory().string()},
                   {"DSE_SEED_DIR", DSE_SOURCE_DIR "/deploy/seed"},
                   {"DSE_DISCOVERY_SERVER", discovery},
                   {"DSE_DISCOVERY", discovery},
                   {"DSE_DOMAIN_ID", domain},
                   {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(dse::test::free_port())}});
  constexpr std::int64_t kSome = 8'000;
  const Process feeder(DSE_EXEC_FEEDER_BINARY, {std::to_string(kSome), "200"},
                       {{"DSE_DISCOVERY", discovery}, {"DSE_DOMAIN_ID", domain}});
  const auto recorded = [&] {
    auto database = Database::open(scratch.file("dse.db"), Database::Access::read_only);
    return database ? number(*database, "SELECT COUNT(*) FROM executions") : -1;
  };
  const auto wait_for = [&](std::int64_t at_least, std::chrono::seconds within) {
    const auto deadline = std::chrono::steady_clock::now() + within;
    while (recorded() < at_least && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return recorded() >= at_least;
  };
  ASSERT_TRUE(wait_for(200, std::chrono::seconds(60))) << service.standard_output();
  service.send_signal(SIGSTOP);
  // Twice the lease (5 s), and the feed goes on.
  std::this_thread::sleep_for(std::chrono::seconds(12));
  service.send_signal(SIGCONT);
  EXPECT_TRUE(wait_for(2 * kSome, std::chrono::seconds(180)))
      << recorded() << " of " << 2 * kSome << " reports; " << last_of(service.standard_output())
      << "\nthe feeder: " << last_of(feeder.standard_output());
  service.send_signal(SIGTERM);
  EXPECT_EQ(service.wait_for_exit(std::chrono::seconds(30)), 0) << service.standard_error();
  Database database = std::move(*Database::open(scratch.file("dse.db")));
  EXPECT_EQ(number(database, "SELECT COUNT(*) FROM executions"), 2 * kSome);
  EXPECT_EQ(number(database, "SELECT MAX(report_seq) FROM executions"), 2 * kSome);
  EXPECT_EQ(ledger_is_consistent(database), true);
}

TEST(DataServiceRecovery, RebuildMakesDamagedBalancesAndPositionsAgain) {
  const Scratch scratch;
  const std::map<std::string, std::string> environment{
      {"DSE_DATA_DIR", scratch.directory().string()}};
  {
    Process nothing(DSE_DATA_SERVICE_BINARY, {"rebuild"}, environment);
    EXPECT_EQ(nothing.wait_for_exit(std::chrono::seconds(30)), 1);
    EXPECT_THAT(nothing.standard_error(), HasSubstr("dse-data-service: there is no database at"));
  }
  // A database as a service leaves it, with one account that bought once; then damaged.
  {
    const auto store = Store::open(scratch.file("dse.db"));
    ASSERT_TRUE(store.has_value()) << store.error();
    ASSERT_TRUE((*store)->write_now([](Database& database) -> std::expected<void, std::string> {
      auto ledger = Ledger::on(database);
      if (!ledger) {
        return std::unexpected(ledger.error());
      }
      if (auto made = ledger->create_account(
              {.account_id = 1, .display_name = "swift-otter-1", .starting_balance = 1'000'000});
          !made) {
        return made;
      }
      Execution bought;
      bought.market_id = 1;
      bought.report_seq = 1;
      bought.account_id = 1;
      bought.exec_type = code::kTrade;
      bought.symbol = "QUILO";
      bought.last_price = 480'000;
      bought.last_quantity = 1;
      if (auto applied = ledger->apply(bought); !applied) {
        return std::unexpected(applied.error());
      }
      return database.execute("UPDATE balances SET cash = 7; DELETE FROM positions");
    }));
  }
  {
    Process repair(DSE_DATA_SERVICE_BINARY, {"rebuild"}, environment);
    EXPECT_EQ(repair.wait_for_exit(std::chrono::seconds(30)), 0) << repair.standard_error();
    EXPECT_EQ(repair.standard_output(),
              "balances and positions did not match the executions and were rebuilt\n");
  }
  {
    Database database = std::move(*Database::open(scratch.file("dse.db")));
    EXPECT_EQ(cash_of(database, 1), 1'000'000 - 480'000);
    EXPECT_EQ(*positions_of(database, 1), (std::vector<Position>{{"QUILO", 1, 480'000}}))
        << "with what it cost, worked out from the execution";
  }
  Process check(DSE_DATA_SERVICE_BINARY, {"rebuild"}, environment);
  EXPECT_EQ(check.wait_for_exit(std::chrono::seconds(30)), 0);
  EXPECT_EQ(check.standard_output(), "balances and positions match the executions\n");
}

}  // namespace
}  // namespace dse::data

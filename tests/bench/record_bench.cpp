#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <format>
#include <memory>

#include "dse/data/ledger.hpp"
#include "dse/data/store.hpp"

// How fast the data service's store records what an engine puts out
// (§ Data service): for each trade two execution reports, a print and the symbol's
// statistics, queued to the writer as the recorder queues them and committed
// in its batches. Prints `data.record.throughput <messages/s> messages/s`.

namespace {

using dse::data::Database;
using dse::data::Execution;
using dse::data::Ledger;
using dse::data::Prices;
using dse::data::Print;
using dse::data::Store;

constexpr std::int64_t kTrades = 100'000;
constexpr std::int64_t kStart = 1'800'000'000'000'000'000;
constexpr std::int64_t kSymbols = 24;

using SharedLedger = std::shared_ptr<std::unique_ptr<Ledger>>;

std::expected<Ledger*, std::string> ledger_on(const SharedLedger& shared, Database& database) {
  if (*shared == nullptr) {
    auto made = Ledger::on(database);
    if (!made) {
      return std::unexpected(std::move(made.error()));
    }
    *shared = std::make_unique<Ledger>(std::move(*made));
  }
  return shared->get();
}

Execution fill(std::int64_t trade, std::int64_t report_seq, bool buyer) {
  Execution e;
  e.market_id = 1;
  e.report_seq = report_seq;
  e.market_seq = report_seq;
  e.stream_seq = report_seq;
  // A thousand trades a second of session time.
  e.time = kStart + (trade * 1'000'000);
  e.gateway_id = 7;
  e.account_id = 1 + (trade % 500) + (buyer ? 0 : 500);
  e.client_order_id = report_seq;
  e.order_id = (std::int64_t{1} << 48) | report_seq;
  e.exec_id = report_seq;
  e.exec_type = dse::data::code::kTrade;
  e.order_status = 2;
  e.symbol = std::format("S{:03}", trade % kSymbols);
  e.side = buyer ? 0 : 1;
  e.price = 480'000 + ((trade % 50) * 100);
  e.quantity = 100;
  e.last_price = e.price;
  e.last_quantity = 100;
  e.cumulative_quantity = 100;
  e.cumulative_notional = e.price * 100;
  e.trade_id = trade;
  return e;
}

}  // namespace

int main() {
  const std::filesystem::path directory =
      std::filesystem::temp_directory_path() / std::format("dse-record-bench-{}", ::getpid());
  std::filesystem::create_directories(directory);
  int status = 1;
  {
    auto store = Store::open(directory / "dse.db");
    if (!store) {
      std::fputs((store.error() + "\n").c_str(), stderr);
      return 1;
    }
    const auto seeded = (*store)->write_now([](Database& database) {
      return database.execute(
          "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
          " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
          " VALUES (1, 'main', 'compressed', 600, 600, 12000, 1200, 120, 90)");
    });
    const SharedLedger ledger = std::make_shared<std::unique_ptr<Ledger>>();
    const auto started = std::chrono::steady_clock::now();
    std::int64_t report_seq = 0;
    for (std::int64_t trade = 1; trade <= kTrades; ++trade) {
      for (const bool buyer : {true, false}) {
        (*store)->write([ledger, execution = fill(trade, ++report_seq, buyer)](
                            Database& database) -> std::expected<void, std::string> {
          const auto on = ledger_on(ledger, database);
          return on ? (*on)->apply(execution).transform([](bool) {}) : std::unexpected(on.error());
        });
      }
      const Execution of = fill(trade, 0, true);
      const Print print{.market_id = 1,
                        .stream_seq = (trade * 2) - 1,
                        .trade_id = trade,
                        .symbol = of.symbol,
                        .time = of.time,
                        .price = of.price,
                        .quantity = 100};
      (*store)->write([ledger, print](Database& database) -> std::expected<void, std::string> {
        const auto on = ledger_on(ledger, database);
        return on ? (*on)->apply(print) : std::unexpected(on.error());
      });
      const Prices prices{.market_id = 1,
                          .stream_seq = trade * 2,
                          .symbol = of.symbol,
                          .time = of.time,
                          .last = of.price,
                          .previous_close = 480'000};
      (*store)->write([ledger, prices](Database& database) -> std::expected<void, std::string> {
        const auto on = ledger_on(ledger, database);
        return on ? (*on)->apply(prices) : std::unexpected(on.error());
      });
    }
    (*store)->flush();
    const std::chrono::duration<double> took = std::chrono::steady_clock::now() - started;
    const auto counters = (*store)->counters();
    if (seeded && counters.failed_writes == 0) {
      std::fputs(std::format("data.record.throughput {:.0f} messages/s\n",
                             static_cast<double>(kTrades * 4) / took.count())
                     .c_str(),
                 stdout);
      status = 0;
    } else {
      std::fputs(std::format("{} writes failed\n", counters.failed_writes).c_str(), stderr);
    }
  }
  std::filesystem::remove_all(directory);
  return status;
}

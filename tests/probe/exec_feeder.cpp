// dse-exec-feeder: an engine's publisher with nothing behind it but a loop,
// for the test that kills the data service while execution reports flow
// (tests/recovery/data_service_kill_test.cpp). Configured like a service
// (§ Topology) for where its discovery server is.
//
//   dse-exec-feeder <trades> <trades per second>
//
// Publishes that many trades of market 1 between accounts 1 and 2 (each: the
// buyer's report through gateway 7, the seller's through gateway 8, the
// print, the statistics), says `done`, and goes on answering retransmission
// requests until SIGTERM. Once a second it says how many trades it has
// published, how many writes were refused, and how many readers its
// execution reports, market data and retransmission replies have.

#include <array>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <format>
#include <string_view>
#include <thread>

#include "dse/common/config.hpp"
#include "dse/dds/participant.hpp"
#include "dse/engine/publisher.hpp"

namespace dse {
namespace {

constexpr std::uint16_t kMarket = 1;
constexpr engine::Price kPrice = 480'000;
constexpr engine::Quantity kQuantity = 10;

volatile std::sig_atomic_t g_stop = 0;

void on_signal(int /*signal*/) { g_stop = 1; }

int fail(std::string_view text) {
  std::fputs(std::format("dse-exec-feeder: {}\n", text).c_str(), stderr);
  return 1;
}

/// The trade of that number, a nanosecond after the one before it, from `began` on: the
/// time of day, as an engine's sequencer stamps it. (They were stamped 1, 2, 3: January
/// 1970, and the data service's hourly pass let go of them and of the two accounts as
/// history older than it keeps, in the lives of the kill test that lasted a minute.)
std::array<engine::OutputRecord, 4> a_trade(std::uint64_t number, std::int64_t began) {
  engine::Report buy;
  buy.gateway_id = 7;
  buy.account_id = 1;
  buy.order_id = (std::uint64_t{kMarket} << 48U) | (2 * number);
  buy.client_order_id = number;
  buy.exec_type = engine::ExecType::trade;
  buy.order_status = engine::OrderStatus::filled;
  buy.symbol = engine::Symbol("QUILO");
  buy.side = engine::Side::buy;
  buy.quantity = kQuantity;
  buy.last_quantity = kQuantity;
  buy.last_price = kPrice;
  buy.cumulative_quantity = kQuantity;
  buy.trade_id = number;
  engine::Report sell = buy;
  sell.gateway_id = 8;
  sell.account_id = 2;
  sell.order_id += 1;
  sell.side = engine::Side::sell;
  engine::Statistics statistics;
  statistics.symbol = engine::Symbol("QUILO");
  statistics.last = kPrice;
  statistics.previous_close = kPrice;
  const auto time = began + static_cast<std::int64_t>(number);
  return {{{.timestamp = time, .market_id = kMarket, .body = buy},
           {.timestamp = time, .market_id = kMarket, .body = sell},
           {.timestamp = time,
            .market_id = kMarket,
            .body = engine::Trade{.symbol = engine::Symbol("QUILO"),
                                  .trade_id = number,
                                  .price = kPrice,
                                  .quantity = kQuantity,
                                  .aggressor = engine::Side::buy}},
           {.timestamp = time, .market_id = kMarket, .body = statistics}}};
}

bool number_of(std::string_view text, std::uint64_t& value) {
  const auto* const end = text.data() + text.size();
  const auto [parsed, error] = std::from_chars(text.data(), end, value);
  return error == std::errc{} && parsed == end && value > 0;
}

int run(int argc, char** argv) {
  std::uint64_t trades = 0;
  std::uint64_t per_second = 0;
  if (argc != 3 || !number_of(argv[1], trades) || !number_of(argv[2], per_second)) {  // NOLINT
    return fail("usage: dse-exec-feeder <trades> <trades per second>");
  }
  const auto loaded = load_config(Component::matching_engine, process_environment());
  if (!loaded) {
    return fail("invalid configuration");
  }
  auto participant = dds::Participant::create(dds::ParticipantOptions::from(loaded->config));
  if (!participant) {
    return fail(participant.error());
  }
  engine::SpscRing<engine::OutputRecord> outputs(1 << 12);
  const std::array<engine::Publisher::Market, 1> markets{engine::Publisher::Market{
      .market_id = kMarket, .retransmit_window = 1'000'000, .snapshot_interval = 0}};
  auto publisher = engine::Publisher::create(**participant, markets, {&outputs});
  if (!publisher) {
    return fail(publisher.error());
  }

  std::signal(SIGTERM, on_signal);
  std::signal(SIGINT, on_signal);
  const auto started = std::chrono::steady_clock::now();
  const std::int64_t began = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
  std::uint64_t published = 0;
  bool said_done = false;
  std::int64_t reported = -1;
  while (g_stop == 0) {
    // As many trades as the time since the start calls for.
    const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - started);
    const std::uint64_t due = std::min<std::uint64_t>(
        trades, static_cast<std::uint64_t>(elapsed.count()) * per_second / 1'000'000);
    // A few trades, then the publisher's turn, as the engine's publisher
    // thread takes what the matching threads put out and answers requests in
    // between: a feeder that is behind its rate must still answer.
    for (int burst = 0; burst < 16 && published < due; ++burst, ++published) {
      for (const engine::OutputRecord& output : a_trade(published + 1, began)) {
        while (!outputs.try_push(output)) {
          (*publisher)->poll();
        }
      }
    }
    const bool behind = published < due;
    (*publisher)->poll();
    if (const auto second = elapsed.count() / 1'000'000; second != reported) {
      // Once a second: how far it is, and who is listening.
      reported = second;
      const engine::Publisher::Readers readers = (*publisher)->readers(kMarket);
      std::fputs(std::format("published {} refused {} readers {}/{}/{}\n", published,
                             (*publisher)->refused_writes(), readers.reports, readers.market_data,
                             readers.replies)
                     .c_str(),
                 stdout);
      std::fflush(stdout);
    }
    if (published == trades && !said_done) {
      said_done = true;
      std::fputs("done\n", stdout);
      std::fflush(stdout);
    }
    if (!behind) {
      std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
  }
  return 0;
}

}  // namespace
}  // namespace dse

int main(int argc, char** argv) { return dse::run(argc, argv); }

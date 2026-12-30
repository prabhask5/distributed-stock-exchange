#include "dse/gateway/api/reference.hpp"

#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/web.hpp"
#include "dse/gateway/api/world.hpp"

#include <gtest/gtest.h>

#include <fstream>
#include <string>
#include <vector>

// `GET /api/v1/markets` and `GET /api/v1/instruments` (§ Web API): the bodies, from what the
// gateway knows.

namespace dse::gateway::api {
namespace {

constexpr std::uint16_t kMain = 1;
constexpr std::uint16_t kGrowth = 2;

wire::Market market(std::uint16_t id, const char* name) {
  wire::Market made;
  made.market_id(id);
  made.name(name);
  return made;
}

wire::Instrument instrument(const char* symbol, std::uint16_t market_id, const char* name) {
  wire::Instrument made;
  made.symbol(symbol);
  made.market_id(market_id);
  made.display_name(name);
  made.sector("Technology");
  made.round_lot(100);
  wire::TickRule below;
  below.from_price(0);
  below.tick(1);
  wire::TickRule above;
  above.from_price(10'000);
  above.tick(100);
  made.tick_table({below, above});
  return made;
}

/// A book of `symbol` made whole by a snapshot, in `phase`, with the day's figures.
void tell(Books& books, std::uint16_t market_id, const char* symbol, wire::Phase phase,
          std::int64_t reference, std::int64_t last,
          wire::HaltReason halt = wire::HaltReason::NOT_HALTED) {
  books.resume(market_id, 1);
  wire::BookSnapshot snapshot;
  snapshot.market_id(market_id);
  snapshot.symbol(symbol);
  snapshot.md_stream_seq(1);
  snapshot.snapshot_id(1);
  snapshot.chunk(0);
  snapshot.chunk_count(1);
  snapshot.phase(phase);
  snapshot.halt_reason(halt);
  wire::Statistics said;
  said.reference_price(reference);
  said.lower_band(reference * 9 / 10);
  said.upper_band(reference * 11 / 10);
  said.previous_close(reference);
  said.last(last);
  snapshot.statistics(said);
  books.snapshot(snapshot);
}

TEST(ApiReference, APriceIsDollarsWithTwoToFourDecimals) {
  EXPECT_EQ(price_text(482'000), "48.20");
  EXPECT_EQ(price_text(482'500), "48.25");
  EXPECT_EQ(price_text(481'250), "48.125");
  EXPECT_EQ(price_text(1), "0.0001");
  EXPECT_EQ(price_text(0), "0.00");
  EXPECT_EQ(price_text(10'000'000'000), "1000000.00");
  EXPECT_EQ(price_text(-25'000), "-2.50");
}

TEST(ApiReference, TheMarketsAndInstrumentsAreListedByNameWithTheirPhaseAndBands) {
  const std::vector<wire::Market> listed{market(kGrowth, "growth"), market(kMain, "main")};
  const std::vector<wire::Instrument> symbols{instrument("ZEPHA", kMain, "Zephyr Air"),
                                              instrument("QUILO", kMain, "Quilo Systems"),
                                              instrument("MIRRW", kGrowth, "Mirrow Labs")};
  Books books;
  tell(books, kMain, "QUILO", wire::Phase::CONTINUOUS, 482'000, 482'500);
  tell(books, kMain, "ZEPHA", wire::Phase::CONTINUOUS, 1'000'000, 0,
       wire::HaltReason::ADMINISTRATIVE);

  EXPECT_EQ(write(markets(listed, symbols, books)),
            R"({"v":1,"markets":[{"name":"growth","phase":"closed","instruments":1},)"
            R"({"name":"main","phase":"continuous","instruments":2}]})");
  EXPECT_EQ(
      write(instruments(listed, symbols, books)),
      // Nothing has been heard of MIRRW's book: it is listed, without figures.
      R"({"v":1,"instruments":[{"symbol":"MIRRW","name":"Mirrow Labs","market":"growth",)"
      R"("sector":"Technology","round_lot":100,"ticks":[{"from":"0.00","tick":"0.0001"},)"
      R"({"from":"1.00","tick":"0.01"}],"phase":"closed"},)"
      R"({"symbol":"QUILO","name":"Quilo Systems","market":"main","sector":"Technology",)"
      R"("round_lot":100,"ticks":[{"from":"0.00","tick":"0.0001"},{"from":"1.00","tick":"0.01"}],)"
      R"("phase":"continuous","reference_price":"48.20","lower_band":"43.38","upper_band":"53.02",)"
      R"("previous_close":"48.20","last":"48.25"},)"
      // Halted by itself, in a market that trades; no trade yet today.
      R"({"symbol":"ZEPHA","name":"Zephyr Air","market":"main","sector":"Technology",)"
      R"("round_lot":100,"ticks":[{"from":"0.00","tick":"0.0001"},{"from":"1.00","tick":"0.01"}],)"
      R"("phase":"halted","reference_price":"100.00","lower_band":"90.00","upper_band":"110.00",)"
      R"("previous_close":"100.00"}]})");
}

TEST(ApiReference, AnInstrumentThatIsHeldBackIsPausedOrHaltedWhateverItsMarketIs) {
  const std::vector<wire::Market> listed{market(kMain, "main")};
  const std::vector<wire::Instrument> symbols{instrument("QUILO", kMain, "Quilo Systems")};
  const auto phase = [&](wire::Phase of_market, wire::HaltReason halt) {
    Books books;
    tell(books, kMain, "QUILO", of_market, 482'000, 0, halt);
    EXPECT_EQ(markets(listed, symbols, books).markets.at(0).phase,
              of_market == wire::Phase::CLOSED ? Phase::closed : Phase::continuous);
    return instruments(listed, symbols, books).instruments.at(0).phase;
  };
  EXPECT_EQ(phase(wire::Phase::CONTINUOUS, wire::HaltReason::NOT_HALTED), Phase::continuous);
  EXPECT_EQ(phase(wire::Phase::CONTINUOUS, wire::HaltReason::LIMIT_STATE_PAUSE), Phase::paused);
  EXPECT_EQ(phase(wire::Phase::CONTINUOUS, wire::HaltReason::ADMINISTRATIVE), Phase::halted);
  EXPECT_EQ(phase(wire::Phase::CLOSED, wire::HaltReason::ADMINISTRATIVE), Phase::halted);
}

// tests/contract/http-examples.json: a body of each endpoint, which the TypeScript side holds
// to the generated types and schema. Here each is read into its struct and written back.
TEST(ApiReference, TheExamplesOfTheContractAreReadAndWrittenBackTheSame) {
  std::ifstream file(DSE_SOURCE_DIR "/tests/contract/http-examples.json");
  ASSERT_TRUE(file.good());
  int seen = 0;
  for (std::string line; std::getline(file, line);) {
    const auto body = line.find("\"body\":");
    if (body == std::string::npos) {
      continue;
    }
    // The body is the rest of the line, less the brace that closes the example.
    const std::string json = line.substr(body + 7, line.rfind('}') - (body + 7));
    constexpr glz::opts kRead{.error_on_unknown_keys = false, .error_on_missing_keys = true};
    if (line.find("\"Markets\"") != std::string::npos) {
      Markets read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Instruments\"") != std::string::npos) {
      Instruments read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"AccountView\"") != std::string::npos) {
      AccountView read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Candles\"") != std::string::npos) {
      Candles read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Trades\"") != std::string::npos) {
      Trades read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Leaderboard\"") != std::string::npos) {
      Leaderboard read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Firms\":") != std::string::npos) {
      Firms read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"FirmResults\"") != std::string::npos) {
      FirmResults read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Orders\"") != std::string::npos) {
      Orders read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Credentials\"") != std::string::npos) {
      Credentials read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Topology\"") != std::string::npos) {
      Topology read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"SiteConfig\"") != std::string::npos) {
      SiteConfig read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"NewCredential\"") != std::string::npos) {
      NewCredential read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Traders\":") != std::string::npos) {
      Traders read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"TraderPage\":") != std::string::npos) {
      TraderPage read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"News\":") != std::string::npos) {
      News read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Movers\":") != std::string::npos) {
      Movers read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Companies\":") != std::string::npos) {
      Companies read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Races\":") != std::string::npos) {
      Races read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Speed\":") != std::string::npos) {
      Speed read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"ExchangeHistory\":") != std::string::npos) {
      ExchangeHistory read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"AccountHistory\":") != std::string::npos) {
      AccountHistory read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else if (line.find("\"Stories\":") != std::string::npos) {
      Stories read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    } else {
      ASSERT_NE(line.find("\"Executions\""), std::string::npos) << line;
      Executions read;
      ASSERT_FALSE(glz::read<kRead>(read, json)) << json;
      EXPECT_EQ(write(read), json);
    }
    ++seen;
  }
  EXPECT_EQ(seen, 21);
}

TEST(ApiReference, BeforeAnythingIsKnownTheListsAreEmpty) {
  const Books books;
  EXPECT_EQ(write(markets({}, {}, books)), R"({"v":1,"markets":[]})");
  EXPECT_EQ(write(instruments({}, {}, books)), R"({"v":1,"instruments":[]})");
}

}  // namespace
}  // namespace dse::gateway::api

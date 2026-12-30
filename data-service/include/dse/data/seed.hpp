#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "dse/data/database.hpp"

/// The seed (§ Data service): the markets and instruments an empty database starts
/// with, read from the TOML files of `deploy/seed/` or a self-hoster's own.
namespace dse::data {

struct SeedTickRule {
  std::int64_t from_price = 0;
  std::int64_t tick = 0;

  friend bool operator==(const SeedTickRule&, const SeedTickRule&) = default;
};

struct SeedMarket {
  std::uint16_t market_id = 0;
  std::string name;
  /// `compressed` or `real` (§ Market rules).
  std::string schedule_kind = "compressed";
  std::int64_t closed_seconds = 3600;
  std::int64_t pre_open_seconds = 1800;
  std::int64_t continuous_seconds = 22'800;
  std::int64_t closing_call_seconds = 600;
  std::int64_t closing_cutoff_seconds = 120;
  std::int64_t max_gtc_days = 90;
  /// Days without trading under a real schedule, as yyyymmdd.
  std::vector<std::int64_t> holidays;
  /// Counts the changes to the record; 1 as seeded.
  std::int64_t revision = 1;

  friend bool operator==(const SeedMarket&, const SeedMarket&) = default;
};

struct SeedInstrument {
  std::string symbol;
  std::uint16_t market_id = 0;
  std::string display_name;
  std::string sector;
  std::int64_t tier = 1;
  std::int64_t round_lot = 100;
  /// In 1/10,000 of a dollar.
  std::int64_t reference_price = 0;
  /// Yearly, in hundredths of a percent.
  std::int64_t volatility = 0;
  /// Shares there are of the company, and whether it is the fund that holds all the others.
  std::int64_t shares = 1'000'000;
  /// Its price when it came into the index; 0 in a seed.
  std::int64_t base = 0;
  bool fund = false;
  /// It has left the exchange (§ News, "Companies come and go").
  bool gone = false;
  std::int64_t splits = 0;
  /// Empty for the exchange's tick table.
  std::vector<SeedTickRule> tick_table;
  /// Counts the changes to the record; 1 as seeded.
  std::int64_t revision = 1;

  friend bool operator==(const SeedInstrument&, const SeedInstrument&) = default;
};

struct Seed {
  std::vector<SeedMarket> markets;
  std::vector<SeedInstrument> instruments;

  friend bool operator==(const Seed&, const Seed&) = default;
};

/// Reads a seed from TOML text: `[[market]]` and `[[instrument]]` tables.
/// Prices are dollars as text (`"48.20"`), so that none is rounded on the
/// way in. Every mistake is reported, each with what it is about, not only
/// the first; `source` names the text in the messages.
[[nodiscard]] std::expected<Seed, std::vector<std::string>> parse_seed(std::string_view toml,
                                                                       std::string_view source);

/// Reads every `*.toml` file of a directory, in name order, as one seed.
[[nodiscard]] std::expected<Seed, std::vector<std::string>> read_seed(
    const std::filesystem::path& directory);

/// Puts the seed into a database that has no markets yet, in one
/// transaction. True if it did; false, changing nothing, if the database
/// already has reference data.
[[nodiscard]] std::expected<bool, std::string> load_seed(Database& database, const Seed& seed);

/// The reference data of a database, as a seed: markets by id, instruments by symbol.
[[nodiscard]] std::expected<Seed, std::string> read_reference_data(Database& database);

/// Adds what the seed has and the database does not: instruments of markets that are there, and
/// what is to be known of a company. Inside a transaction of the caller's; how many instruments
/// were added.
[[nodiscard]] std::expected<std::int64_t, std::string> add_from_seed(Database& database,
                                                                     const Seed& seed);

}  // namespace dse::data

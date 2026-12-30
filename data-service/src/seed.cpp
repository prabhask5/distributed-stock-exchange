#include "dse/data/seed.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <fstream>
#include <set>
#include <sstream>

#include <toml++/toml.hpp>

namespace dse::data {

namespace {

constexpr std::int64_t kPriceUnits = 10'000;
constexpr std::int64_t kMaxPrice = 1'000'000'000'000;  // $100,000,000, the engine's limit
constexpr std::size_t kMaxTickRules = 8;
constexpr std::size_t kMaxHolidays = 64;

/// Dollars with up to four decimals, as text, to 1/10,000 of a dollar.
std::optional<std::int64_t> parse_price(std::string_view text) {
  const auto dot = text.find('.');
  const std::string_view whole = text.substr(0, dot);
  const std::string_view fraction = dot == std::string_view::npos ? "" : text.substr(dot + 1);
  const auto digits = [](std::string_view part) {
    return std::ranges::all_of(part, [](char c) { return c >= '0' && c <= '9'; });
  };
  if (whole.empty() || whole.size() > 9 || !digits(whole) || !digits(fraction) ||
      fraction.size() > 4 || (dot != std::string_view::npos && fraction.empty())) {
    return std::nullopt;
  }
  std::int64_t dollars = 0;
  std::from_chars(whole.data(), whole.data() + whole.size(), dollars);
  std::int64_t parts = 0;
  std::from_chars(fraction.data(), fraction.data() + fraction.size(), parts);
  for (std::size_t i = fraction.size(); i < 4; ++i) {
    parts *= 10;
  }
  return (dollars * kPriceUnits) + parts;
}

/// Whether `price` is one the exchange's tick table, or the instrument's own, allows.
bool on_tick(const SeedInstrument& instrument, std::int64_t price) {
  // The exchange's: a cent from a dollar up, a hundredth of a cent below.
  std::int64_t from = price >= kPriceUnits ? kPriceUnits : 0;
  std::int64_t tick = price >= kPriceUnits ? 100 : 1;
  for (const SeedTickRule& rule : instrument.tick_table) {
    if (&rule == &instrument.tick_table.front() || price >= rule.from_price) {
      from = rule.from_price;
      tick = rule.tick;
    }
  }
  return price >= from && (price - from) % tick == 0;
}

/// Reads one seed text into `seed`, adding what is wrong with it to `errors`.
void parse_into(std::string_view text, std::string_view source, Seed& seed,
                std::vector<std::string>& errors) {
  toml::table document;
  try {
    document = toml::parse(text, source);
  } catch (const toml::parse_error& error) {
    errors.push_back(
        std::format("{}: line {}: {}", source, error.source().begin.line, error.description()));
    return;
  }
  for (const auto& [key, value] : document) {
    if (key.str() != "market" && key.str() != "instrument") {
      errors.push_back(std::format("{}: unknown table '{}'", source, key.str()));
    }
  }

  // One field of one table: its value, or the default; a wrong type or an
  // unknown key is an error that names the table.
  const auto check_keys = [&](const toml::table& table, const std::string& what,
                              std::initializer_list<std::string_view> known) {
    for (const auto& [key, value] : table) {
      if (std::ranges::find(known, key.str()) == known.end()) {
        errors.push_back(std::format("{}: {}: unknown key '{}'", source, what, key.str()));
      }
    }
  };
  const auto integer = [&](const toml::table& table, const std::string& what, std::string_view key,
                           std::int64_t otherwise, std::int64_t low, std::int64_t high) {
    const toml::node* const node = table.get(key);
    // A key with a default may be left out; `id` and `market` have none.
    if (node == nullptr && otherwise >= low) {
      return otherwise;
    }
    const auto value = node != nullptr ? node->value<std::int64_t>() : std::nullopt;
    if (node == nullptr || !node->is_integer() || !value || *value < low || *value > high) {
      errors.push_back(std::format("{}: {}: {} must be a whole number from {} to {}", source, what,
                                   key, low, high));
      return otherwise;
    }
    return *value;
  };
  const auto string = [&](const toml::table& table, const std::string& what, std::string_view key,
                          std::size_t longest) {
    const toml::node* const node = table.get(key);
    const auto value = node != nullptr ? node->value<std::string>() : std::nullopt;
    if (node == nullptr || !node->is_string() || !value || value->empty() ||
        value->size() > longest) {
      errors.push_back(
          std::format("{}: {}: {} must be text of 1 to {} characters", source, what, key, longest));
      return std::string{};
    }
    return *value;
  };
  const auto price = [&](const toml::table& table, const std::string& what, std::string_view key) {
    const toml::node* const node = table.get(key);
    const auto value = node != nullptr ? node->value<std::string>() : std::nullopt;
    const auto parsed = value && node->is_string() ? parse_price(*value) : std::nullopt;
    if (!parsed || *parsed <= 0 || *parsed > kMaxPrice) {
      errors.push_back(std::format(
          "{}: {}: {} must be dollars as text with at most four decimals, like \"48.20\"", source,
          what, key));
      return std::int64_t{0};
    }
    return *parsed;
  };

  if (const toml::array* const markets = document["market"].as_array()) {
    for (const toml::node& node : *markets) {
      const toml::table* const table = node.as_table();
      if (table == nullptr) {
        errors.push_back(std::format("{}: market must be a table", source));
        continue;
      }
      SeedMarket market;
      const std::string what = std::format("market {}", (*table)["id"].value_or(std::int64_t{0}));
      check_keys(
          *table, what,
          {"id", "name", "schedule", "closed_seconds", "pre_open_seconds", "continuous_seconds",
           "closing_call_seconds", "closing_cutoff_seconds", "max_gtc_days", "holidays"});
      market.market_id = static_cast<std::uint16_t>(integer(*table, what, "id", 0, 1, 65'535));
      market.name = string(*table, what, "name", 32);
      if (table->contains("schedule")) {
        market.schedule_kind = string(*table, what, "schedule", 16);
        if (market.schedule_kind != "compressed" && market.schedule_kind != "real") {
          errors.push_back(
              std::format(R"({}: {}: schedule must be "compressed" or "real")", source, what));
        }
      }
      constexpr std::int64_t kDay = 86'400;
      market.closed_seconds =
          integer(*table, what, "closed_seconds", market.closed_seconds, 1, 7 * kDay);
      market.pre_open_seconds =
          integer(*table, what, "pre_open_seconds", market.pre_open_seconds, 1, kDay);
      market.continuous_seconds =
          integer(*table, what, "continuous_seconds", market.continuous_seconds, 1, kDay);
      market.closing_call_seconds =
          integer(*table, what, "closing_call_seconds", market.closing_call_seconds, 1, kDay);
      market.closing_cutoff_seconds =
          integer(*table, what, "closing_cutoff_seconds", market.closing_cutoff_seconds, 0, kDay);
      if (market.closing_cutoff_seconds > market.closing_call_seconds) {
        errors.push_back(
            std::format("{}: {}: closing_cutoff_seconds must not be longer than the closing call",
                        source, what));
      }
      market.max_gtc_days = integer(*table, what, "max_gtc_days", market.max_gtc_days, 1, 3650);
      if (const toml::node* const holidays = table->get("holidays")) {
        const toml::array* const days = holidays->as_array();
        if (days == nullptr || days->size() > kMaxHolidays) {
          errors.push_back(std::format("{}: {}: holidays must be a list of at most {} days", source,
                                       what, kMaxHolidays));
        } else {
          for (const toml::node& day : *days) {
            const auto value = day.value<std::int64_t>();
            const std::int64_t month = value ? (*value / 100) % 100 : 0;
            const std::int64_t of_month = value ? *value % 100 : 0;
            if (!day.is_integer() || !value || *value < 1970'01'01 || *value > 9999'12'31 ||
                month < 1 || month > 12 || of_month < 1 || of_month > 31) {
              errors.push_back(std::format("{}: {}: a holiday is a day as yyyymmdd", source, what));
            } else {
              market.holidays.push_back(*value);
            }
          }
          std::ranges::sort(market.holidays);
          const auto repeated = std::ranges::unique(market.holidays);
          market.holidays.erase(repeated.begin(), repeated.end());
        }
      }
      seed.markets.push_back(std::move(market));
    }
  }

  if (const toml::array* const instruments = document["instrument"].as_array()) {
    for (const toml::node& node : *instruments) {
      const toml::table* const table = node.as_table();
      if (table == nullptr) {
        errors.push_back(std::format("{}: instrument must be a table", source));
        continue;
      }
      SeedInstrument instrument;
      const std::string what =
          std::format("instrument {}", (*table)["symbol"].value_or(std::string("?")));
      check_keys(*table, what,
                 {"symbol", "market", "name", "sector", "tier", "round_lot", "reference_price",
                  "volatility", "tick_table", "shares", "fund"});
      instrument.symbol = string(*table, what, "symbol", 8);
      if (!std::ranges::all_of(instrument.symbol, [](char c) {
            return (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
          })) {
        errors.push_back(
            std::format("{}: {}: a symbol is capital letters and digits", source, what));
      }
      instrument.market_id =
          static_cast<std::uint16_t>(integer(*table, what, "market", 0, 1, 65'535));
      instrument.display_name = string(*table, what, "name", 64);
      instrument.sector = string(*table, what, "sector", 32);
      instrument.tier = integer(*table, what, "tier", 1, 1, 2);
      instrument.round_lot = integer(*table, what, "round_lot", 100, 1, 1'000'000);
      instrument.reference_price = price(*table, what, "reference_price");
      instrument.volatility = integer(*table, what, "volatility", 3000, 0, 100'000);
      instrument.shares =
          integer(*table, what, "shares", 1'000'000, 1, std::int64_t{1'000'000'000'000});
      instrument.fund = (*table)["fund"].value_or(false);
      if (const toml::node* const rules = table->get("tick_table")) {
        const toml::array* const list = rules->as_array();
        if (list == nullptr || list->empty() || list->size() > kMaxTickRules) {
          errors.push_back(std::format("{}: {}: tick_table must be a list of 1 to {} rules", source,
                                       what, kMaxTickRules));
        } else {
          for (const toml::node& rule : *list) {
            const toml::table* const fields = rule.as_table();
            if (fields == nullptr) {
              errors.push_back(std::format(
                  R"({}: {}: a tick rule is {{ from = "1.00", tick = "0.01" }})", source, what));
              continue;
            }
            check_keys(*fields, what + " tick rule", {"from", "tick"});
            const auto from = (*fields)["from"].value<std::string>();
            const auto parsed_from = from ? parse_price(*from) : std::nullopt;
            const std::int64_t tick = price(*fields, what + " tick rule", "tick");
            if (!parsed_from) {
              errors.push_back(
                  std::format("{}: {}: a tick rule's from must be dollars as text", source, what));
            } else {
              instrument.tick_table.push_back({*parsed_from, tick});
            }
          }
          std::ranges::sort(instrument.tick_table, {}, &SeedTickRule::from_price);
          if (!instrument.tick_table.empty() && instrument.tick_table.front().from_price != 0) {
            errors.push_back(
                std::format("{}: {}: the first tick rule must be from \"0\"", source, what));
          }
          if (std::ranges::adjacent_find(instrument.tick_table, {}, &SeedTickRule::from_price) !=
              instrument.tick_table.end()) {
            errors.push_back(
                std::format("{}: {}: two tick rules start at the same price", source, what));
          }
        }
      }
      if (instrument.reference_price > 0 &&
          std::ranges::none_of(instrument.tick_table,
                               [](const SeedTickRule& rule) { return rule.tick <= 0; }) &&
          !on_tick(instrument, instrument.reference_price)) {
        errors.push_back(std::format("{}: {}: reference_price is not a price its tick table allows",
                                     source, what));
      }
      seed.instruments.push_back(std::move(instrument));
    }
  }
}

/// What can only be wrong about a seed as a whole.
void check_whole(const Seed& seed, std::vector<std::string>& errors) {
  std::set<std::uint16_t> ids;
  std::set<std::string> names;
  for (const SeedMarket& market : seed.markets) {
    if (market.market_id != 0 && !ids.insert(market.market_id).second) {
      errors.push_back(std::format("market {} is there twice", market.market_id));
    }
    if (!market.name.empty() && !names.insert(market.name).second) {
      errors.push_back(std::format("two markets are named '{}'", market.name));
    }
  }
  if (std::ranges::count(seed.instruments, true, &SeedInstrument::fund) > 1) {
    errors.emplace_back("one instrument at most is the fund");
  }
  std::set<std::string> symbols;
  for (const SeedInstrument& instrument : seed.instruments) {
    if (!instrument.symbol.empty() && !symbols.insert(instrument.symbol).second) {
      errors.push_back(std::format("instrument {} is there twice", instrument.symbol));
    }
    if (instrument.market_id != 0 && !ids.contains(instrument.market_id)) {
      errors.push_back(std::format("instrument {}: there is no market {}", instrument.symbol,
                                   instrument.market_id));
    }
  }
  if (seed.markets.empty()) {
    errors.emplace_back("a seed needs at least one market");
  }
}

}  // namespace

std::expected<Seed, std::vector<std::string>> parse_seed(std::string_view toml,
                                                         std::string_view source) {
  Seed seed;
  std::vector<std::string> errors;
  parse_into(toml, source, seed, errors);
  if (errors.empty()) {
    check_whole(seed, errors);
  }
  if (!errors.empty()) {
    return std::unexpected(std::move(errors));
  }
  return seed;
}

std::expected<Seed, std::vector<std::string>> read_seed(const std::filesystem::path& directory) {
  std::vector<std::filesystem::path> files;
  std::error_code failed;
  for (std::filesystem::directory_iterator entry(directory, failed), end; !failed && entry != end;
       entry.increment(failed)) {
    if (entry->path().extension() == ".toml") {
      files.push_back(entry->path());
    }
  }
  if (failed) {
    return std::unexpected(std::vector<std::string>{std::format(
        "cannot read the seed directory {}: {}", directory.string(), failed.message())});
  }
  std::ranges::sort(files);
  Seed seed;
  std::vector<std::string> errors;
  for (const std::filesystem::path& file : files) {
    std::ifstream input(file);
    std::ostringstream text;
    text << input.rdbuf();
    if (!input) {
      errors.push_back(std::format("cannot read {}", file.string()));
      continue;
    }
    parse_into(text.str(), file.filename().string(), seed, errors);
  }
  if (errors.empty()) {
    if (files.empty()) {
      errors.push_back(std::format("no seed files (*.toml) in {}", directory.string()));
    } else {
      check_whole(seed, errors);
    }
  }
  if (!errors.empty()) {
    return std::unexpected(std::move(errors));
  }
  return seed;
}

std::expected<bool, std::string> load_seed(Database& database, const Seed& seed) {
  bool loaded = false;
  const auto done = database.transaction([&]() -> std::expected<void, std::string> {
    auto any = database.prepare("SELECT 1 FROM markets LIMIT 1");
    if (!any) {
      return std::unexpected(std::move(any.error()));
    }
    const auto found = any->step();
    if (!found) {
      return std::unexpected(found.error());
    }
    if (*found) {
      return {};
    }
    auto market = database.prepare(
        "INSERT INTO markets (market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
        " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days)"
        " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)");
    auto holiday = database.prepare("INSERT INTO holidays (market_id, day) VALUES (?, ?)");
    auto instrument = database.prepare(
        "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
        " reference_price, volatility) VALUES (?, ?, ?, ?, ?, ?, ?, ?)");
    auto tick =
        database.prepare("INSERT INTO tick_rules (symbol, from_price, tick) VALUES (?, ?, ?)");
    for (const auto* statement : {&market, &holiday, &instrument, &tick}) {
      if (!*statement) {
        return std::unexpected(statement->error());
      }
    }
    for (const SeedMarket& row : seed.markets) {
      market->bind(1, std::int64_t{row.market_id})
          .bind(2, row.name)
          .bind(3, row.schedule_kind)
          .bind(4, row.closed_seconds)
          .bind(5, row.pre_open_seconds)
          .bind(6, row.continuous_seconds)
          .bind(7, row.closing_call_seconds)
          .bind(8, row.closing_cutoff_seconds)
          .bind(9, row.max_gtc_days);
      if (auto run = market->run(); !run) {
        return run;
      }
      for (const std::int64_t day : row.holidays) {
        holiday->bind(1, std::int64_t{row.market_id}).bind(2, day);
        if (auto run = holiday->run(); !run) {
          return run;
        }
      }
    }
    for (const SeedInstrument& row : seed.instruments) {
      instrument->bind(1, row.symbol)
          .bind(2, std::int64_t{row.market_id})
          .bind(3, row.display_name)
          .bind(4, row.sector)
          .bind(5, row.tier)
          .bind(6, row.round_lot)
          .bind(7, row.reference_price)
          .bind(8, row.volatility);
      if (auto run = instrument->run(); !run) {
        return run;
      }
      for (const SeedTickRule& rule : row.tick_table) {
        tick->bind(1, row.symbol).bind(2, rule.from_price).bind(3, rule.tick);
        if (auto run = tick->run(); !run) {
          return run;
        }
      }
    }
    if (const auto known = add_from_seed(database, seed); !known) {
      return std::unexpected(known.error());
    }
    loaded = true;
    return {};
  });
  if (!done) {
    return std::unexpected(done.error());
  }
  return loaded;
}

std::expected<std::int64_t, std::string> add_from_seed(Database& database, const Seed& seed) {
  auto there = database.prepare("SELECT 1 FROM instruments WHERE symbol = ?");
  auto add = database.prepare(
      "INSERT INTO instruments (symbol, market_id, display_name, sector, tier, round_lot,"
      " reference_price, volatility) SELECT ?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8"
      " WHERE EXISTS (SELECT 1 FROM markets WHERE market_id = ?2)");
  auto tick =
      database.prepare("INSERT INTO tick_rules (symbol, from_price, tick) VALUES (?, ?, ?)");
  // A market tells how many instruments it has: with another one it is another market.
  auto changed = database.prepare("UPDATE markets SET revision = revision + 1 WHERE market_id = ?");
  auto known = database.prepare(
      "INSERT INTO companies (symbol, shares, base, fund)"
      " SELECT i.symbol, ?2, CASE WHEN COALESCE(p.last, 0) > 0 THEN p.last"
      "  ELSE COALESCE(p.previous_close, i.reference_price) END, ?3"
      " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol WHERE i.symbol = ?1"
      " ON CONFLICT DO NOTHING");
  for (const auto* statement : {&there, &add, &tick, &changed, &known}) {
    if (!*statement) {
      return std::unexpected(statement->error());
    }
  }
  std::int64_t added = 0;
  for (const SeedInstrument& row : seed.instruments) {
    const auto found = there->bind(1, row.symbol).step();
    if (!found) {
      return std::unexpected(found.error());
    }
    const bool listed = *found;
    there->reset();
    if (!listed) {
      if (auto run = add->bind(1, row.symbol)
                         .bind(2, std::int64_t{row.market_id})
                         .bind(3, row.display_name)
                         .bind(4, row.sector)
                         .bind(5, row.tier)
                         .bind(6, row.round_lot)
                         .bind(7, row.reference_price)
                         .bind(8, row.volatility)
                         .run();
          !run) {
        return std::unexpected(std::move(run.error()));
      }
      if (database.changes() == 0) {
        continue;
      }
      for (const SeedTickRule& rule : row.tick_table) {
        if (auto run = tick->bind(1, row.symbol).bind(2, rule.from_price).bind(3, rule.tick).run();
            !run) {
          return std::unexpected(std::move(run.error()));
        }
      }
      if (auto run = changed->bind(1, std::int64_t{row.market_id}).run(); !run) {
        return std::unexpected(std::move(run.error()));
      }
      ++added;
    }
    if (auto run = known->bind(1, row.symbol)
                       .bind(2, row.shares)
                       .bind(3, std::int64_t{row.fund ? 1 : 0})
                       .run();
        !run) {
      return std::unexpected(std::move(run.error()));
    }
  }
  return added;
}

std::expected<Seed, std::string> read_reference_data(Database& database) {
  Seed seed;
  auto markets = database.prepare(
      "SELECT market_id, name, schedule_kind, closed_seconds, pre_open_seconds,"
      " continuous_seconds, closing_call_seconds, closing_cutoff_seconds, max_gtc_days,"
      " revision FROM markets ORDER BY market_id");
  auto holidays = database.prepare("SELECT day FROM holidays WHERE market_id = ? ORDER BY day");
  auto instruments = database.prepare(
      "SELECT i.symbol, i.market_id, i.display_name, i.sector, i.tier, i.round_lot,"
      " i.reference_price, i.volatility, i.revision, COALESCE(c.shares, 1000000),"
      " COALESCE(c.base, i.reference_price), COALESCE(c.fund, 0), COALESCE(c.status, 0),"
      " COALESCE(c.splits, 0)"
      " FROM instruments i LEFT JOIN companies c ON c.symbol = i.symbol ORDER BY i.symbol");
  auto ticks = database.prepare(
      "SELECT from_price, tick FROM tick_rules WHERE symbol = ? ORDER BY from_price");
  for (const auto* statement : {&markets, &holidays, &instruments, &ticks}) {
    if (!*statement) {
      return std::unexpected(statement->error());
    }
  }
  // Steps a statement over its rows, giving each to `row`.
  const auto each = [](Statement& statement, auto row) -> std::expected<void, std::string> {
    while (true) {
      const auto more = statement.step();
      if (!more) {
        return std::unexpected(more.error());
      }
      if (!*more) {
        statement.reset();
        return {};
      }
      row();
    }
  };
  if (auto read = each(*markets,
                       [&] {
                         SeedMarket& market = seed.markets.emplace_back();
                         market.market_id = static_cast<std::uint16_t>(markets->integer(0));
                         market.name = markets->text(1);
                         market.schedule_kind = markets->text(2);
                         market.closed_seconds = markets->integer(3);
                         market.pre_open_seconds = markets->integer(4);
                         market.continuous_seconds = markets->integer(5);
                         market.closing_call_seconds = markets->integer(6);
                         market.closing_cutoff_seconds = markets->integer(7);
                         market.max_gtc_days = markets->integer(8);
                         market.revision = markets->integer(9);
                       });
      !read) {
    return std::unexpected(std::move(read.error()));
  }
  for (SeedMarket& market : seed.markets) {
    holidays->bind(1, std::int64_t{market.market_id});
    if (auto read = each(*holidays, [&] { market.holidays.push_back(holidays->integer(0)); });
        !read) {
      return std::unexpected(std::move(read.error()));
    }
  }
  if (auto read = each(*instruments,
                       [&] {
                         SeedInstrument& instrument = seed.instruments.emplace_back();
                         instrument.symbol = instruments->text(0);
                         instrument.market_id = static_cast<std::uint16_t>(instruments->integer(1));
                         instrument.display_name = instruments->text(2);
                         instrument.sector = instruments->text(3);
                         instrument.tier = instruments->integer(4);
                         instrument.round_lot = instruments->integer(5);
                         instrument.reference_price = instruments->integer(6);
                         instrument.volatility = instruments->integer(7);
                         instrument.revision = instruments->integer(8);
                         instrument.shares = instruments->integer(9);
                         instrument.base = instruments->integer(10);
                         instrument.fund = instruments->integer(11) != 0;
                         instrument.gone = instruments->integer(12) == 2;
                         instrument.splits = instruments->integer(13);
                       });
      !read) {
    return std::unexpected(std::move(read.error()));
  }
  for (SeedInstrument& instrument : seed.instruments) {
    ticks->bind(1, instrument.symbol);
    if (auto read =
            each(*ticks,
                 [&] { instrument.tick_table.push_back({ticks->integer(0), ticks->integer(1)}); });
        !read) {
      return std::unexpected(std::move(read.error()));
    }
  }
  return seed;
}

}  // namespace dse::data

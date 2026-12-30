#include "dse/data/firms_told.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <span>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "dse/common/log.hpp"
#include "dse/data/firms.hpp"
#include "dse/dds/topics.hpp"

namespace dse::data {

namespace {

constexpr std::int64_t kSecond = 1'000'000'000;
/// A report older than this is history when it is recorded.
constexpr std::int64_t kFloorWithin = 10 * kSecond;
/// The people whose results are told. A guest account is made for each at most, and no exchange
/// makes this many in a trading day (§ Security).
constexpr std::int64_t kMostPeople = 4096;

struct Cell {
  std::int64_t bought = 0;
  std::int64_t sold = 0;
  std::uint32_t trades = 0;
};

wire::FirmFigures to_wire(const Firm& firm, const Firms& all, std::int64_t now) {
  wire::FirmFigures figures;
  figures.account_id(static_cast<std::uint64_t>(firm.account_id));
  figures.name(firm.name.c_str());
  figures.firm_name(firm.firm_name.c_str());
  figures.firm_id(firm.firm_id.c_str());
  figures.since(firm.since);
  figures.computed_at(now);
  figures.trading_day(all.day);
  figures.all_trades(static_cast<std::uint64_t>(all.trades));
  figures.with_people(static_cast<std::uint64_t>(all.with_people));
  figures.trades(static_cast<std::uint64_t>(firm.trades));
  figures.shares(firm.shares);
  figures.made(firm.made);
  figures.open_orders(static_cast<std::uint32_t>(firm.open_orders));
  figures.last_minute(all.last_minute);
  for (const std::int64_t trades : firm.minutes) {
    figures.minutes().push_back(static_cast<std::uint32_t>(trades));
  }
  for (const FirmHolding& held : firm.last_day_shares) {
    wire::FirmShares shares;
    shares.symbol(held.symbol);
    shares.quantity(held.quantity);
    figures.last_day_shares().push_back(shares);
  }
  for (const FirmOrder& order : firm.last_day_largest) {
    wire::FirmTrade trade;
    trade.symbol(order.symbol);
    trade.side(static_cast<wire::Side>(static_cast<std::uint32_t>(order.side)));
    trade.quantity(order.quantity);
    trade.notional(order.notional);
    figures.last_day_largest().push_back(trade);
  }
  return figures;
}

/// A person's results, `from` the firm of that number on: a row has room for so many, and one who
/// has traded with more has another.
wire::ResultRow to_wire(const Results& results, std::size_t from) {
  wire::ResultRow row;
  row.account_id(static_cast<std::uint64_t>(results.account_id));
  row.display_name(results.display_name.c_str());
  row.kind(results.kind == "github" ? wire::AccountKind::GITHUB : wire::AccountKind::GUEST);
  for (const Against& against : std::span(results.firms).subspan(from)) {
    if (row.firms().size() == wire::MOST_FIRMS) {
      break;
    }
    wire::AgainstFirm firm;
    firm.firm_account_id(static_cast<std::uint64_t>(against.firm_id));
    firm.trades(static_cast<std::uint32_t>(against.trades));
    firm.made(against.made);
    row.firms().push_back(firm);
  }
  return row;
}

}  // namespace

struct FirmsTold::State {
  dds::Participant* participant = nullptr;
  dds::Writer<wire::FirmFigures> figures;
  dds::Writer<wire::ResultChunk> results;
  dds::Writer<wire::FloorSecond> seconds;
  /// The simulated traders' accounts, as of the last time their figures were told; every other
  /// account is a person's.
  std::set<std::uint64_t> firms;
  /// By second, symbol and account.
  std::map<std::tuple<std::int64_t, std::string, std::uint64_t>, Cell> cells;
  std::int64_t floor_due = 0;

  void send(wire::FloorSecond& second) {
    // What a gateway that is behind misses is a moment of a picture.
    [[maybe_unused]] const bool written = seconds.write(second);
    second.cells().clear();
  }
};

FirmsTold::FirmsTold(std::unique_ptr<State> state) : state_(std::move(state)) {}

FirmsTold::~FirmsTold() {
  state_->participant->close(state_->figures);
  state_->participant->close(state_->results);
  state_->participant->close(state_->seconds);
}

std::expected<std::unique_ptr<FirmsTold>, std::string> FirmsTold::create(
    dds::Participant& participant) {
  auto figures = participant.writer(dds::kFirms);
  auto results = participant.writer(dds::kResults);
  auto seconds = participant.writer(dds::kFloor);
  if (!figures || !results || !seconds) {
    return std::unexpected(!figures   ? figures.error()
                           : !results ? results.error()
                                      : seconds.error());
  }
  auto state = std::make_unique<State>();
  state->participant = &participant;
  state->figures = *figures;
  state->results = *results;
  state->seconds = *seconds;
  return std::unique_ptr<FirmsTold>(new FirmsTold(std::move(state)));
}

void FirmsTold::heard(const wire::ExecutionReport& report, std::int64_t now) {
  if (report.exec_type() != wire::ExecType::TRADE || now - report.timestamp() > kFloorWithin) {
    return;
  }
  Cell& cell = state_->cells[{report.timestamp() / kSecond, std::string{report.symbol().c_str()},
                              report.account_id()}];
  (report.side() == wire::Side::BUY ? cell.bought : cell.sold) +=
      report.last_price() * report.last_quantity();
  ++cell.trades;
}

void FirmsTold::floor(std::int64_t now) {
  if (now < state_->floor_due) {
    return;
  }
  state_->floor_due = now + kSecond;
  if (state_->firms.empty()) {
    // Nobody is simulated, or who is has yet to be read.
    state_->cells.clear();
    return;
  }
  // People are one side of the floor together: nobody's own trades are told.
  std::map<std::tuple<std::int64_t, std::string, std::uint64_t>, Cell> sides;
  for (const auto& [key, cell] : std::exchange(state_->cells, {})) {
    const auto& [at, symbol, account] = key;
    Cell& side = sides[{at, symbol, state_->firms.contains(account) ? account : 0}];
    side.bought += cell.bought;
    side.sold += cell.sold;
    side.trades += cell.trades;
  }
  wire::FloorSecond second;
  for (const auto& [key, cell] : sides) {
    const auto& [at, symbol, account] = key;
    if (!second.cells().empty() &&
        (second.second() != at || second.cells().size() == wire::FLOOR_CELLS)) {
      state_->send(second);
    }
    second.second(at);
    wire::FloorCell said;
    said.symbol(symbol);
    said.account_id(account);
    said.bought(cell.bought);
    said.sold(cell.sold);
    said.trades(cell.trades);
    second.cells().push_back(said);
  }
  if (!second.cells().empty()) {
    state_->send(second);
  }
}

void FirmsTold::say(Store& store, std::int64_t now) {
  const auto all = store.read([now](Database& database) { return firms(database, now); });
  const auto people =
      store.read([now](Database& database) { return firm_results(database, now, kMostPeople); });
  if (!all || !people) {
    LOG_WARNING(log::logger(), "the simulated traders' figures could not be read: {}",
                !all ? all.error() : people.error());
    return;
  }
  state_->firms.clear();
  for (const Firm& firm : all->firms) {
    state_->firms.insert(static_cast<std::uint64_t>(firm.account_id));
    [[maybe_unused]] const bool written = state_->figures.write(to_wire(firm, *all, now));
  }
  std::vector<wire::ResultRow> rows;
  for (const Results& person : *people) {
    for (std::size_t from = 0; from < person.firms.size(); from += wire::MOST_FIRMS) {
      rows.push_back(to_wire(person, from));
    }
  }
  const std::size_t chunks =
      std::max<std::size_t>(1, (rows.size() + wire::RESULT_ROWS - 1) / wire::RESULT_ROWS);
  for (std::size_t i = 0; i < chunks; ++i) {
    wire::ResultChunk chunk;
    chunk.chunk(static_cast<std::uint32_t>(i));
    chunk.chunks(static_cast<std::uint32_t>(chunks));
    chunk.computed_at(now);
    for (std::size_t row = i * wire::RESULT_ROWS;
         row < std::min(rows.size(), (i + 1) * wire::RESULT_ROWS); ++row) {
      chunk.rows().push_back(rows[row]);
    }
    [[maybe_unused]] const bool written = state_->results.write(chunk);
  }
}

}  // namespace dse::data

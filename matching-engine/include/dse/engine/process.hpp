#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/common/service.hpp"
#include "dse/engine/market.hpp"
#include "dse/wire/ref.hpp"

/// The matching engine as a process (§ Matching engine): the library's parts on their
/// threads, between DDS at both ends.
namespace dse::engine {

/// A market as the reference data describes it: what its `Market` is made from.
struct MarketSetup {
  MarketConfig config;
  std::string name;
  /// In symbol order, so that the same reference data always makes the same market.
  std::vector<Instrument> instruments;
  /// How far the data service's record of the market goes (`LastPricesPage`), and the orders open
  /// in it: asked for only when there is no journal.
  std::uint64_t recorded = 0;
  std::vector<Leftover> leftovers;
};

/// The engine's configuration of a market from its reference record.
[[nodiscard]] MarketConfig market_from(const wire::Market& market, std::uint32_t max_orders);

/// An instrument from its reference record, or why it cannot be traded here.
[[nodiscard]] std::expected<Instrument, std::string> instrument_from(
    const wire::Instrument& instrument);

/// The engine's own part of its process. It joins DDS, waits for the
/// reference data of the markets it is to own, makes sure no other engine
/// owns one of them, brings its markets back from the journal (or, the first
/// time, starts them from the data service's last prices), and then runs:
/// a listener takes order requests off DDS, the sequencer journals them, the
/// matching threads match, the publisher writes what they put out.
[[nodiscard]] std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_engine(
    const ServiceContext& context);

}  // namespace dse::engine

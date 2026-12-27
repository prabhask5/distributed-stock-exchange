#pragma once

#include <cstddef>
#include <expected>
#include <string>

#include "dse/data/seed.hpp"
#include "dse/dds/participant.hpp"
#include "dse/wire/ref.hpp"

/// Reference data on `dse.ref.v1` (§ Messaging and § Data service): one keyed record per
/// market and per instrument, kept for late joiners.
namespace dse::data {

/// A market as the wire carries it, schedule and holidays included, with how
/// many instruments it has.
[[nodiscard]] wire::ReferenceRecord to_wire(const SeedMarket& market, std::uint32_t instruments);

/// An instrument as the wire carries it. One without a tick table of its own
/// is published with the exchange's, so that no consumer has to know it.
[[nodiscard]] wire::ReferenceRecord to_wire(const SeedInstrument& instrument);

/// Writes every market, then every instrument. Returns how many records were
/// written, or which one the writer did not take.
[[nodiscard]] std::expected<std::size_t, std::string> publish_reference_data(
    dds::Writer<wire::ReferenceRecord>& writer, const Seed& reference);

}  // namespace dse::data

#pragma once

#include "dse/engine/outputs.hpp"
#include "dse/engine/sequencer.hpp"
#include "dse/engine/view.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/md.hpp"
#include "dse/wire/orders.hpp"
#include "dse/wire/snapshot.hpp"

/// Between the wire types (idl/) and the engine's own (types.hpp). The
/// engine's enumerations have the numeric values of the wire's, which the
/// source file asserts; nothing here allocates.
namespace dse::engine {

/// The input a gateway's request is. False for a request the engine does not
/// take: a value it has no enumerator for, or an operator command. The request
/// must be well formed (`dds::well_formed`), as everything a `dds::Reader`
/// hands out is.
[[nodiscard]] bool from_wire(const wire::OrderRequest& request, Routed& routed);

/// An order as the data service last knew it, open in a journal that is lost.
[[nodiscard]] Leftover leftover_from(const wire::ExecutionReport& order);

/// An execution report as the wire carries it. `numbered` must hold a `Report`.
void to_wire(const Numbered& numbered, wire::ExecutionReport& report);

/// A market-data update as the wire carries it. `numbered` must not hold a `Report`.
void to_wire(const Numbered& numbered, wire::MarketDataUpdate& update);

/// What every chunk of one book snapshot says of the stream it belongs to.
struct SnapshotStamp {
  /// The last output of the market, and the last market-data update, that the snapshot includes.
  std::uint64_t market_seq = 0;
  std::uint64_t md_stream_seq = 0;
  /// Shared by the chunks of one snapshot.
  std::uint64_t snapshot_id = 0;
  /// The retransmission request it answers; 0 for a periodic snapshot.
  std::uint64_t request_id = 0;
};

/// How many chunks a snapshot of the book takes: one for every
/// `SNAPSHOT_LEVELS_PER_CHUNK` levels, and one for a book with none.
[[nodiscard]] std::uint32_t snapshot_chunks(const BookView& book) noexcept;

/// Chunk `chunk` of a snapshot of `book`: the bids from the highest, then the
/// offers from the lowest. Every chunk carries the phase, the halt and the statistics.
void to_wire(const MarketView& view, const BookView& book, const SnapshotStamp& stamp,
             std::uint32_t chunk, wire::BookSnapshot& snapshot);

}  // namespace dse::engine

#pragma once

#include "dse/engine/outputs.hpp"
#include "dse/engine/sequencer.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/md.hpp"
#include "dse/wire/orders.hpp"

/// Between the wire types (idl/) and the engine's own (types.hpp). The
/// engine's enumerations have the numeric values of the wire's, which the
/// source file asserts; nothing here allocates.
namespace dse::engine {

/// The input a gateway's request is. False for a request the engine does not
/// take: a value it has no enumerator for, or an operator command. The request
/// must be well formed (`dds::well_formed`), as everything a `dds::Reader`
/// hands out is.
[[nodiscard]] bool from_wire(const wire::OrderRequest& request, Routed& routed);

/// An execution report as the wire carries it. `numbered` must hold a `Report`.
void to_wire(const Numbered& numbered, wire::ExecutionReport& report);

/// A market-data update as the wire carries it. `numbered` must not hold a `Report`.
void to_wire(const Numbered& numbered, wire::MarketDataUpdate& update);

}  // namespace dse::engine

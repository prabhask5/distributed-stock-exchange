#pragma once

#include <cstdint>

#include "dse/engine/journal.hpp"

namespace dse::engine::test {

inline constexpr std::uint16_t kTortureMarket = 5;
/// Small segments, so that the kill loop crosses many segment boundaries.
inline constexpr std::uint64_t kTortureSegment = 2 * Journal::kMaxBatch;

/// The input the writer journals as record `seq`: a function of `seq` alone,
/// so that whoever reads the journal can tell a right record from a wrong one.
[[nodiscard]] inline Input record_input(std::uint64_t seq) noexcept {
  Input input;
  input.input_seq = seq;
  input.timestamp = static_cast<std::int64_t>(seq * 17);
  input.account_id = seq % 1000;
  input.client_order_id = seq ^ 0x5555'5555'5555'5555ULL;
  input.price = static_cast<Price>(seq % 100'000) + 1;
  input.quantity = static_cast<Quantity>(seq % 977) + 1;
  input.symbol = Symbol("TORTURE");
  return input;
}

}  // namespace dse::engine::test

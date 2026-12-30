#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "dse/world/firms.hpp"

/// Who the simulated traders are to the people who trade with them (§ Simulator): invented firms,
/// and small traders. The simulator and the data service know each by its bot's name; the pages, by
/// these.
namespace dse::gateway::sim {

using world::FirmName;
using world::kFirms;
using world::Style;

/// The kinds of small trader. The crowd has as many of each as of any other.
enum class SmallKind : std::uint8_t {
  dip_buyer,
  chaser,
  panicker,
  holder,
  day_trader,
  rumour_follower,
  superfan,
  chart_reader,
  penny_hunter,
  copycat,
  gambler,
  saver,
};
inline constexpr std::size_t kSmallKinds = 12;
/// How many small traders there are, ten of each kind.
inline constexpr std::size_t kCrowd = 120;

/// What small trader number `index` (from 0) is, and is called by the bot's name and by people.
[[nodiscard]] constexpr SmallKind small_kind(std::size_t index) noexcept {
  return static_cast<SmallKind>(index % kSmallKinds);
}
/// `small-001` to `small-120`.
[[nodiscard]] std::string small_bot(std::size_t index);
/// `dipqueen_dot`: a name of its own each.
[[nodiscard]] std::string small_name(std::size_t index);

}  // namespace dse::gateway::sim

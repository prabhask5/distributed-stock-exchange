#pragma once

#include <array>
#include <cstdint>
#include <string_view>

/// Who the simulated traders are to the people who trade with them (§ Simulator): invented firms.
/// The simulator and the data service know each by its bot's name; the pages, by these.
namespace dse::gateway::sim {

/// How a firm trades.
enum class Style : std::uint8_t {
  market_maker,
  patient,
  impulsive,
  momentum,
  contrarian,
  auctions,
  steady,
  pairs,
};

struct FirmName {
  /// The bot's (`bot_name`).
  std::string_view bot;
  /// What the API and the address of its page know it by.
  std::string_view id;
  std::string_view name;
  Style style = Style::market_maker;
};

/// In the order the pages show them, which is that of `Bot`.
inline constexpr std::array<FirmName, 10> kFirms{{
    {.bot = "maker-1", .id = "halden-pryce", .name = "Halden Pryce", .style = Style::market_maker},
    {.bot = "maker-2", .id = "orrin-wake", .name = "Orrin & Wake", .style = Style::market_maker},
    {.bot = "maker-3",
     .id = "lowmark-capital",
     .name = "Lowmark Capital",
     .style = Style::market_maker},
    {.bot = "noise", .id = "slowbridge-trust", .name = "Slowbridge Trust", .style = Style::patient},
    {.bot = "taker",
     .id = "quickfall-trading",
     .name = "Quickfall Trading",
     .style = Style::impulsive},
    {.bot = "momentum",
     .id = "trendrow-partners",
     .name = "Trendrow Partners",
     .style = Style::momentum},
    {.bot = "contrarian",
     .id = "counterwick-capital",
     .name = "Counterwick Capital",
     .style = Style::contrarian},
    {.bot = "auctions",
     .id = "twobell-brothers",
     .name = "Twobell Brothers",
     .style = Style::auctions},
    {.bot = "steady",
     .id = "tallowmere-pensions",
     .name = "Tallowmere Pensions",
     .style = Style::steady},
    {.bot = "pairs",
     .id = "twinmarsh-research",
     .name = "Twinmarsh Research",
     .style = Style::pairs},
}};

}  // namespace dse::gateway::sim

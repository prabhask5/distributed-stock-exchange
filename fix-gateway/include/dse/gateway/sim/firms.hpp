#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

/// Who the simulated traders are to the people who trade with them (§ Simulator): invented firms,
/// and small traders. The simulator and the data service know each by its bot's name; the pages, by
/// these.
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
  high_speed,
  news,
  index_fund,
  short_seller,
  activist,
  world_events,
  value,
  growth,
  big_blocks,
  cautious,
  takeovers,
  leveraged,
  machine,
  giant,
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
inline constexpr std::array<FirmName, 24> kFirms{{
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
    {.bot = "fund-speed", .id = "nanowick", .name = "Nanowick", .style = Style::high_speed},
    {.bot = "fund-news", .id = "farrow-gale", .name = "Farrow Gale", .style = Style::news},
    {.bot = "fund-index",
     .id = "evenhall-index",
     .name = "Evenhall Index",
     .style = Style::index_fund},
    {.bot = "fund-short",
     .id = "bleakmoor-capital",
     .name = "Bleakmoor Capital",
     .style = Style::short_seller},
    {.bot = "fund-activist",
     .id = "ironpetal-partners",
     .name = "Ironpetal Partners",
     .style = Style::activist},
    {.bot = "fund-macro",
     .id = "marrowgate-macro",
     .name = "Marrowgate Macro",
     .style = Style::world_events},
    {.bot = "fund-value",
     .id = "plumfield-value",
     .name = "Plumfield Value",
     .style = Style::value},
    {.bot = "fund-growth",
     .id = "highlark-growth",
     .name = "Highlark Growth",
     .style = Style::growth},
    {.bot = "fund-blocks",
     .id = "stonemere-bank",
     .name = "Stonemere Bank",
     .style = Style::big_blocks},
    {.bot = "fund-cautious",
     .id = "umberline-insurance",
     .name = "Umberline Insurance",
     .style = Style::cautious},
    {.bot = "fund-takeovers",
     .id = "dovecote-arbitrage",
     .name = "Dovecote Arbitrage",
     .style = Style::takeovers},
    {.bot = "fund-leveraged",
     .id = "cindervane-capital",
     .name = "Cindervane Capital",
     .style = Style::leveraged},
    {.bot = "fund-machine",
     .id = "nightwhistle-quant",
     .name = "Nightwhistle Quant",
     .style = Style::machine},
    {.bot = "fund-giant",
     .id = "tidewall-state-fund",
     .name = "Tidewall State Fund",
     .style = Style::giant},
}};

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

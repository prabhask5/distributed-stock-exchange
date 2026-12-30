#pragma once

#include <cstdint>
#include <expected>
#include <string>
#include <vector>

#include "dse/data/database.hpp"
#include "dse/wire/firms.hpp"
#include "dse/wire/news.hpp"

/// The night between two trading days (§ Data service, "The night"). While the market is closed
/// the exchange settles: fees and rewards, what it costs to owe money or shares, dividends and
/// splits; companies that have failed leave and others come; a firm that has lost what it had is
/// wound up, and another takes its place. All of it once a night, in one transaction.
namespace dse::data {

/// How many companies there may be, in all and of one industry, and how many come for each that
/// leaves.
inline constexpr std::int64_t kMostCompanies = 100;
inline constexpr std::int64_t kMostOfASector = 20;
inline constexpr std::int64_t kComeForEach = 2;

struct Night {
  /// It has been done now, and not before.
  bool done = false;
  /// Companies came, left or were split: whoever has the reference data needs it again.
  bool listing_changed = false;
  std::vector<wire::Headline> headlines;
};
/// What is due in the night before `trading_day`; nothing when that has been done. The market is
/// closed, and what it did yesterday is recorded.
[[nodiscard]] std::expected<Night, std::string> settle_the_night(Database& database,
                                                                 std::int64_t trading_day,
                                                                 std::int64_t now);

/// Gives the companies that have no business yet one, without waiting for a night.
[[nodiscard]] std::expected<void, std::string> begin_businesses(Database& database,
                                                                std::int64_t trading_day,
                                                                std::int64_t now);

/// Every company that is listed, with its business, and what there is of it to borrow.
[[nodiscard]] std::expected<std::vector<wire::Company>, std::string> companies_of(
    Database& database, std::int64_t trading_day);
/// What it costs in a year to borrow a share of which `lent` of `lendable` are lent, in hundredths
/// of a percent.
[[nodiscard]] std::int64_t lending_rate(std::int64_t lent, std::int64_t lendable) noexcept;

/// The firms that have gone under, the newest first.
[[nodiscard]] std::expected<wire::ClosedFirms, std::string> closed_firms(Database& database);

/// How much `trading_day` was like a day of a real exchange (§ Realism): worked out and kept.
[[nodiscard]] std::expected<void, std::string> keep_realism(Database& database,
                                                            std::int64_t trading_day,
                                                            std::int64_t opened,
                                                            std::int64_t closed);

}  // namespace dse::data

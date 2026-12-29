#pragma once

// The invented world of the exchange (§ News): what can happen in it, how often it does, and on
// which day each company says what it earned. Countries, people and companies are made up, and
// none is meant to be a real one.

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/sim/random.hpp"
#include "dse/wire/news.hpp"

namespace dse::gateway::sim {

/// A company as a story needs to know it.
struct Subject {
  std::string symbol;
  std::string name;
  std::string sector;
  /// Its price, in ten-thousandths of a dollar.
  std::int64_t price = 0;
  /// The fund: nothing happens to it by itself.
  bool fund = false;
};

/// A story that can be told: for the owner's button, and for who draws one.
struct Story {
  std::string_view id;
  wire::HeadlineKind kind = wire::HeadlineKind::COMPANY_NEWS;
  /// `{company}` is the company it is of, `{other}` another one.
  std::string_view title;
  std::string_view detail;
  /// The sector the company is of; empty for any. For news of industries, those it is about,
  /// divided by `|`.
  std::string_view sector;
  /// What it makes of the worth of what it is about, in percent: between these.
  double from = 0;
  double to = 0;
  /// And of other sectors: `Energy:+8|Financials:+3`.
  std::string_view others;
  /// What it does to the mood, from -1 to 1.
  double mood = 0;
  /// The simulated trader it is about.
  std::string_view trader;
  bool forced = false;
  bool takeover = false;
};
[[nodiscard]] std::span<const Story> stories() noexcept;
[[nodiscard]] const Story* story(std::string_view id) noexcept;

/// The story as a headline, of `symbol` or of a company it draws. Nothing when the exchange has no
/// company it could be of.
[[nodiscard]] std::optional<wire::Headline> tell(const Story& story,
                                                 std::span<const Subject> subjects, Random& random,
                                                 std::string_view symbol = {});

/// How much a story shakes: what decides how often one of its size is told.
enum class Size : std::uint8_t { small, big, shock };
[[nodiscard]] Size size_of(const Story& story) noexcept;

/// A company says what it earned: about a quarter of them each trading day.
struct Results {
  std::string symbol;
  /// How much of continuous trading has gone by then, from 0 to 1.
  double at = 0;
  /// What everybody expects a share to have earned, in cents, and what it did.
  std::int64_t expected = 0;
  std::int64_t earned = 0;
};
/// Those of a trading day, the first first: the same wherever it is worked out.
[[nodiscard]] std::vector<Results> results_of(std::int64_t trading_day,
                                              std::span<const Subject> subjects);
[[nodiscard]] wire::Headline tell(const Results& results, const Subject& subject, Random& random);

/// When stories are told by themselves (§ News): something small every five to ten minutes of a
/// four-hour day, something big about once an hour, and a shock about once a day.
class NewsDesk {
 public:
  NewsDesk(std::uint64_t seed) : random_(seed) {}

  /// `seconds` of a day of `day_seconds` of continuous trading have passed, and `gone` of the day
  /// (from 0 to 1): what is to be out now.
  [[nodiscard]] std::vector<wire::Headline> turn(std::int64_t trading_day, double gone,
                                                 double seconds, double day_seconds,
                                                 std::span<const Subject> subjects);

 private:
  Random random_;
  std::int64_t day_ = -1;
  double told_to_ = 0;
  /// Seconds of trading since the last that was drawn: two do not come on top of each other.
  double quiet_ = 0;
};

}  // namespace dse::gateway::sim

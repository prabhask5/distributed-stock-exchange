#pragma once

// The invented world of the exchange (§ News): what can happen in it, how often it does, and on
// which day each company says what it earned. Countries, people and companies are made up, and
// none is meant to be a real one.

#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/sim/random.hpp"
#include "dse/wire/news.hpp"
#include "dse/world/weather.hpp"

namespace dse::gateway::sim {

/// A company as a story needs to know it.
struct Subject {
  std::string symbol;
  std::string name;
  std::string sector;
  /// Its price, in ten-thousandths of a dollar.
  std::int64_t price = 0;
  /// The fund: nothing happens to it by itself. What happens to everything is said of it.
  bool fund = false;
  /// Its business (§ News, "What a company earns"), in ten-thousandths of a dollar a share: what
  /// everybody expects of the quarter that it tells of next, when that is (the trading day, and how
  /// much of its continuous trading has gone by then, from 0 to 1), what it will say, and what it
  /// will say of the quarter after. A day of -1: nobody knows of any.
  std::int64_t expected = 0;
  std::int64_t results_day = -1;
  double results_at = 0;
  std::int64_t will_say = 0;
  std::int64_t will_expect = 0;
};

/// A story that can be told: for the owner's button, and for who draws one.
struct Story {
  std::string_view id;
  wire::HeadlineKind kind = wire::HeadlineKind::COMPANY_NEWS;
  /// `{company}` is the company it is of, `{other}` another one, `{trader}` the simulated trader.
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
  /// It comes when it is due, or when the owner lets it out: never by chance.
  bool due_only = false;
};
[[nodiscard]] std::span<const Story> stories() noexcept;
[[nodiscard]] const Story* story(std::string_view id) noexcept;

/// The story as a headline, of `symbol` or of a company it draws. `trader` is what the simulated
/// trader it is about is called now; empty for the first of its kind. Nothing when the exchange has no
/// company it could be of.
[[nodiscard]] std::optional<wire::Headline> tell(const Story& story,
                                                 std::span<const Subject> subjects, Random& random,
                                                 std::string_view symbol = {},
                                                 std::string_view trader = {});

/// How much a story shakes: what decides how often one of its size is told.
enum class Size : std::uint8_t { small, big, shock };
[[nodiscard]] Size size_of(const Story& story) noexcept;

/// A company says what it earned, and what it expects next.
[[nodiscard]] wire::Headline tell_results(const Subject& subject, Random& random);

/// Of continuous trading, this much has gone by when the central bank says what it has decided, on
/// the days on which it meets, and when the month's numbers of the economy come out, on others.
inline constexpr double kBankAt = 0.7;
inline constexpr double kNumbersAt = 0.04;
/// What the bank has decided on its trading day.
[[nodiscard]] wire::Headline tell_bank(const world::Economy& economy,
                                       std::span<const Subject> subjects, Random& random);
/// How fast prices rise, or how many are out of work, against what it was a while ago. Nothing on
/// the days that have neither.
[[nodiscard]] std::optional<wire::Headline> tell_numbers(std::int64_t trading_day,
                                                         std::span<const Subject> subjects,
                                                         Random& random);
/// Somebody whose work it is to look at companies says what a share should cost.
[[nodiscard]] std::optional<wire::Headline> tell_analyst(std::span<const Subject> subjects,
                                                         Random& random);

/// When stories are told by themselves (§ News): something small every seven or eight minutes,
/// something big about once an hour, and a shock about once a day; and what is due, when it is.
class NewsDesk {
 public:
  explicit NewsDesk(std::uint64_t seed) : random_(seed) {}

  /// The firm behind a bot is called so now.
  void named(std::string_view bot, std::string_view name) {
    names_.insert_or_assign(std::string{bot}, std::string{name});
  }

  /// `seconds` of a day of `day_seconds` of continuous trading have passed, and `gone` of the day
  /// (from 0 to 1): what is to be out now.
  [[nodiscard]] std::vector<wire::Headline> turn(std::int64_t trading_day, double gone,
                                                 double seconds, double day_seconds,
                                                 std::span<const Subject> subjects);

 private:
  Random random_;
  std::map<std::string, std::string, std::less<>> names_;
  std::deque<std::string_view> lately_;
  std::int64_t day_ = -1;
  double told_to_ = 0;
  world::Economy economy_;
  world::Weather weather_;
  /// Seconds of trading since the last that was drawn: two do not come on top of each other.
  double quiet_ = 0;
};

}  // namespace dse::gateway::sim

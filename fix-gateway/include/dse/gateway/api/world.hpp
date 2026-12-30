#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/common/schedule.hpp"
#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/books.hpp"
#include "dse/gateway/sim/stories.hpp"
#include "dse/wire/firms.hpp"
#include "dse/wire/news.hpp"
#include "dse/wire/ref.hpp"

/// The world around the companies as pages show it (§ News): the headlines, what the simulated
/// traders say and have made, who moved a price, the index and the mood. From what the data
/// service pushes and the gateway's own books: nobody who looks at it costs the exchange a
/// question.
namespace dse::gateway::api {

/// What a simulated trader has made over a while.
struct MadeOver {
  std::string day;
  std::string week;
  std::string month;
  /// Since it first traded, across every time it began anew.
  std::string all;
};

struct TraderInfo {
  std::string id;
  std::string name;
  /// One of the small traders, and not a firm.
  bool small = false;
  TraderKind kind = TraderKind::market_maker;
  /// Today.
  std::uint64_t trades = 0;
  std::uint32_t open_orders = 0;
  /// What it is worth now: its cash and its shares. Left out for those who have a stock of every
  /// company to sell from, which says nothing of them.
  std::optional<std::string> worth;
  MadeOver made;
  /// How many times it lost everything and began anew. Left out for never.
  std::optional<std::uint32_t> times_broke;
  /// How long its messages take to the exchange, usually, in microseconds.
  double distance_us = 0;
  /// When the firm began. Left out for the small traders.
  std::optional<std::string> since;
};

/// The body of `GET /api/v1/traders`: every simulated trader, the firms first.
struct Traders {
  int v = kVersion;
  std::vector<TraderInfo> traders;
};

struct MadePoint {
  std::string time;
  std::string made;
};

/// The body of `GET /api/v1/traders/one?id=`.
struct TraderPage {
  int v = kVersion;
  TraderInfo trader;
  /// What it had made in all when each trading day began, for as long as days are kept, and what
  /// it has now last. Every day of two weeks, and about one a calendar day before.
  std::vector<MadePoint> history;
  /// Its last trades and why it made them, the newest first.
  std::vector<Remark> diary;
  /// What it bought less what it sold of each symbol on the last trading day that is over: never
  /// of the one that goes on.
  std::vector<TraderShares> last_day;
};

/// The body of `GET /api/v1/account/history`: the same of the asker's own account.
struct AccountHistory {
  int v = kVersion;
  std::string worth;
  MadeOver made;
  std::vector<MadePoint> history;
};

struct ExchangeDay {
  /// When it began.
  std::string time;
  std::uint64_t trades = 0;
  /// Those with a person on a side.
  std::uint64_t with_people = 0;
  /// Whole dollars.
  std::int64_t dollars = 0;
  /// The index when it began.
  std::string index;
};

/// What one kind of trader has made, all of it together.
struct KindHistory {
  TraderKind kind = TraderKind::market_maker;
  bool small = false;
  std::uint32_t traders = 0;
  std::vector<MadePoint> history;
};

/// The body of `GET /api/v1/exchange/history`: every trading day that is kept, the oldest first
/// (the last one goes on), and what each kind of trader had made when they began.
struct ExchangeHistory {
  int v = kVersion;
  std::vector<ExchangeDay> days;
  std::vector<KindHistory> kinds;
};

/// A company that says what it earned on a day that is known before.
struct ResultsDate {
  std::string symbol;
  std::string time;
  /// What a share is expected to have earned in the quarter; less than nothing for a loss.
  std::string expected;
  /// Once it is out.
  std::optional<std::string> earned;
};

struct DayTrader {
  std::string id;
  std::string name;
  std::string made;
  std::uint64_t trades = 0;
};
/// How much a day was like one of a real exchange (§ News, "How real a day was"), by one measure.
struct RealismFigure {
  std::string id;
  double value = 0;
  /// What real exchanges have.
  double low = 0;
  double high = 0;
};
/// The invented central bank and the economy it looks at.
struct BankInfo {
  /// In percent, as everything here.
  std::string rate;
  /// Until its last meeting.
  std::string before;
  std::string inflation;
  std::string unemployment;
  /// When it says what it decides next.
  std::optional<std::string> next_time;
};
struct DayMove {
  std::string symbol;
  std::string close;
  std::string change_percent;
};
struct DayLargest {
  std::string trader;
  std::string symbol;
  Side side = Side::buy;
  std::int64_t quantity = 0;
  std::int64_t dollars = 0;
};
/// The report of a trading day that is over.
struct DayReport {
  std::string time;
  std::uint64_t trades = 0;
  std::int64_t dollars = 0;
  std::vector<DayTrader> best;
  std::vector<DayTrader> worst;
  std::vector<DayTrader> small_best;
  std::vector<DayTrader> small_worst;
  std::vector<DayMove> up;
  std::vector<DayMove> down;
  std::optional<DayLargest> largest;
  /// The headline that moved the most.
  std::optional<std::string> headline;
  /// Empty for a day that was not measured.
  std::vector<RealismFigure> realism;
};

/// The body of `GET /api/v1/news`.
struct News {
  int v = kVersion;
  /// The last hundred or so, the newest first.
  std::vector<Headline> headlines;
  /// This trading day and the two after it, the first first.
  std::vector<ResultsDate> calendar;
  /// The last days, the newest first.
  std::vector<DayReport> days;
  std::vector<RecordInfo> records;
  /// Left out until the exchange's hours are known.
  std::optional<BankInfo> bank;
};

struct DividendInfo {
  /// For a share.
  std::string amount;
  /// The first trading day on which who buys does not get it.
  std::string time;
};
struct SplitInfo {
  /// `into` shares for every `from`.
  std::uint32_t into = 0;
  std::uint32_t from = 0;
  std::string time;
};
struct BorrowInfo {
  /// Shares that are left to borrow, and how many are borrowed.
  std::int64_t available = 0;
  std::int64_t borrowed = 0;
  /// What that costs in a year.
  std::string rate_percent;
};
/// The market maker that has to quote in a company, and how it kept to that on this trading day.
struct LeadMaker {
  /// The firm.
  std::string id;
  std::string name;
  /// Of the time: that it had a bid and an offer close enough to each other, and one of them was
  /// the best there was.
  std::string present_percent;
  std::string at_best_percent;
  /// How far apart the two were on average.
  std::string spread_percent;
};
/// What a company does and has done, beside its price.
struct CompanyInfo {
  std::string symbol;
  /// Dollars a share in the last quarter that is known, and what everybody expects of the next.
  std::optional<std::string> earned;
  std::optional<std::string> expected;
  /// Whole dollars, in a quarter.
  std::optional<std::int64_t> sales;
  /// When it says so.
  std::optional<std::string> results_time;
  std::optional<DividendInfo> dividend;
  std::optional<SplitInfo> split;
  std::optional<BorrowInfo> borrow;
  std::optional<LeadMaker> lead;
  /// It cannot pay its lenders: it trades for the last time on the trading day that begins then.
  std::optional<std::string> last_day;
  /// It came to the exchange in the last weeks.
  std::optional<bool> is_new;
};

/// The body of `GET /api/v1/companies`, by symbol. The fund has a lead maker and nothing else.
struct Companies {
  int v = kVersion;
  std::vector<CompanyInfo> companies;
};

struct RaceRunner {
  std::string trader;
  std::string name;
  /// It wanted to take its own order away; the others wanted to trade with it.
  bool pulls = false;
  /// How long after there was something to see its message arrived.
  double microseconds = 0;
  bool won = false;
  std::int64_t quantity = 0;
};
/// Several traders ran for the same offer or bid.
struct RaceInfo {
  std::string symbol;
  std::string time;
  /// What those who wanted to trade did.
  Side side = Side::buy;
  std::string price;
  /// The first to arrive first.
  std::vector<RaceRunner> runners;
};
/// The body of `GET /api/v1/races?symbol=`: the last races, the newest first; of one company when
/// one is asked for.
struct Races {
  int v = kVersion;
  std::vector<RaceInfo> races;
};

/// One minute of the whole exchange.
struct SpeedMinute {
  std::string time;
  /// Of all engines together.
  std::uint64_t messages_per_second = 0;
  /// From an order's leaving a gateway to its answer's being there: the median, and what 99 of 100
  /// were within, of the slowest engine.
  std::optional<std::uint32_t> ack_p50_us;
  std::optional<std::uint32_t> ack_p99_us;
  std::uint32_t races = 0;
};
/// The body of `GET /api/v1/speed`: the last hour, the newest minute last.
struct Speed {
  int v = kVersion;
  std::vector<SpeedMinute> minutes;
};

struct Mover {
  /// Left out for people, all of them together.
  std::optional<std::string> trader;
  std::string name;
  bool small = false;
  /// Whole dollars.
  std::int64_t bought = 0;
  std::int64_t sold = 0;
  std::uint32_t trades = 0;
};

/// The body of `GET /api/v1/movers?symbol=&seconds=`: who bought and sold a symbol over the last
/// seconds, those who changed the most hands' net first.
struct Movers {
  int v = kVersion;
  std::string symbol;
  std::uint32_t seconds = 0;
  std::string change_percent;
  /// Whoever bought more than they sold, and whoever sold more; at most ten of each.
  std::vector<Mover> buyers;
  std::vector<Mover> sellers;
  /// The last headline about it within those seconds and a quarter of an hour before.
  std::optional<Headline> headline;
};

/// The body of `GET /api/v1/stories`, for the owner alone: what can be let out.
struct StoryInfo {
  std::string id;
  HeadlineKind kind = HeadlineKind::company;
  std::string title;
  std::string detail;
  /// It is of one company, which may be named.
  bool of_company = false;
};
struct Stories {
  int v = kVersion;
  std::vector<StoryInfo> stories;
};
/// What `POST /api/v1/headlines` takes, from the owner alone.
struct HeadlineRequest {
  std::string story;
  std::optional<std::string> symbol;
};

/// Single-threaded. Times are Unix nanoseconds.
class World {
 public:
  void told(const wire::FirmFigures& figures);
  void told(const wire::Fortune& fortune);
  void told(const wire::ExchangeDays& days) { days_kept_ = days; }
  void told(const wire::Company& company);
  void told(const wire::RecordSet& record);
  void told(const wire::RaceRun& race);
  void told(const wire::Quoting& quoting);
  void told(const wire::DayReport& day);
  void told(const wire::WholePause& pause) { pause_ = pause; }
  /// True when it is new: one that is told again was sent already.
  bool told(const wire::Headline& headline, const Books& books);
  void told(const wire::Said& said);
  void traded(const wire::FloorSecond& second);
  void listed(const std::vector<wire::Instrument>& instruments, const trading::Schedule& schedule);

  /// The second `second` (since the Unix epoch) is over: what the channel says of it.
  [[nodiscard]] WorldUpdate update(std::int64_t second, const Books& books);
  [[nodiscard]] WorldSnapshot snapshot(const Books& books) const;
  /// Who traded what in it, the largest first: at most ninety of firms and sixty of small traders.
  [[nodiscard]] WorldTrades trades(std::int64_t second) const;
  [[nodiscard]] Headline shown(const wire::Headline& headline) const;

  [[nodiscard]] Traders traders() const;
  [[nodiscard]] std::optional<TraderPage> trader(std::string_view id) const;
  [[nodiscard]] std::optional<AccountHistory> account(std::uint64_t account_id) const;
  [[nodiscard]] ExchangeHistory history() const;
  [[nodiscard]] News news(std::int64_t now, const Books& books) const;
  [[nodiscard]] Movers movers(std::string_view symbol, std::uint32_t seconds,
                              std::int64_t now) const;
  [[nodiscard]] Companies companies(std::int64_t now) const;
  [[nodiscard]] Races races(std::string_view symbol) const;
  [[nodiscard]] Speed speed() const { return {.minutes = {minutes_.begin(), minutes_.end()}}; }
  /// What the exchange does at this moment: kept for each minute.
  void measured(std::int64_t now, std::uint64_t messages_per_second, std::uint32_t ack_p50_us,
                std::uint32_t ack_p99_us);
  [[nodiscard]] static Stories stories();
  /// The story as a headline of the owner's. Nothing for one there is not.
  [[nodiscard]] std::optional<wire::Headline> let_out(const HeadlineRequest& request,
                                                      std::uint64_t seed) const;
  /// Shares there are of a company, 0 when it is not known, and whether it is the fund.
  [[nodiscard]] std::int64_t shares(std::string_view symbol) const;
  [[nodiscard]] bool is_fund(std::string_view symbol) const;

 private:
  static constexpr std::size_t kSeconds = 308;
  static constexpr std::size_t kRemarks = 60;
  static constexpr std::size_t kDiary = 40;
  static constexpr std::size_t kHeadlines = 120;
  static constexpr std::size_t kMostTrades = 90;
  static constexpr std::size_t kMostSmall = 60;
  /// What is known of a simulated trader, by its place: the firms and then the small traders.
  struct Known {
    wire::FirmFigures figures;
    std::deque<Remark> diary;
  };
  struct Cell {
    std::uint64_t account_id = 0;
    std::string symbol;
    std::int64_t bought = 0;
    std::int64_t sold = 0;
    std::uint32_t trades = 0;
  };
  struct Second {
    std::int64_t second = 0;
    std::vector<Cell> cells;
  };
  struct Flow {
    double bought = 0;
    double sold = 0;
    [[nodiscard]] double lean() const {
      return bought + sold > 0 ? (bought - sold) / (bought + sold) : 0;
    }
  };

  [[nodiscard]] static std::optional<std::size_t> place_of(std::string_view bot);
  [[nodiscard]] TraderInfo info(std::size_t place) const;
  /// What the trader of a place is called now, and what its page's address has: a firm that goes
  /// under is followed by another.
  [[nodiscard]] std::string id_at(std::size_t place) const;
  [[nodiscard]] std::string name_at(std::size_t place) const;
  [[nodiscard]] Remark remark_of(const wire::Said& said, std::size_t place) const;
  /// When a trading day's continuous trading begins and ends; nothing for one too far ahead.
  [[nodiscard]] std::optional<std::pair<std::int64_t, std::int64_t>> trading_of(
      std::int64_t trading_day, std::int64_t now) const;
  [[nodiscard]] static MadeOver made_over(const wire::Fortune* fortune, std::int64_t today);
  [[nodiscard]] static std::vector<MadePoint> points(const wire::Fortune& fortune);
  [[nodiscard]] IndexInfo index(const Books& books) const;
  [[nodiscard]] MoodInfo mood() const;
  [[nodiscard]] std::vector<sim::Subject> subjects(const Books* books) const;
  void feel(std::int64_t second, const Books& books);

  std::map<std::size_t, Known> traders_;
  /// The place of each simulated trader's account.
  std::map<std::uint64_t, std::size_t> places_;
  std::map<std::uint64_t, wire::Fortune> fortunes_;
  std::map<std::string, wire::Company, std::less<>> companies_;
  std::vector<wire::Instrument> instruments_;
  std::optional<trading::Schedule> schedule_;
  wire::ExchangeDays days_kept_;
  std::map<std::string, wire::Quoting, std::less<>> quoting_;
  /// The newest first: of every company the last few, and of all together the last.
  std::map<std::string, std::deque<RaceInfo>, std::less<>> races_;
  std::deque<RaceInfo> all_races_;
  std::deque<SpeedMinute> minutes_;
  std::int64_t minute_ = 0;
  std::uint32_t races_now_ = 0;
  std::map<std::uint32_t, wire::RecordSet> records_;
  std::map<std::int64_t, wire::DayReport> reports_;
  wire::WholePause pause_;
  /// The newest last.
  std::deque<wire::Headline> headlines_;
  /// What each company of a headline was worth when it came, by the headline's id.
  std::map<std::uint64_t, std::map<std::string, std::int64_t>> before_;
  std::deque<Remark> remarks_;
  std::vector<Remark> new_remarks_;
  std::array<Second, kSeconds> seconds_;
  /// The last price of each symbol at each second, for how far it has moved.
  std::map<std::string, std::deque<std::pair<std::int64_t, std::int64_t>>, std::less<>> prices_;
  double mood_firms_ = 0;
  double mood_small_ = 0;
  double mood_all_ = 0;
};

[[nodiscard]] std::string write(const Traders& body);
[[nodiscard]] std::string write(const TraderPage& body);
[[nodiscard]] std::string write(const AccountHistory& body);
[[nodiscard]] std::string write(const ExchangeHistory& body);
[[nodiscard]] std::string write(const News& body);
[[nodiscard]] std::string write(const Movers& body);
[[nodiscard]] std::string write(const Companies& body);
[[nodiscard]] std::string write(const Races& body);
[[nodiscard]] std::string write(const Speed& body);
[[nodiscard]] std::string write(const Stories& body);
[[nodiscard]] std::optional<HeadlineRequest> read_headline_request(std::string_view json);

}  // namespace dse::gateway::api

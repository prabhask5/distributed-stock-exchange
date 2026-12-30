#pragma once

#include <glaze/glaze.hpp>

#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

/// The WebSocket messages of the public API (§ Web API), as the structs they
/// are written from and read into. **This file is the contract**: the JSON
/// Schema, the TypeScript types of `web/packages/api` and the tables of
/// `docs/websocket-api.md` are generated from it (`scripts/gen.sh`).
///
/// - A message is a JSON object with `"type"`, which says which of these it
///   is, and `"v": 1`.
/// - A price is a decimal string with at most four decimals (`"101.25"`);
///   a quantity is an integer; a time is RFC 3339 in UTC with microseconds
///   (`"2026-12-02T14:30:00.123456Z"`). The exchange's 64-bit ids (orders,
///   executions, trades) are decimal strings: a JavaScript number does not
///   hold them.
/// - A member that is `std::optional` may be left out, and is left out when
///   it has no value; every other member is always there.
/// - Unknown members are ignored. An unknown `type` is answered with an `error`.
namespace dse::gateway::api {

inline constexpr int kVersion = 1;

enum class Side : std::uint8_t { buy, sell };
enum class OrderType : std::uint8_t { limit, market, stop, stop_limit };
enum class TimeInForce : std::uint8_t {
  day,
  gtc,
  at_the_open,
  ioc,
  fok,
  gtd,
  at_the_close,
};
/// What others see of an order that waits (§ Market rules): a piece of it at a time, nothing, or
/// nothing of one that stands in the middle between the best bid and the best offer.
enum class Display : std::uint8_t { iceberg, hidden, midpoint };
/// Self-trade prevention (§ Market rules); `account` is the account's own setting.
enum class SelfTrade : std::uint8_t {
  account,
  cancel_newest,
  cancel_oldest,
  cancel_both,
  decrement_and_cancel,
};
enum class Phase : std::uint8_t { closed, pre_open, continuous, closing_call, paused, halted };
enum class TradeCondition : std::uint8_t { regular, opening_cross, closing_cross, reopening_cross };
/// What an execution report tells of (FIX `150`).
enum class ExecKind : std::uint8_t {
  accepted,
  trade,
  canceled,
  replaced,
  rejected,
  expired,
  restated,
  cancel_rejected,
  mass_cancel_done,
  trade_break,
};
/// How an order stands (FIX `39`).
enum class OrderState : std::uint8_t {
  open,
  partially_filled,
  filled,
  canceled,
  rejected,
  expired,
};
/// How a simulated firm trades (§ Simulator).
enum class FirmKind : std::uint8_t {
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
/// What a simulated trader is: a kind of firm, or of small trader (§ Simulator).
enum class TraderKind : std::uint8_t {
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
/// Why a simulated trader made a trade.
enum class Why : std::uint8_t {
  quote,
  impulse,
  news,
  /// The price goes its way, or goes the other.
  rise,
  fall,
  cheap,
  dear,
  /// A piece of something larger.
  plan,
  auction,
  pair,
  habit,
  rumour,
  /// It had to.
  forced,
};
enum class HeadlineKind : std::uint8_t {
  company,
  industry,
  economy,
  world,
  /// About the simulated traders themselves.
  trader,
  /// A company says what it earned, on a day that was known.
  results,
  /// Of the exchange itself.
  exchange,
};
/// What there is a record of.
enum class RecordKind : std::uint8_t {
  busiest_second,
  busiest_minute,
  largest_trade,
  best_day,
  worst_day,
  highest_index,
  biggest_rise,
  biggest_fall,
};
/// What a firm did that is worth a line (§ Web API, the floor).
enum class FloorEventKind : std::uint8_t {
  /// It began to trade a symbol it had left alone.
  began,
  /// It bought one symbol and sold another of its sector.
  paired,
  /// It traded in an opening or a closing cross.
  crossed,
  /// It took more in a second than any firm had in five minutes.
  large,
};
/// Why the account's connections were closed.
enum class KickReason : std::uint8_t {
  /// The account was opened on another gateway: another device signed in.
  signed_in_elsewhere,
  /// The account is no more: it was merged into another, or closed.
  account_closed,
  /// The gateway is being replaced; connect again.
  reconnect,
  /// It kept sending beyond its rate.
  rate_limit,
};

// --- client to server ------------------------------------------------------------------

/// Every request carries an `id` the client chooses (at most 64 characters);
/// the `ack` or `error` that answers it carries the same.

/// Channels: `book:SYM` or `book:SYM:DEPTH` (depth 1 to 50, default 10),
/// `trades:SYM`, `stats:SYM`, `candles:SYM:INTERVAL` (seconds: 1, 60, 300 or
/// 3600), `market:NAME`, `account`, `floor`, `floor:*`, `floor:SYM`, `world` or `world:trades`. At
/// most 256 at a time on a connection.
struct Subscribe {
  int v = kVersion;
  std::string id;
  std::vector<std::string> channels;
};

struct Unsubscribe {
  int v = kVersion;
  std::string id;
  std::vector<std::string> channels;
};

/// A new order. `ack` says that it was taken; what becomes of it is told in
/// `exec` messages, which carry `client_id`.
struct OrderNew {
  int v = kVersion;
  std::string id;
  /// The client's own name for the order, unique among its open orders, at
  /// most 32 characters; the request's `id` when left out.
  std::optional<std::string> client_id;
  std::string symbol;
  Side side = Side::buy;
  OrderType order_type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  std::int64_t quantity = 0;
  /// The limit price: for `limit` and `stop_limit`.
  std::optional<std::string> price;
  /// For `stop` and `stop_limit`.
  std::optional<std::string> stop_price;
  /// For `gtd`: when the order expires.
  std::optional<std::string> expire_time;
  std::optional<SelfTrade> self_trade;
  /// All or none (§ Market rules): never filled in part. Left out, it is not.
  std::optional<bool> all_or_none;
  /// Of a limit order: how much of it others see. Left out, all of it.
  std::optional<Display> display;
  /// Of an `iceberg`: the shares that are shown at a time.
  std::optional<std::int64_t> display_quantity;
  /// It may take cash and shares that the account does not have (§ Gateway, "Borrowing"): buy with
  /// borrowed money, or sell short. Left out, it may not.
  std::optional<bool> borrow;
};

/// Cancels the order named by `order_id` (the exchange's) or `client_id`.
struct OrderCancel {
  int v = kVersion;
  std::string id;
  std::optional<std::string> order_id;
  std::optional<std::string> client_id;
};

/// Replaces the order named by `order_id` or `client_id` with one of this
/// quantity and these prices (§ Market rules says when it keeps its place).
struct OrderReplace {
  int v = kVersion;
  std::string id;
  std::optional<std::string> order_id;
  std::optional<std::string> client_id;
  /// The name of the order from now on; the request's `id` when left out.
  std::optional<std::string> new_client_id;
  std::int64_t quantity = 0;
  std::optional<std::string> price;
  std::optional<std::string> stop_price;
};

/// Cancels every open order of the account, or those of one symbol.
struct OrderMassCancel {
  int v = kVersion;
  std::string id;
  std::optional<std::string> symbol;
};

/// Answered with `pong`. A connection that sends nothing for two minutes is closed.
struct Ping {
  int v = kVersion;
  std::string id;
};

using ClientMessage = std::variant<Subscribe, Unsubscribe, OrderNew, OrderCancel, OrderReplace,
                                   OrderMassCancel, Ping>;

// --- server to client ------------------------------------------------------------------

/// The request `id` was taken.
struct Ack {
  int v = kVersion;
  std::string id;
};

/// The request `id` was refused, or (without an `id`) a message could not
/// be read at all. `code` is fixed and meant for programs; `text` is for
/// people. An order the exchange refuses is told with `exec`, not with this.
struct Error {
  int v = kVersion;
  std::optional<std::string> id;
  std::string code;
  std::string text;
};

struct Pong {
  int v = kVersion;
  std::string id;
  /// The gateway the connection is to, by its name in `GET /topology`.
  std::optional<std::string> gateway;
};

/// One price of a book. In an update a quantity of 0 says the price is gone.
struct Level {
  std::string price;
  std::int64_t quantity = 0;
  /// How many orders are at the price.
  std::uint32_t orders = 0;
};

/// The book of a symbol to the depth subscribed to, best price first on each
/// side. Sent when a subscription starts, and again whenever the updates
/// cannot go on from the last (then `seq` does not follow).
struct BookSnapshot {
  int v = kVersion;
  std::string symbol;
  std::uint64_t seq = 0;
  std::vector<Level> bids;
  std::vector<Level> asks;
};

/// The levels that changed since the message with the `seq` one less. A
/// client that sees another `seq` than that has lost updates and subscribes
/// again.
struct BookUpdate {
  int v = kVersion;
  std::string symbol;
  std::uint64_t seq = 0;
  std::vector<Level> bids;
  std::vector<Level> asks;
};

struct Trade {
  int v = kVersion;
  std::string symbol;
  std::string trade_id;
  std::string price;
  std::int64_t quantity = 0;
  std::string time;
  /// The side that took.
  Side aggressor = Side::buy;
  TradeCondition condition = TradeCondition::regular;
};

/// The day's figures of a symbol, sent when one of them changes.
struct Stats {
  int v = kVersion;
  std::string symbol;
  std::optional<std::string> last;
  std::optional<std::string> open;
  std::optional<std::string> high;
  std::optional<std::string> low;
  std::string previous_close;
  std::int64_t volume = 0;
  /// The prices trading is held between (§ Market rules).
  std::string lower_band;
  std::string upper_band;
};

/// A candle of a symbol, sent when a print changes it. `time` is its start.
struct Candle {
  int v = kVersion;
  std::string symbol;
  /// Seconds: 1, 60, 300 or 3600.
  std::uint32_t interval = 0;
  std::string time;
  std::string open;
  std::string high;
  std::string low;
  std::string close;
  std::int64_t volume = 0;
};

/// A market, or one symbol of it, has entered a phase of the trading day.
struct PhaseChange {
  int v = kVersion;
  std::string market;
  /// Left out when it is the whole market's.
  std::optional<std::string> symbol;
  Phase phase = Phase::closed;
  /// When the phase is to end, if it is known.
  std::optional<std::string> until;
};

/// What an auction would do if it ended now (§ Market rules).
struct Imbalance {
  int v = kVersion;
  std::string symbol;
  /// The price it would cross at; left out when nothing would trade.
  std::optional<std::string> price;
  std::int64_t matched = 0;
  std::int64_t imbalance = 0;
  /// The side with more to trade than the other can take.
  std::optional<Side> side;
};

/// The firms' trades of the last five minutes, by the second: a side of the floor. Dollars, whole.
struct FloorSide {
  /// Left out for people, all of them together.
  std::optional<std::string> firm;
  std::vector<std::int64_t> bought;
  std::vector<std::int64_t> sold;
  std::vector<std::uint32_t> trades;
};

/// The last 300 seconds of the floor, sent when a subscription to `floor:SYM` or `floor:*` (every
/// symbol together) starts: the oldest second first, `time` the newest.
struct FloorSnapshot {
  int v = kVersion;
  /// Left out for every symbol together.
  std::optional<std::string> symbol;
  std::string time;
  /// Of a symbol: its last price in each second, the newest last; fewer than 300 while the gateway
  /// has not known it that long.
  std::optional<std::vector<std::string>> prices;
  std::vector<FloorSide> sides;
};

struct FloorTrades {
  std::optional<std::string> firm;
  std::int64_t bought = 0;
  std::int64_t sold = 0;
  std::uint32_t trades = 0;
};

/// The next second, sent about three seconds after it ended, whether or not anything traded.
struct FloorUpdate {
  int v = kVersion;
  std::optional<std::string> symbol;
  std::string time;
  std::optional<std::string> price;
  std::vector<FloorTrades> sides;
};

/// The symbol whose price has moved the most in five minutes.
struct FloorMoving {
  std::string symbol;
  /// In percent, with two decimals.
  std::string change_percent;
  /// The half minute in which it moved the most, when that was by 1 % or more.
  std::optional<std::string> moved_at;
  std::optional<std::string> moved_percent;
};

struct FloorEvent {
  std::string time;
  std::string firm;
  FloorEventKind kind = FloorEventKind::began;
  /// Left out of a cross, which is of many.
  std::optional<std::string> symbol;
  std::optional<Side> side;
  /// `paired`: the symbol it sold.
  std::optional<std::string> sold;
  /// `large`: how much of it, in whole dollars.
  std::optional<std::int64_t> dollars;
  /// `crossed`: in how many symbols.
  std::optional<std::uint32_t> symbols;
};

/// What goes on on the floor, all of it each time: sent when a subscription to `floor` starts, and
/// when it has changed.
struct FloorNews {
  int v = kVersion;
  /// Left out while no price has moved.
  std::optional<FloorMoving> moving;
  /// The last twelve, newest first.
  std::vector<FloorEvent> events;
};

/// An execution report: everything that happens to an order of the account,
/// with the fields FIX has in its `8` (§ Gateway).
struct Exec {
  int v = kVersion;
  ExecKind exec_type = ExecKind::accepted;
  /// The exchange's id of this report.
  std::string exec_id;
  /// The exchange's id of the order; left out when the gateway refused the request itself.
  std::optional<std::string> order_id;
  /// The client's name for the order, when a connection of now gave it one.
  std::optional<std::string> client_id;
  /// For a replacement or its refusal: the name the order had.
  std::optional<std::string> original_client_id;
  std::string symbol;
  Side side = Side::buy;
  OrderType order_type = OrderType::limit;
  TimeInForce time_in_force = TimeInForce::day;
  OrderState status = OrderState::open;
  std::int64_t quantity = 0;
  std::optional<std::string> price;
  std::optional<std::string> stop_price;
  /// Left out for an order that everybody sees all of.
  std::optional<Display> display;
  std::optional<std::int64_t> display_quantity;
  std::int64_t leaves = 0;
  std::int64_t filled = 0;
  /// The average price of what is filled.
  std::optional<std::string> average_price;
  /// For a trade: what traded now.
  std::optional<std::string> last_price;
  std::optional<std::int64_t> last_quantity;
  std::optional<std::string> trade_id;
  /// For a trade: what it costs (§ Market rules, "Fees"), in dollars; less than nothing when the
  /// exchange pays for an order that waited. Left out for one that is free.
  std::optional<std::string> fee;
  /// For a refusal: the reason of § Market rules, as a code and in words.
  std::optional<std::string> reason;
  std::optional<std::string> text;
  /// For `mass_cancel_done`: how many orders were cancelled.
  std::optional<std::uint32_t> affected;
  std::string time;
};

struct Position {
  std::string symbol;
  std::int64_t quantity = 0;
  /// Of that, held back for open sell orders.
  std::int64_t reserved = 0;
  /// What a share of them cost on average: what was paid for the shares still
  /// held, over how many they are. Shares given other than by a trade cost
  /// nothing. Left out for a position of no shares (one with orders only).
  std::optional<std::string> average_cost;
};

/// What an account that borrows owes, and what it must have of its own (§ Gateway, "Borrowing").
struct Margin {
  /// Cash it has borrowed, and what the shares it owes cost now.
  std::string borrowed;
  std::string owed;
  /// What it is worth, and the least it must be worth: below that, positions are closed for it.
  std::string worth;
  std::string needed;
};

/// The account, sent when a subscription to `account` starts and whenever
/// anything in it changes.
struct Account {
  int v = kVersion;
  std::string cash;
  /// Cash that is not held back for open buy orders.
  std::string buying_power;
  std::vector<Position> positions;
  /// What an order that borrows may take on.
  std::optional<std::string> borrowing_power;
  /// Left out while it owes nothing.
  std::optional<Margin> margin;
};

/// A trade of a simulated trader, and why it made it.
struct Remark {
  std::string time;
  std::string trader;
  std::string name;
  bool small = false;
  Why why = Why::impulse;
  /// Left out of the remark of a small trader who has lost everything and begins anew.
  std::optional<std::string> symbol;
  Side side = Side::buy;
  std::int64_t quantity = 0;
  std::string price;
};

struct TraderShares {
  std::string symbol;
  std::int64_t quantity = 0;
};

struct HeadlineAbout {
  std::string symbol;
  /// Whether it is good for the company.
  bool good = false;
  /// How far its price is from where it was when the headline came, in percent. Left out by a
  /// gateway that was not there then.
  std::optional<std::string> moved_percent;
};

struct Headline {
  std::string id;
  std::string time;
  HeadlineKind kind = HeadlineKind::company;
  std::string title;
  std::string detail;
  std::vector<HeadlineAbout> about;
  /// The simulated trader it is about.
  std::optional<std::string> trader;
  /// The owner of the exchange let it out.
  std::optional<bool> by_owner;
};

struct RecordInfo {
  RecordKind record = RecordKind::busiest_second;
  /// Trades, dollars, points or percent, by what it is.
  std::string value;
  /// What it was before; left out for the first.
  std::optional<std::string> before;
  std::string time;
  std::optional<std::string> trader;
  std::optional<std::string> symbol;
};

/// What all companies are worth, 1,000 when they came to the exchange.
struct IndexInfo {
  std::string value;
  std::string change_percent;
};

/// From -100, everybody sells, to 100, everybody buys: what the simulated traders and people do,
/// and how far the prices went.
struct MoodInfo {
  std::int32_t all = 0;
  std::int32_t firms = 0;
  std::int32_t small = 0;
};

/// The whole market is paused because the index fell (§ Market rules).
struct PauseInfo {
  std::uint32_t level = 1;
  std::string time;
  /// Left out when trading does not go on today.
  std::optional<std::string> until;
  std::string fell_percent;
};

/// Sent when a subscription to `world` starts.
struct WorldSnapshot {
  int v = kVersion;
  IndexInfo index;
  MoodInfo mood;
  std::optional<PauseInfo> pause;
  /// Trades in each of the last sixty seconds, the newest last.
  std::vector<std::uint32_t> trades;
  /// The newest first.
  std::vector<Headline> headlines;
  std::vector<Remark> remarks;
};

/// The next second, about three seconds after it.
struct WorldUpdate {
  int v = kVersion;
  std::string time;
  IndexInfo index;
  MoodInfo mood;
  std::optional<PauseInfo> pause;
  std::uint32_t trades = 0;
  /// Whole dollars.
  std::int64_t dollars = 0;
  /// The new ones, the newest first.
  std::vector<Remark> remarks;
};

/// A headline, as it comes out: to those who follow `world`.
struct WorldHeadline {
  int v = kVersion;
  Headline headline;
};

/// What a simulated trader bought less what it sold of a symbol in a second, in whole dollars.
struct TraderMove {
  std::string trader;
  std::string symbol;
  std::int64_t net = 0;
  std::uint32_t trades = 0;
};

/// Who traded what in a second, the largest first: at most ninety moves of the firms and people,
/// and sixty of small traders. `world:trades`.
struct WorldTrades {
  int v = kVersion;
  std::string time;
  std::vector<TraderMove> moves;
};

/// The connection is about to be closed, and why.
struct Kick {
  int v = kVersion;
  KickReason reason = KickReason::reconnect;
};

using ServerMessage =
    std::variant<Ack, Error, Pong, BookSnapshot, BookUpdate, Trade, Stats, Candle, PhaseChange,
                 Imbalance, Exec, Account, Kick, FloorSnapshot, FloorUpdate, FloorNews,
                 WorldSnapshot, WorldUpdate, WorldHeadline, WorldTrades>;

/// The codes of an `error` that is not about an order.
namespace code {
inline constexpr std::string_view kBadMessage = "bad_message";
inline constexpr std::string_view kUnknownType = "unknown_type";
inline constexpr std::string_view kUnsupportedVersion = "unsupported_version";
inline constexpr std::string_view kTooLarge = "too_large";
inline constexpr std::string_view kUnknownChannel = "unknown_channel";
inline constexpr std::string_view kTooManySubscriptions = "too_many_subscriptions";
inline constexpr std::string_view kNotSignedIn = "not_signed_in";
inline constexpr std::string_view kReadOnly = "read_only";
inline constexpr std::string_view kRateLimit = "rate_limit";
inline constexpr std::string_view kTooManyConnections = "too_many_connections";
}  // namespace code

/// The largest message a client may send (§ Security).
inline constexpr std::size_t kMaxMessageBytes = 16'384;

/// Reads a client's message. What cannot be read is the `error` to answer
/// with: `too_large`, `bad_message` (not JSON, a member of the wrong kind, a
/// member that must be there and is not), `unknown_type`, `unsupported_version`.
[[nodiscard]] std::expected<ClientMessage, Error> read(std::string_view json);

/// A message as the JSON that is sent.
[[nodiscard]] std::string write(const ServerMessage& message);
[[nodiscard]] std::string write(const ClientMessage& message);
[[nodiscard]] std::expected<ServerMessage, std::string> read_server(std::string_view json);

/// The JSON Schema of the two unions (`client`, `server`) and of the HTTP
/// endpoints' bodies (`http`, by name), as one document.
[[nodiscard]] std::string schema();

}  // namespace dse::gateway::api

// --- how they are written in JSON -------------------------------------------------------

template <>
struct glz::meta<dse::gateway::api::Side> {
  using enum dse::gateway::api::Side;
  static constexpr auto value = enumerate(buy, sell);
};
template <>
struct glz::meta<dse::gateway::api::OrderType> {
  using enum dse::gateway::api::OrderType;
  static constexpr auto value = enumerate(limit, market, stop, stop_limit);
};
template <>
struct glz::meta<dse::gateway::api::Display> {
  using enum dse::gateway::api::Display;
  static constexpr auto value = enumerate(iceberg, hidden, midpoint);
};
template <>
struct glz::meta<dse::gateway::api::TimeInForce> {
  using enum dse::gateway::api::TimeInForce;
  static constexpr auto value = enumerate(day, gtc, at_the_open, ioc, fok, gtd, at_the_close);
};
template <>
struct glz::meta<dse::gateway::api::SelfTrade> {
  using enum dse::gateway::api::SelfTrade;
  static constexpr auto value =
      enumerate(account, cancel_newest, cancel_oldest, cancel_both, decrement_and_cancel);
};
template <>
struct glz::meta<dse::gateway::api::Phase> {
  using enum dse::gateway::api::Phase;
  static constexpr auto value =
      enumerate(closed, pre_open, continuous, closing_call, paused, halted);
};
template <>
struct glz::meta<dse::gateway::api::TradeCondition> {
  using enum dse::gateway::api::TradeCondition;
  static constexpr auto value = enumerate(regular, opening_cross, closing_cross, reopening_cross);
};
template <>
struct glz::meta<dse::gateway::api::ExecKind> {
  using enum dse::gateway::api::ExecKind;
  static constexpr auto value = enumerate(accepted, trade, canceled, replaced, rejected, expired,
                                          restated, cancel_rejected, mass_cancel_done, trade_break);
};
template <>
struct glz::meta<dse::gateway::api::OrderState> {
  using enum dse::gateway::api::OrderState;
  static constexpr auto value =
      enumerate(open, partially_filled, filled, canceled, rejected, expired);
};
template <>
struct glz::meta<dse::gateway::api::FirmKind> {
  // Named one by one: one of them is `value`.
  using Kind = dse::gateway::api::FirmKind;
  static constexpr auto value =
      enumerate("market_maker", Kind::market_maker, "patient", Kind::patient, "impulsive",
                Kind::impulsive, "momentum", Kind::momentum, "contrarian", Kind::contrarian,
                "auctions", Kind::auctions, "steady", Kind::steady, "pairs", Kind::pairs,
                "high_speed", Kind::high_speed, "news", Kind::news, "index_fund", Kind::index_fund,
                "short_seller", Kind::short_seller, "activist", Kind::activist, "world_events",
                Kind::world_events, "value", Kind::value, "growth", Kind::growth, "big_blocks",
                Kind::big_blocks, "cautious", Kind::cautious, "takeovers", Kind::takeovers,
                "leveraged", Kind::leveraged, "machine", Kind::machine, "giant", Kind::giant);
};
template <>
struct glz::meta<dse::gateway::api::TraderKind> {
  using Named = dse::gateway::api::TraderKind;
  static constexpr auto value = enumerate(
      "market_maker", Named::market_maker, "patient", Named::patient, "impulsive", Named::impulsive,
      "momentum", Named::momentum, "contrarian", Named::contrarian, "auctions", Named::auctions,
      "steady", Named::steady, "pairs", Named::pairs, "high_speed", Named::high_speed, "news",
      Named::news, "index_fund", Named::index_fund, "short_seller", Named::short_seller, "activist",
      Named::activist, "world_events", Named::world_events, "value", Named::value, "growth",
      Named::growth, "big_blocks", Named::big_blocks, "cautious", Named::cautious, "takeovers",
      Named::takeovers, "leveraged", Named::leveraged, "machine", Named::machine, "giant",
      Named::giant, "dip_buyer", Named::dip_buyer, "chaser", Named::chaser, "panicker",
      Named::panicker, "holder", Named::holder, "day_trader", Named::day_trader, "rumour_follower",
      Named::rumour_follower, "superfan", Named::superfan, "chart_reader", Named::chart_reader,
      "penny_hunter", Named::penny_hunter, "copycat", Named::copycat, "gambler", Named::gambler,
      "saver", Named::saver);
};
template <>
struct glz::meta<dse::gateway::api::Why> {
  using Named = dse::gateway::api::Why;
  static constexpr auto value =
      enumerate("quote", Named::quote, "impulse", Named::impulse, "news", Named::news, "rise",
                Named::rise, "fall", Named::fall, "cheap", Named::cheap, "dear", Named::dear,
                "plan", Named::plan, "auction", Named::auction, "pair", Named::pair, "habit",
                Named::habit, "rumour", Named::rumour, "forced", Named::forced);
};
template <>
struct glz::meta<dse::gateway::api::HeadlineKind> {
  using Named = dse::gateway::api::HeadlineKind;
  static constexpr auto value =
      enumerate("company", Named::company, "industry", Named::industry, "economy", Named::economy,
                "world", Named::world, "trader", Named::trader, "results", Named::results,
                "exchange", Named::exchange);
};
template <>
struct glz::meta<dse::gateway::api::RecordKind> {
  using Named = dse::gateway::api::RecordKind;
  static constexpr auto value =
      enumerate("busiest_second", Named::busiest_second, "busiest_minute", Named::busiest_minute,
                "largest_trade", Named::largest_trade, "best_day", Named::best_day, "worst_day",
                Named::worst_day, "highest_index", Named::highest_index, "biggest_rise",
                Named::biggest_rise, "biggest_fall", Named::biggest_fall);
};
template <>
struct glz::meta<dse::gateway::api::FloorEventKind> {
  using enum dse::gateway::api::FloorEventKind;
  static constexpr auto value = enumerate(began, paired, crossed, large);
};
template <>
struct glz::meta<dse::gateway::api::KickReason> {
  using enum dse::gateway::api::KickReason;
  static constexpr auto value =
      enumerate(signed_in_elsewhere, account_closed, reconnect, rate_limit);
};
template <>
struct glz::meta<dse::gateway::api::ClientMessage> {
  static constexpr std::string_view tag = "type";
  static constexpr auto ids =
      std::array{"subscribe",     "unsubscribe",       "order.new", "order.cancel",
                 "order.replace", "order.mass_cancel", "ping"};
};
template <>
struct glz::meta<dse::gateway::api::ServerMessage> {
  static constexpr std::string_view tag = "type";
  static constexpr auto ids =
      std::array{"ack",        "error",          "pong",         "book.snapshot",  "book.update",
                 "trade",      "stats",          "candle",       "phase",          "imbalance",
                 "exec",       "account",        "kick",         "floor.snapshot", "floor.update",
                 "floor.news", "world.snapshot", "world.update", "world.headline", "world.trades"};
};

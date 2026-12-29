#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/books.hpp"
#include "dse/wire/ref.hpp"

/// `GET /api/v1/markets` and `GET /api/v1/instruments` (§ Web API): what the
/// exchange lists, with the phase each is in and the bands trading is held
/// between. The structs are the contract, as in `messages.hpp`.
namespace dse::gateway::api {

struct MarketInfo {
  std::string name;
  /// The phase of the trading day the market is in. A symbol of it may be in
  /// another (`paused`, `halted`): see the instrument.
  Phase phase = Phase::closed;
  /// How many instruments it lists.
  std::uint32_t instruments = 0;
};

/// The body of `GET /api/v1/markets`: the markets, by name.
struct Markets {
  int v = kVersion;
  std::vector<MarketInfo> markets;
};

/// From `from` upward a price is a multiple of `tick`.
struct TickStep {
  std::string from;
  std::string tick;
};

struct InstrumentInfo {
  std::string symbol;
  std::string name;
  std::string market;
  std::string sector;
  /// Orders are in shares; a round lot is this many.
  std::uint32_t round_lot = 0;
  std::vector<TickStep> ticks;
  Phase phase = Phase::closed;
  /// The price the bands are around, and the bands (§ Market rules). Left out until
  /// the exchange has told this gateway of them.
  std::optional<std::string> reference_price;
  std::optional<std::string> lower_band;
  std::optional<std::string> upper_band;
  std::optional<std::string> previous_close;
  /// The day's last trade, when there has been one.
  std::optional<std::string> last;
  /// Shares there are of the company, and whether it is the fund that holds all the others
  /// (§ News, the index).
  std::optional<std::int64_t> shares;
  std::optional<bool> fund;
};

/// The body of `GET /api/v1/instruments`: the instruments, by symbol.
struct Instruments {
  int v = kVersion;
  std::vector<InstrumentInfo> instruments;
};

/// The body of `GET /api/v1/config`: what a terminal needs to know of the
/// exchange before anyone is signed in.
struct SiteConfig {
  int v = kVersion;
  /// Whether people can sign in with GitHub (`GET /api/v1/auth/github`).
  bool github = false;
  /// With one, `POST /api/v1/auth/guest` wants a Turnstile token of this widget.
  std::optional<std::string> turnstile_site_key;
};

/// A program of the exchange that is running, as the gateway that answers hears of it.
struct TopologyNode {
  /// `gateway`, `engine` or `data-service`.
  std::string kind;
  /// Its node name (`DSE_NODE_NAME`).
  std::string name;
  /// `starting`, `ready` or `degraded`.
  std::string health;
  /// Messages a second, lately.
  std::uint64_t messages_per_second = 0;
  /// Of an engine: the markets it owns, by name.
  std::optional<std::vector<std::string>> markets;
  /// Of an engine: how long it took to acknowledge the last orders of the gateway that answers,
  /// in microseconds: the median, and what 99 in 100 were within. Left out while there are none.
  std::optional<std::uint32_t> ack_p50_us;
  std::optional<std::uint32_t> ack_p99_us;
  /// Of a gateway: FIX sessions logged on, and WebSocket connections.
  std::optional<std::uint32_t> fix_sessions;
  std::optional<std::uint32_t> web_connections;
  /// True of the gateway that answers.
  std::optional<bool> self;
  /// Of a data service: whether it is the one that records. The others are live copies of it.
  std::optional<bool> leads;
};

/// The body of `GET /api/v1/topology`: engines, then gateways, then data
/// services, each kind by name.
struct Topology {
  int v = kVersion;
  std::vector<TopologyNode> nodes;
};

/// A price as the API writes it: dollars with two to four decimals.
[[nodiscard]] std::string price_text(std::int64_t price);
[[nodiscard]] Phase phase_of(wire::Phase phase) noexcept;
/// The symbol's own: that of its market, unless it is paused or halted by itself.
[[nodiscard]] Phase phase_of(const Book& book) noexcept;

/// The two bodies, from what the gateway knows now.
[[nodiscard]] Markets markets(std::span<const wire::Market> markets,
                              std::span<const wire::Instrument> instruments, const Books& books);
[[nodiscard]] Instruments instruments(std::span<const wire::Market> markets,
                                      std::span<const wire::Instrument> instruments,
                                      const Books& books);
[[nodiscard]] std::string write(const Markets& body);
[[nodiscard]] std::string write(const Instruments& body);
[[nodiscard]] std::string write(const SiteConfig& body);
[[nodiscard]] std::string write(const Topology& body);

}  // namespace dse::gateway::api

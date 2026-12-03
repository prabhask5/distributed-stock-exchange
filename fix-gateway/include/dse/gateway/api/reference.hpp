#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/books.hpp"
#include "dse/wire/ref.hpp"

/// `GET /api/v1/markets` and `GET /api/v1/instruments` (spec 08): what the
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
  /// The price the bands are around, and the bands (spec 05). Left out until
  /// the exchange has told this gateway of them.
  std::optional<std::string> reference_price;
  std::optional<std::string> lower_band;
  std::optional<std::string> upper_band;
  std::optional<std::string> previous_close;
  /// The day's last trade, when there has been one.
  std::optional<std::string> last;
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

/// A price as the API writes it: dollars with two to four decimals.
[[nodiscard]] std::string price_text(std::int64_t price);
[[nodiscard]] Phase phase_of(wire::Phase phase) noexcept;

/// The two bodies, from what the gateway knows now.
[[nodiscard]] Markets markets(std::span<const wire::Market> markets,
                              std::span<const wire::Instrument> instruments, const Books& books);
[[nodiscard]] Instruments instruments(std::span<const wire::Market> markets,
                                      std::span<const wire::Instrument> instruments,
                                      const Books& books);
[[nodiscard]] std::string write(const Markets& body);
[[nodiscard]] std::string write(const Instruments& body);
[[nodiscard]] std::string write(const SiteConfig& body);

}  // namespace dse::gateway::api

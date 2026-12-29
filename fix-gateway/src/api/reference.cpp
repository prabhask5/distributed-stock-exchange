#include "dse/gateway/api/reference.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <map>

#include "dse/gateway/risk.hpp"

namespace dse::gateway::api {
namespace {

constexpr std::int64_t kTicksPerDollar = 10'000;
constexpr int kPriceDecimals = 4;

[[nodiscard]] const Book* book_of(const Books& books, const wire::Instrument& instrument) {
  return books.find(symbol_key(instrument.symbol().c_str()));
}

}  // namespace

std::string price_text(std::int64_t price) {
  std::array<char, 32> buffer{};
  const std::uint64_t magnitude = price < 0 ? std::uint64_t{0} - static_cast<std::uint64_t>(price)
                                            : static_cast<std::uint64_t>(price);
  std::string text = price < 0 ? "-" : "";
  const auto whole = std::to_chars(buffer.data(), buffer.data() + buffer.size(),
                                   magnitude / static_cast<std::uint64_t>(kTicksPerDollar));
  text.append(buffer.data(), whole.ptr);
  text += '.';
  std::string decimals(kPriceDecimals, '0');
  std::uint64_t fraction = magnitude % static_cast<std::uint64_t>(kTicksPerDollar);
  for (std::size_t i = decimals.size(); i-- > 0;) {
    decimals[i] = static_cast<char>('0' + (fraction % 10));
    fraction /= 10;
  }
  // Cents always; the third and fourth decimal when they say something.
  while (decimals.size() > 2 && decimals.back() == '0') {
    decimals.pop_back();
  }
  return text + decimals;
}

Phase phase_of(wire::Phase phase) noexcept {
  switch (phase) {
    case wire::Phase::CLOSED:
      return Phase::closed;
    case wire::Phase::PRE_OPEN:
      return Phase::pre_open;
    case wire::Phase::CONTINUOUS:
      return Phase::continuous;
    case wire::Phase::CLOSING_CALL:
      return Phase::closing_call;
    case wire::Phase::PAUSED:
      return Phase::paused;
    case wire::Phase::HALTED:
      return Phase::halted;
  }
  return Phase::closed;
}

Phase phase_of(const Book& book) noexcept {
  switch (book.halt) {
    case wire::HaltReason::NOT_HALTED:
      return phase_of(book.phase);
    case wire::HaltReason::LIMIT_STATE_PAUSE:
      return Phase::paused;
    case wire::HaltReason::ADMINISTRATIVE:
      return Phase::halted;
  }
  return Phase::halted;
}

Markets markets(std::span<const wire::Market> markets,
                std::span<const wire::Instrument> instruments, const Books& books) {
  Markets body;
  for (const wire::Market& market : markets) {
    MarketInfo info{.name = market.name().c_str(), .phase = Phase::closed, .instruments = 0};
    // The market's phase is that of its symbols that are not held back by themselves.
    bool told = false;
    for (const wire::Instrument& instrument : instruments) {
      if (instrument.market_id() != market.market_id()) {
        continue;
      }
      ++info.instruments;
      const Book* const book = book_of(books, instrument);
      if (book == nullptr || told) {
        continue;
      }
      if (book->phase != wire::Phase::PAUSED && book->phase != wire::Phase::HALTED) {
        info.phase = phase_of(book->phase);
        told = true;
      }
    }
    body.markets.push_back(std::move(info));
  }
  std::ranges::sort(body.markets, {}, &MarketInfo::name);
  return body;
}

Instruments instruments(std::span<const wire::Market> markets,
                        std::span<const wire::Instrument> instruments, const Books& books) {
  std::map<std::uint16_t, std::string> names;
  for (const wire::Market& market : markets) {
    names.emplace(market.market_id(), market.name().c_str());
  }
  Instruments body;
  for (const wire::Instrument& instrument : instruments) {
    InstrumentInfo info{.symbol = instrument.symbol().c_str(),
                        .name = instrument.display_name().c_str(),
                        .market = names[instrument.market_id()],
                        .sector = instrument.sector().c_str(),
                        .round_lot = instrument.round_lot(),
                        .ticks = {},
                        .phase = Phase::closed,
                        .reference_price = std::nullopt,
                        .lower_band = std::nullopt,
                        .upper_band = std::nullopt,
                        .previous_close = std::nullopt,
                        .last = std::nullopt,
                        .shares = std::nullopt,
                        .fund = std::nullopt};
    for (const wire::TickRule& rule : instrument.tick_table()) {
      info.ticks.push_back(
          {.from = price_text(rule.from_price()), .tick = price_text(rule.tick())});
    }
    if (const Book* const book = book_of(books, instrument); book != nullptr) {
      info.phase = phase_of(*book);
      const wire::Statistics& statistics = book->statistics;
      // A band of 0 is one that has not been told: no instrument trades at nothing.
      if (statistics.upper_band() > 0) {
        info.reference_price = price_text(statistics.reference_price());
        info.lower_band = price_text(statistics.lower_band());
        info.upper_band = price_text(statistics.upper_band());
        info.previous_close = price_text(statistics.previous_close());
      }
      if (statistics.last() > 0) {
        info.last = price_text(statistics.last());
      }
    }
    body.instruments.push_back(std::move(info));
  }
  std::ranges::sort(body.instruments, {}, &InstrumentInfo::symbol);
  return body;
}

std::string write(const Markets& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const SiteConfig& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Topology& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Instruments& body) { return glz::write_json(body).value_or(std::string{}); }

}  // namespace dse::gateway::api

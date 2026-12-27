#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "dse/engine/outputs.hpp"
#include "dse/engine/types.hpp"

/// A market's books as its market-data stream describes them (§ Messaging,
/// snapshots): what a consumer that has applied every update holds. The
/// publisher keeps one per market and makes the book snapshots from it, so
/// that a snapshot is exactly the stream up to a known `stream_seq` and the
/// matching thread has no part in it.
namespace dse::engine {

/// One price level of a book.
struct ViewLevel {
  Price price = 0;
  Quantity quantity = 0;
  std::uint32_t order_count = 0;

  friend bool operator==(const ViewLevel&, const ViewLevel&) = default;
};

/// One symbol.
struct BookView {
  Symbol symbol;
  Statistics statistics;
  HaltReason halt = HaltReason::not_halted;
  /// When a pause is due to end; 0 when nothing says.
  std::int64_t reopen = 0;
  /// Each side from its best price: bids from the highest, offers from the lowest.
  std::vector<ViewLevel> bids;
  std::vector<ViewLevel> asks;

  friend bool operator==(const BookView&, const BookView&) = default;
};

class MarketView {
 public:
  /// The books start empty, with nothing known of their statistics: `seed` says what is.
  MarketView(std::uint16_t market_id, std::span<const Symbol> symbols);

  /// Makes the view what `market` (a `Market`) is now. For a market that has
  /// just been made or recovered, before its outputs are applied.
  template <class Market>
  void seed(const Market& market) {
    phase_ = market.phase();
    phase_end_ = market.phase_end();
    for (std::size_t i = 0; i < market.symbols(); ++i) {
      BookView* book = nullptr;
      const auto image = market.image(
          i,
          [&](Symbol symbol) {
            book = find(symbol);
            if (book != nullptr) {
              book->bids.clear();
              book->asks.clear();
            }
          },
          [&](Side side, Price price, Quantity quantity, std::uint32_t order_count) {
            if (book != nullptr) {
              (side == Side::buy ? book->bids : book->asks)
                  .push_back({price, quantity, order_count});
            }
          });
      if (book != nullptr) {
        book->statistics = image.statistics;
        book->halt = image.halt;
        book->reopen = image.reopen;
      }
    }
  }

  /// Applies one output of the market. Execution reports, trades and
  /// indicatives change nothing here; an output about a symbol the view does
  /// not have is passed over. Allocates only when a side of a book has more
  /// levels than it ever had.
  void apply(const OutputRecord& output);

  [[nodiscard]] std::uint16_t market_id() const noexcept { return market_id_; }
  [[nodiscard]] Phase phase() const noexcept { return phase_; }
  /// When the market's phase is due to end.
  [[nodiscard]] std::int64_t phase_end() const noexcept { return phase_end_; }
  /// The session time of the last output applied.
  [[nodiscard]] std::int64_t timestamp() const noexcept { return timestamp_; }
  [[nodiscard]] std::span<const BookView> books() const noexcept { return books_; }
  [[nodiscard]] BookView* find(Symbol symbol) noexcept;

 private:
  std::uint16_t market_id_;
  Phase phase_ = Phase::closed;
  std::int64_t phase_end_ = 0;
  std::int64_t timestamp_ = 0;
  std::vector<BookView> books_;
};

}  // namespace dse::engine

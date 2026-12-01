#include "dse/engine/view.hpp"

#include <algorithm>

namespace dse::engine {

namespace {

// Room a side of a book has from the start, so that the usual book never allocates.
constexpr std::size_t kLevelsReserved = 1024;

void set_level(std::vector<ViewLevel>& side, bool best_is_highest, const LevelUpdate& update) {
  const auto place = std::ranges::lower_bound(
      side, update.price,
      [best_is_highest](Price a, Price b) { return best_is_highest ? a > b : a < b; },
      &ViewLevel::price);
  const bool there = place != side.end() && place->price == update.price;
  if (update.quantity == 0) {
    if (there) {
      side.erase(place);
    }
  } else if (there) {
    place->quantity = update.quantity;
    place->order_count = update.order_count;
  } else {
    side.insert(place, {update.price, update.quantity, update.order_count});
  }
}

}  // namespace

MarketView::MarketView(std::uint16_t market_id, std::span<const Symbol> symbols)
    : market_id_(market_id) {
  books_.reserve(symbols.size());
  for (const Symbol symbol : symbols) {
    BookView& book = books_.emplace_back();
    book.symbol = symbol;
    book.statistics.symbol = symbol;
    book.bids.reserve(kLevelsReserved);
    book.asks.reserve(kLevelsReserved);
  }
}

BookView* MarketView::find(Symbol symbol) noexcept {
  for (BookView& book : books_) {
    if (book.symbol == symbol) {
      return &book;
    }
  }
  return nullptr;
}

void MarketView::apply(const OutputRecord& output) {
  timestamp_ = output.timestamp;
  if (const LevelUpdate* const level = std::get_if<LevelUpdate>(&output.body)) {
    if (BookView* const book = find(level->symbol)) {
      const bool bid = level->side == Side::buy;
      set_level(bid ? book->bids : book->asks, bid, *level);
    }
  } else if (const Statistics* const statistics = std::get_if<Statistics>(&output.body)) {
    if (BookView* const book = find(statistics->symbol)) {
      book->statistics = *statistics;
    }
  } else if (const HaltUpdate* const halt = std::get_if<HaltUpdate>(&output.body)) {
    if (BookView* const book = find(halt->symbol)) {
      book->halt = halt->reason;
      book->reopen = halt->scheduled_reopen;
    }
  } else if (const PhaseUpdate* const phase = std::get_if<PhaseUpdate>(&output.body)) {
    phase_ = phase->phase;
    phase_end_ = phase->scheduled_end;
  }
}

}  // namespace dse::engine

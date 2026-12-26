#include "dse/gateway/books.hpp"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dse::gateway {
namespace {

/// Updates kept for a book that waits for its snapshot. With more, the
/// oldest are of no use: a later snapshot is waited for instead.
constexpr std::size_t kWaitingLimit = 4096;

/// Sets one price of one side to what `change` says; no shares there is no level.
void set_level(std::vector<BookLevel>& side, bool bids, const wire::LevelChange& change) {
  const auto before = [bids](std::int64_t one, std::int64_t other) {
    return bids ? one > other : one < other;
  };
  const auto at = std::ranges::lower_bound(side, change.price(), before, &BookLevel::price);
  const bool there = at != side.end() && at->price == change.price();
  if (change.quantity() <= 0) {
    if (there) {
      side.erase(at);
    }
    return;
  }
  const BookLevel level{
      .price = change.price(), .quantity = change.quantity(), .orders = change.order_count()};
  if (there) {
    *at = level;
  } else {
    side.insert(at, level);
  }
}

}  // namespace

struct Books::State {
  struct Entry {
    Book book;
    /// Updates at or before this one are in the book already (its snapshot had them).
    std::uint64_t since = 0;
    /// A snapshot must reach this update to make the book whole.
    std::uint64_t needs = 0;
    std::vector<wire::MarketDataUpdate> waiting;
    /// The snapshot being put together from its chunks.
    std::uint64_t snapshot_id = 0;
    std::uint32_t next_chunk = 0;
    Book incoming;
    std::uint64_t incoming_seq = 0;
  };

  struct Market {
    /// The last update of the stream that was applied.
    std::uint64_t applied = 0;
    wire::Phase phase = wire::Phase::CLOSED;
    /// The update that said so; 0 when only a snapshot has.
    std::uint64_t phase_seq = 0;
    std::vector<Entry*> books;
  };

  Entry& entry(const wire::Symbol& symbol, std::uint16_t market_id) {
    const SymbolKey key = symbol_key(symbol.c_str());
    auto found = entries.find(key);
    if (found == entries.end()) {
      found = entries.emplace(key, std::make_unique<Entry>()).first;
      Entry& made = *found->second;
      made.book.symbol = symbol;
      made.book.market_id = market_id;
      Market& market = markets[market_id];
      made.book.phase = market.phase;
      // A book first heard of in the stream needs a snapshot that has what came before.
      made.needs = market.applied;
      market.books.push_back(&made);
    }
    return *found->second;
  }

  /// Applies `update` to a book; it is in the stream's order.
  static void apply(Book& book, const wire::MarketDataUpdate& update) {
    switch (update.body()._d()) {
      case wire::MarketDataKind::LEVEL: {
        const wire::LevelChange& level = update.body().level();
        const bool bids = level.side() == wire::Side::BUY;
        set_level(bids ? book.bids : book.asks, bids, level);
        break;
      }
      case wire::MarketDataKind::STATISTICS:
        book.statistics = update.body().statistics();
        book.upper_band = book.statistics.upper_band();
        break;
      case wire::MarketDataKind::INDICATIVE:
        book.indicative = update.body().indicative();
        break;
      case wire::MarketDataKind::HALT:
        book.halt = update.body().halt().reason();
        book.reopens_at = update.body().halt().scheduled_reopen();
        break;
      case wire::MarketDataKind::TRADE_PRINT:
      case wire::MarketDataKind::PHASE:
        break;
    }
  }

  /// A snapshot is complete: `entry.incoming` is the book as of `entry.incoming_seq`.
  void complete(Entry& entry) {
    Market& market = markets[entry.book.market_id];
    Book& book = entry.book;
    Book& incoming = entry.incoming;
    if (book.whole) {
      // A snapshot of the very update the stream is at must be the book; one
      // of an earlier or a later update says nothing about it.
      if (entry.incoming_seq == market.applied &&
          (incoming.bids != book.bids || incoming.asks != book.asks ||
           incoming.statistics != book.statistics || incoming.halt != book.halt)) {
        ++disagreements;
        install(entry);
        if (events != nullptr) {
          events->replaced(book);
        }
      }
      return;
    }
    if (entry.incoming_seq < entry.needs) {
      return;  // from before what was missed
    }
    install(entry);
    if (entry.since < market.phase_seq) {
      book.phase = market.phase;  // it has changed since the snapshot
    } else {
      market.phase = book.phase;
    }
    for (const wire::MarketDataUpdate& update : entry.waiting) {
      if (update.stream_seq() > entry.since) {
        apply(book, update);
      }
    }
    entry.waiting.clear();
    entry.waiting.shrink_to_fit();
    book.whole = true;
    if (events != nullptr) {
      events->replaced(book);
    }
  }

  static void install(Entry& entry) {
    Book& book = entry.book;
    const std::int64_t reopens_at = book.reopens_at;
    const wire::AuctionIndicative indicative = book.indicative;
    const bool whole = book.whole;
    book = std::move(entry.incoming);
    entry.incoming = {};
    // What a snapshot does not carry stays as the stream last said.
    book.reopens_at = book.halt == wire::HaltReason::NOT_HALTED ? 0 : reopens_at;
    book.indicative = indicative;
    book.upper_band = book.statistics.upper_band();
    book.whole = whole;
    entry.since = entry.incoming_seq;
  }

  BookEvents* events = nullptr;
  std::unordered_map<SymbolKey, std::unique_ptr<Entry>> entries;
  std::unordered_map<std::uint16_t, Market> markets;
  std::uint64_t disagreements = 0;
};

Books::Books(BookEvents* events) : state_(std::make_unique<State>()) { state_->events = events; }
Books::~Books() = default;

void Books::listen(BookEvents* events) noexcept { state_->events = events; }

void Books::resume(std::uint16_t market_id, std::uint64_t at) {
  State::Market& market = state_->markets[market_id];
  market.applied = at == 0 ? 0 : at - 1;
  // The snapshots that make the books whole again say the phase, and are of later than this.
  market.phase_seq = 0;
  for (State::Entry* const entry : market.books) {
    entry->book.whole = false;
    entry->needs = market.applied;
    entry->waiting.clear();
  }
}

void Books::update(const wire::MarketDataUpdate& update) {
  State& state = *state_;
  State::Market& market = state.markets[update.market_id()];
  market.applied = update.stream_seq();
  if (update.body()._d() == wire::MarketDataKind::PHASE) {
    // The phase is the market's: every book of it is in it.
    market.phase = update.body().phase().phase();
    market.phase_seq = update.stream_seq();
    for (State::Entry* const entry : market.books) {
      entry->book.phase = market.phase;
      if (entry->book.whole && state.events != nullptr) {
        state.events->updated(entry->book, update);
      }
    }
    return;
  }
  State::Entry& entry = state.entry(update.symbol(), update.market_id());
  if (update.body()._d() == wire::MarketDataKind::STATISTICS) {
    // The band an order is set aside at is wanted before the book is whole.
    entry.book.upper_band = update.body().statistics().upper_band();
  }
  if (!entry.book.whole) {
    if (entry.waiting.size() >= kWaitingLimit) {
      entry.waiting.clear();
      entry.needs = update.stream_seq() - 1;
    }
    entry.waiting.push_back(update);
    return;
  }
  if (update.stream_seq() <= entry.since) {
    return;
  }
  State::apply(entry.book, update);
  if (state.events != nullptr) {
    state.events->updated(entry.book, update);
  }
}

void Books::snapshot(const wire::BookSnapshot& chunk) {
  State& state = *state_;
  State::Entry& entry = state.entry(chunk.symbol(), chunk.market_id());
  if (chunk.chunk() == 0) {
    entry.snapshot_id = chunk.snapshot_id();
    entry.next_chunk = 0;
    entry.incoming = {};
    entry.incoming.symbol = chunk.symbol();
    entry.incoming.market_id = chunk.market_id();
    entry.incoming.statistics = chunk.statistics();
    entry.incoming.phase = chunk.phase();
    entry.incoming.halt = chunk.halt_reason();
    entry.incoming_seq = chunk.md_stream_seq();
  } else if (chunk.snapshot_id() != entry.snapshot_id || chunk.chunk() != entry.next_chunk) {
    // A chunk was lost (snapshots are sent without repair): the next snapshot will do.
    entry.snapshot_id = 0;
    return;
  }
  for (const wire::LevelChange& level : chunk.levels()) {
    // Each side comes from its best price: it only needs appending.
    std::vector<BookLevel>& side =
        level.side() == wire::Side::BUY ? entry.incoming.bids : entry.incoming.asks;
    side.push_back(
        {.price = level.price(), .quantity = level.quantity(), .orders = level.order_count()});
  }
  entry.next_chunk = chunk.chunk() + 1;
  if (entry.next_chunk >= chunk.chunk_count()) {
    entry.snapshot_id = 0;
    state.complete(entry);
  }
}

const Book* Books::find(SymbolKey symbol) const {
  const auto found = state_->entries.find(symbol);
  return found == state_->entries.end() ? nullptr : &found->second->book;
}

std::size_t Books::size() const noexcept { return state_->entries.size(); }

std::size_t Books::whole() const noexcept {
  return static_cast<std::size_t>(std::ranges::count_if(
      state_->entries, [](const auto& entry) { return entry.second->book.whole; }));
}

std::uint64_t Books::disagreements() const noexcept { return state_->disagreements; }

}  // namespace dse::gateway

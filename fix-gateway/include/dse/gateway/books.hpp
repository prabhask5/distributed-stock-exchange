#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "dse/gateway/risk.hpp"
#include "dse/wire/md.hpp"
#include "dse/wire/snapshot.hpp"

/// Every symbol's book as the gateway knows it (§ Gateway, market-data
/// fan-out): made from an engine's snapshot and kept up with its market-data
/// stream, for the clients that subscribe and for the band an order without
/// a limit price is set aside at.
namespace dse::gateway {

/// One price of a book.
struct BookLevel {
  std::int64_t price = 0;
  std::int64_t quantity = 0;
  std::uint32_t orders = 0;

  friend constexpr bool operator==(const BookLevel&, const BookLevel&) = default;
};

struct Book {
  wire::Symbol symbol;
  std::uint16_t market_id = 0;
  /// Each side from its best price: bids from the highest, offers from the lowest.
  std::vector<BookLevel> bids;
  std::vector<BookLevel> asks;
  wire::Statistics statistics;
  wire::Phase phase = wire::Phase::CLOSED;
  wire::HaltReason halt = wire::HaltReason::NOT_HALTED;
  /// When a pause is due to end; 0 when nothing says.
  std::int64_t reopens_at = 0;
  /// The cross the symbol is in a call for, as last told.
  wire::AuctionIndicative indicative;
  /// The upper band as last told, whether or not the book is whole.
  std::int64_t upper_band = 0;
  /// It is the engine's book: made from a snapshot, with every update since.
  /// One that is not waits for a snapshot and is not to be shown.
  bool whole = false;
};

/// Who is told what happens to the books. Called from within `Books`' calls.
class BookEvents {
 public:
  BookEvents() = default;
  BookEvents(const BookEvents&) = delete;
  BookEvents& operator=(const BookEvents&) = delete;
  BookEvents(BookEvents&&) = delete;
  BookEvents& operator=(BookEvents&&) = delete;
  virtual ~BookEvents() = default;

  /// `update` has been applied to `book`, which is whole. A trade changes
  /// nothing in the book and is told all the same.
  virtual void updated(const Book& book, const wire::MarketDataUpdate& update) = 0;
  /// `book` is whole anew, from a snapshot: for the first time, or after
  /// updates were lost. What was told of it before no longer leads to it.
  virtual void replaced(const Book& book) = 0;
};

/// The books of every market the gateway reads. Single-threaded.
///
/// A market's updates are given in the order of its stream, each once (a
/// `dds::Follower` sees to that); snapshot chunks as they come, in any
/// relation to the stream. A book becomes whole with the first complete
/// snapshot that is not older than where the stream was joined, and stays
/// so until the stream loses updates (`resume`).
class Books {
 public:
  explicit Books(BookEvents* events = nullptr);
  Books(const Books&) = delete;
  Books& operator=(const Books&) = delete;
  Books(Books&&) = delete;
  Books& operator=(Books&&) = delete;
  ~Books();

  /// Who is told from now on; null for no one.
  void listen(BookEvents* events) noexcept;

  /// The market's stream is followed from update `at` on, after updates
  /// that were not seen: at the start, or when the engine no longer had
  /// what was missed. Its books are not whole until a snapshot that
  /// includes everything before `at` has come.
  void resume(std::uint16_t market_id, std::uint64_t at);

  /// The next update of its market's stream.
  void update(const wire::MarketDataUpdate& update);
  /// One chunk of a snapshot.
  void snapshot(const wire::BookSnapshot& chunk);

  /// The symbol's book, whole or not; null if nothing was ever told of it.
  [[nodiscard]] const Book* find(SymbolKey symbol) const;
  [[nodiscard]] std::size_t size() const noexcept;
  /// Books that are whole.
  [[nodiscard]] std::size_t whole() const noexcept;
  /// Snapshots that said something else than the book made from the stream
  /// up to the same update. There should be none: the engine makes its
  /// snapshots from the same stream.
  [[nodiscard]] std::uint64_t disagreements() const noexcept;

 private:
  struct State;
  std::unique_ptr<State> state_;
};

}  // namespace dse::gateway

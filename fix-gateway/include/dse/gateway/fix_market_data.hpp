#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "dse/gateway/books.hpp"
#include "dse/wire/md.hpp"

namespace FIX {
class Message;
}  // namespace FIX

/// Market data and the security list over FIX 4.4 (§ Gateway): what a client
/// asks for, and the gateway's books as FIX shows them.
///
/// A subscription is shown each book down to its depth. What it has been
/// sent of a book is kept (`Sent`), and an update is the difference between
/// that and the book as it is now: however many changes the book went
/// through in between, the client is told once how to get from what it has
/// to what is. That is the conflation of § Gateway; trades are told one by
/// one all the same.
namespace dse::gateway::fix {

/// The deepest a book is shown, a side; a request for the whole book (`264=0`) gets this much.
inline constexpr int kMaxDepth = 50;
/// The symbols one request may name.
inline constexpr std::size_t kMaxSymbols = 64;

/// The entry types of `269`, as bits.
enum Entry : std::uint16_t {
  bid = 1U << 0,
  offer = 1U << 1,
  trade = 1U << 2,
  opening = 1U << 3,
  closing = 1U << 4,
  high = 1U << 5,
  low = 1U << 6,
  vwap = 1U << 7,
  volume = 1U << 8,
  imbalance = 1U << 9,
};

/// A market data request (`V`) as read.
struct MarketDataRequest {
  std::string request_id;
  /// `263`: `0` a snapshot, `1` a snapshot and updates, `2` no more of an earlier request.
  char kind = '0';
  /// Levels a side, 1 to `kMaxDepth`.
  int depth = kMaxDepth;
  /// Updates as the difference (`X`); otherwise each is the book again (`W`).
  bool incremental = true;
  std::uint16_t entries = 0;
  std::vector<std::string> symbols;
  /// `281` of the reject it is to be answered with; 0 when it is good.
  char reject = 0;
  std::string_view reject_text;
};

[[nodiscard]] MarketDataRequest market_data_request(const FIX::Message& message);

/// What a subscription has been sent of one book.
struct Sent {
  std::vector<BookLevel> bids;
  std::vector<BookLevel> asks;
  /// The price and the size last sent of each statistic; nothing sent is 0 and 0.
  struct Figure {
    std::int64_t price = 0;
    std::int64_t size = 0;
    friend constexpr bool operator==(const Figure&, const Figure&) = default;
  };
  std::array<Figure, 8> figures{};
};

/// What a subscription wants of a book.
struct View {
  std::string_view request_id;
  int depth = kMaxDepth;
  std::uint16_t entries = 0;
};

/// Makes `out` the whole of `book` as `view` wants it (`W`), and `sent` what it says.
void full_refresh(const Book& book, const View& view, Sent& sent, FIX::Message& out);

/// Makes `out` what changed between `sent` and `book`, and `trades` (`X`);
/// `sent` becomes what the client now has. False, and no message, when
/// nothing did.
[[nodiscard]] bool incremental_refresh(const Book& book, const View& view,
                                       std::span<const wire::TradePrint> trades, Sent& sent,
                                       FIX::Message& out);

/// A market data request reject (`Y`). `reason` is `281`; 0 for none.
void market_data_reject(std::string_view request_id, char reason, std::string_view text,
                        FIX::Message& out);

/// A security list request (`x`) as read.
struct SecurityListRequest {
  std::string request_id;
  /// Empty: every security.
  std::string symbol;
};

[[nodiscard]] SecurityListRequest security_list_request(const FIX::Message& message);

/// One security of the list.
struct Security {
  std::string symbol;
  std::string name;
  std::uint32_t round_lot = 0;
};

/// A fragment of a security list (`y`): `securities` of `total`, the last or not.
void security_list(std::string_view request_id, std::uint64_t response_id,
                   std::span<const Security> securities, std::size_t total, bool last,
                   FIX::Message& out);

}  // namespace dse::gateway::fix

#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "dse/gateway/api/messages.hpp"
#include "dse/gateway/books.hpp"
#include "dse/wire/firms.hpp"
#include "dse/wire/ref.hpp"

/// `GET /api/v1/firms` and `GET /api/v1/firms/results` (§ Web API): the simulated firms' day, and
/// how people stand against them. Both are answered from what the data service last pushed to this
/// gateway, so that a page of them costs the exchange nothing.
namespace dse::gateway::api {

/// What a firm bought less what it sold of a symbol.
struct FirmShares {
  std::string symbol;
  std::int64_t quantity = 0;
};

/// An order of a firm, by what of it traded.
struct FirmTrade {
  std::string symbol;
  Side side = Side::buy;
  std::int64_t quantity = 0;
  /// What a share of it traded at on average.
  std::string price;
};

struct FirmInfo {
  std::string id;
  std::string name;
  FirmKind kind = FirmKind::market_maker;
  std::uint64_t trades = 0;
  std::int64_t shares = 0;
  /// What it made today at the last prices.
  std::string made;
  std::uint32_t open_orders = 0;
  /// Its trades in each of the last thirty minutes, the newest last.
  std::vector<std::uint32_t> minutes;
  /// Of the last trading day that is over, never of the one that goes on: the most bought first,
  /// the most sold last.
  std::vector<FirmShares> last_day;
  std::vector<FirmTrade> last_day_largest;
  /// When it began.
  std::optional<std::string> since;
};

/// A firm that lost nearly everything and was wound up.
struct ClosedFirmInfo {
  std::string id;
  std::string name;
  FirmKind kind = FirmKind::market_maker;
  std::string began;
  std::string ended;
  /// What it made in all, and what it had to begin with.
  std::string made;
  std::string capital;
  /// Who came after it.
  std::string followed_by;
};

/// The body of `GET /api/v1/firms`.
struct Firms {
  int v = kVersion;
  /// The exchange's trades today, and those with a person on a side.
  std::uint64_t trades = 0;
  std::uint64_t with_people = 0;
  /// The usual distance between the best bid and the best offer, in percent of the price: that of
  /// the symbol in the middle. Left out while no book has both sides.
  std::optional<std::string> spread_percent;
  /// None where nobody is simulated.
  std::vector<FirmInfo> firms;
  /// The last that went under, the newest first.
  std::vector<ClosedFirmInfo> closed;
};

struct FirmResult {
  std::string firm;
  std::uint32_t trades = 0;
  std::string made;
};

struct RankedPerson {
  std::uint32_t rank = 0;
  std::string name;
  /// `guest` or `github`.
  std::string kind;
  /// How many firms it has made money from.
  std::uint32_t ahead = 0;
  std::string made;
};

struct OwnResults {
  /// Left out for who has not traded with a firm today.
  std::optional<RankedPerson> standing;
  std::vector<FirmResult> firms;
};

struct FirmStanding {
  std::string firm;
  /// Of the people who traded with it today, those who are ahead of it, in percent. Left out while
  /// nobody has.
  std::optional<std::uint32_t> people_ahead_percent;
};

/// The body of `GET /api/v1/firms/results`.
struct FirmResults {
  int v = kVersion;
  /// The first ten: by how many firms they are ahead of, then by what they made.
  std::vector<RankedPerson> best;
  /// The asker's own, when it is signed in.
  std::optional<OwnResults> own;
  std::vector<FirmStanding> firms;
  /// People ahead of every firm.
  std::uint32_t ahead_of_all = 0;
  /// People who traded with a firm today.
  std::uint32_t people = 0;
};

/// What the data service last pushed. Single-threaded.
class FirmBook {
 public:
  void told(const wire::FirmFigures& figures);
  void told(const wire::ResultChunk& chunk);
  void told(const wire::ClosedFirms& all) { closed_ = all; }

  /// Whether there is something to say at `now` (Unix nanoseconds): a gateway that has just started
  /// waits to be told of the firms before it says that there are none.
  [[nodiscard]] bool settled(std::int64_t now) const noexcept;

  [[nodiscard]] Firms firms(const std::vector<wire::Instrument>& instruments,
                            const Books& books) const;
  /// For `account_id`, 0 for nobody.
  [[nodiscard]] FirmResults results(std::uint64_t account_id) const;

 private:
  struct Person {
    std::string name;
    wire::AccountKind kind = wire::AccountKind::GUEST;
    std::vector<wire::AgainstFirm> against;
    std::uint32_t ahead = 0;
    std::int64_t made = 0;
    std::uint64_t account_id = 0;
  };
  void rank();
  /// What the firm of a place is called now, and what its page's address has.
  [[nodiscard]] std::string id_at(std::size_t firm) const;
  [[nodiscard]] std::string name_at(std::size_t firm) const;
  [[nodiscard]] static RankedPerson shown(const Person& person, std::size_t place);

  /// When it was first asked whether it is settled.
  mutable std::int64_t asked_at_ = 0;
  /// By their order in `sim::kFirms`.
  std::map<std::size_t, wire::FirmFigures> figures_;
  wire::ClosedFirms closed_;
  /// The chunks of the working-out that is coming in, by their number.
  std::map<std::uint32_t, wire::ResultChunk> coming_;
  /// Those of the last that came whole, best first, and where each account is among them.
  std::vector<Person> people_;
  std::unordered_map<std::uint64_t, std::size_t> places_;
};

[[nodiscard]] std::string write(const Firms& body);
[[nodiscard]] std::string write(const FirmResults& body);

}  // namespace dse::gateway::api

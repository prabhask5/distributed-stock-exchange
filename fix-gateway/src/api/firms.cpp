#include "dse/gateway/api/firms.hpp"

#include <algorithm>
#include <tuple>
#include <utility>

#include "dse/gateway/api/floor.hpp"
#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/risk.hpp"
#include "dse/gateway/sim/firms.hpp"

namespace dse::gateway::api {
namespace {

constexpr std::size_t kBest = 10;
/// The data service says how the firms are every ten seconds.
constexpr std::int64_t kToldWithin = 15'000'000'000;

}  // namespace

void FirmBook::told(const wire::FirmFigures& figures) {
  const auto* const firm =
      std::ranges::find(sim::kFirms, std::string_view{figures.name().c_str()}, &sim::FirmName::bot);
  // One of a later version's simulator is passed over: this one has no name for it.
  if (firm != sim::kFirms.end()) {
    figures_.insert_or_assign(static_cast<std::size_t>(firm - sim::kFirms.begin()), figures);
  }
}

void FirmBook::told(const wire::ResultChunk& chunk) {
  if (!coming_.empty() && coming_.begin()->second.computed_at() != chunk.computed_at()) {
    if (coming_.begin()->second.computed_at() > chunk.computed_at()) {
      return;  // of an earlier one, which had more of them
    }
    coming_.clear();
  }
  coming_.insert_or_assign(chunk.chunk(), chunk);
  if (coming_.size() == chunk.chunks()) {
    rank();
    coming_.clear();
  }
}

void FirmBook::rank() {
  people_.clear();
  places_.clear();
  // Who has traded with more firms than a row has room for has more than one of them.
  for (const auto& [number, chunk] : coming_) {
    for (const wire::ResultRow& row : chunk.rows()) {
      const auto [place, is_new] = places_.try_emplace(row.account_id(), people_.size());
      if (is_new) {
        people_.push_back({.name = row.display_name().c_str(),
                           .kind = row.kind(),
                           .account_id = row.account_id()});
      }
      Person& person = people_[place->second];
      for (const wire::AgainstFirm& firm : row.firms()) {
        person.against.push_back(firm);
        person.ahead += firm.made() > 0 ? 1 : 0;
        person.made += firm.made();
      }
    }
  }
  places_.clear();
  std::ranges::sort(people_, [](const Person& a, const Person& b) {
    return std::tuple{b.ahead, b.made, a.account_id} < std::tuple{a.ahead, a.made, b.account_id};
  });
  for (std::size_t i = 0; i < people_.size(); ++i) {
    places_.emplace(people_[i].account_id, i);
  }
}

std::string FirmBook::id_at(std::size_t firm) const {
  const auto known = figures_.find(firm);
  return known != figures_.end() && known->second.firm_id().size() > 0
             ? std::string{known->second.firm_id().c_str()}
             : std::string{sim::kFirms.at(firm).id};
}
std::string FirmBook::name_at(std::size_t firm) const {
  const auto known = figures_.find(firm);
  return known != figures_.end() && known->second.firm_name().size() > 0
             ? std::string{known->second.firm_name().c_str()}
             : std::string{sim::kFirms.at(firm).name};
}

RankedPerson FirmBook::shown(const Person& person, std::size_t place) {
  return {.rank = static_cast<std::uint32_t>(place + 1),
          .name = person.name,
          .kind = person.kind == wire::AccountKind::GITHUB ? "github" : "guest",
          .ahead = person.ahead,
          .made = price_text(person.made)};
}

bool FirmBook::settled(std::int64_t now) const noexcept {
  if (asked_at_ == 0) {
    asked_at_ = now;
  }
  return !figures_.empty() || now - asked_at_ >= kToldWithin;
}

Firms FirmBook::firms(const std::vector<wire::Instrument>& instruments, const Books& books) const {
  Firms body;
  std::vector<double> spreads;
  for (const wire::Instrument& instrument : instruments) {
    const Book* const book = books.find(symbol_key(instrument.symbol().c_str()));
    if (book != nullptr && book->whole && !book->bids.empty() && !book->asks.empty()) {
      const auto bid = static_cast<double>(book->bids.front().price);
      const auto ask = static_cast<double>(book->asks.front().price);
      spreads.push_back((ask - bid) / ((ask + bid) / 2));
    }
  }
  if (!spreads.empty()) {
    const auto middle = spreads.begin() + static_cast<std::ptrdiff_t>(spreads.size() / 2);
    std::ranges::nth_element(spreads, middle);
    body.spread_percent = percent_text(static_cast<std::int64_t>(*middle * 10'000));
  }
  for (const auto& [firm, figures] : figures_) {
    const sim::FirmName& name = sim::kFirms.at(firm);
    body.trades = std::max(body.trades, figures.all_trades());
    body.with_people = std::max(body.with_people, figures.with_people());
    FirmInfo info{.id = id_at(firm),
                  .name = name_at(firm),
                  .kind = kind_of(name.style),
                  .trades = figures.trades(),
                  .shares = figures.shares(),
                  .made = price_text(figures.made()),
                  .open_orders = figures.open_orders(),
                  .minutes = {figures.minutes().begin(), figures.minutes().end()},
                  .last_day = {},
                  .last_day_largest = {},
                  .since = figures.since() > 0 ? std::optional{time_text(figures.since())}
                                               : std::nullopt};
    for (const wire::FirmShares& shares : figures.last_day_shares()) {
      info.last_day.push_back({.symbol = shares.symbol().c_str(), .quantity = shares.quantity()});
    }
    for (const wire::FirmTrade& trade : figures.last_day_largest()) {
      // In whole cents: an average has more decimals than say anything.
      const std::int64_t average =
          trade.quantity() > 0 ? trade.notional() / trade.quantity() / 100 * 100 : 0;
      info.last_day_largest.push_back({.symbol = trade.symbol().c_str(),
                                       .side = side_of(trade.side()),
                                       .quantity = trade.quantity(),
                                       .price = price_text(average)});
    }
    body.firms.push_back(std::move(info));
  }
  // The newest first: who came after one is the one of its kind that was seen before it here.
  std::map<std::size_t, std::string> after;
  for (const wire::ClosedFirm& firm : closed_.firms()) {
    const auto* const kind =
        std::ranges::find(sim::kFirms, std::string_view{firm.name().c_str()}, &sim::FirmName::bot);
    if (kind == sim::kFirms.end()) {
      continue;
    }
    const auto place = static_cast<std::size_t>(kind - sim::kFirms.begin());
    const auto next = after.try_emplace(place, id_at(place)).first;
    body.closed.push_back({.id = firm.firm_id().c_str(),
                           .name = firm.firm_name().c_str(),
                           .kind = kind_of(kind->style),
                           .began = time_text(firm.began()),
                           .ended = time_text(firm.ended()),
                           .made = price_text(firm.made()),
                           .capital = price_text(firm.capital()),
                           .followed_by = next->second});
    next->second = firm.firm_id().c_str();
  }
  return body;
}

FirmResults FirmBook::results(std::uint64_t account_id) const {
  FirmResults body{.people = static_cast<std::uint32_t>(people_.size())};
  for (std::size_t i = 0; i < std::min(kBest, people_.size()) && people_[i].ahead > 0; ++i) {
    body.best.push_back(shown(people_[i], i));
  }
  struct Count {
    std::uint32_t ahead = 0;
    std::uint32_t all = 0;
  };
  std::unordered_map<std::uint64_t, Count> counts;
  for (const Person& person : people_) {
    body.ahead_of_all += !figures_.empty() && person.ahead >= figures_.size() ? 1 : 0;
    for (const wire::AgainstFirm& firm : person.against) {
      Count& count = counts[firm.firm_account_id()];
      ++count.all;
      count.ahead += firm.made() > 0 ? 1 : 0;
    }
  }
  for (const auto& [firm, figures] : figures_) {
    const Count count = counts[figures.account_id()];
    body.firms.push_back({.firm = id_at(firm),
                          .people_ahead_percent = count.all > 0
                                                      ? std::optional{100 * count.ahead / count.all}
                                                      : std::nullopt});
  }
  if (account_id != 0) {
    OwnResults own;
    if (const auto place = places_.find(account_id); place != places_.end()) {
      const Person& person = people_[place->second];
      own.standing = shown(person, place->second);
      for (const auto& [firm, figures] : figures_) {
        const auto against =
            std::ranges::find(person.against, figures.account_id(),
                              [](const wire::AgainstFirm& of) { return of.firm_account_id(); });
        if (against != person.against.end()) {
          own.firms.push_back({.firm = id_at(firm),
                               .trades = against->trades(),
                               .made = price_text(against->made())});
        }
      }
    }
    body.own = std::move(own);
  }
  return body;
}

std::string write(const Firms& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const FirmResults& body) { return glz::write_json(body).value_or(std::string{}); }

}  // namespace dse::gateway::api

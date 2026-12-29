#include "dse/gateway/margin_desk.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>

namespace dse::gateway {

MarginDesk::~MarginDesk() {
  for (auto& [account_id, job] : jobs_) {
    if (!job->over) {
      sessions_->close(job->session, now_);
    }
  }
}

void MarginDesk::call(std::uint64_t account_id, std::int64_t now) {
  const auto [place, is_new] = jobs_.try_emplace(account_id);
  if (!is_new) {
    return;
  }
  place->second = std::make_unique<Job>();
  Job& job = *place->second;
  job.began = now;
  job.next_at = now;
  job.session = sessions_->open({.account_id = account_id, .kind = SessionKind::web}, job, now);
}

void MarginDesk::tick(std::int64_t now) {
  now_ = now;
  for (auto at = jobs_.begin(); at != jobs_.end();) {
    auto& [account_id, job] = *at;
    bool done = job->over || now - job->began >= options_.patience;
    if (!done && job->is_ready && now >= job->next_at) {
      job->next_at = now + options_.between_orders;
      done = close_some(account_id, *job, now);
    }
    if (!done) {
      ++at;
      continue;
    }
    if (!job->over) {
      sessions_->close(job->session, now);
    }
    at = jobs_.erase(at);
  }
}

bool MarginDesk::close_some(std::uint64_t account_id, Job& job, std::int64_t now) {
  const std::optional<AccountStanding> has = sessions_->standing_of(account_id);
  if (!has) {
    return false;
  }
  const Standing& standing = has->standing;
  // A fifth more than it must have: it is not to be called again at the next tick of the price.
  const Money enough = standing.needed() + (standing.needed() / 5);
  if ((standing.borrowed == 0 && standing.owed == 0) || standing.equity >= enough) {
    return true;
  }
  if (!std::exchange(job.cancelled, true)) {
    // What its open orders have set aside is not there to be sold.
    wire::OrderMassCancel all;
    all.client_order_id(++last_id_);
    all.scope(wire::MassCancelScope::ALL_ORDERS);
    sessions_->mass_cancel(job.session, all, now);
    return false;
  }
  // The largest that is closed with a gain in standing: any share it owes, and shares it has while
  // it owes money.
  const AccountRisk::Position* largest = nullptr;
  Money most = 0;
  std::int64_t price = 0;
  for (const AccountRisk::Position& position : has->positions) {
    const std::int64_t mark = marks_->mark(position.symbol);
    const Money worth = std::abs(position.quantity) * mark;
    if (worth > most && (position.quantity < 0 || standing.borrowed > 0)) {
      largest = &position;
      most = worth;
      price = mark;
    }
  }
  if (largest == nullptr) {
    return true;
  }
  const bool sell = largest->quantity > 0;
  // A dollar's worth closed takes 0.30 (with the fifth) or 0.36 from what it must have.
  const Money missing = enough - standing.equity;
  const Money closing = std::min(options_.piece, sell ? missing / 30 * 100 : missing / 36 * 100);
  wire::OrderNew order;
  order.client_order_id(++last_id_);
  order.symbol(symbol_text(largest->symbol));
  order.side(sell ? wire::Side::SELL : wire::Side::BUY);
  order.type(wire::OrderType::MARKET);
  order.time_in_force(wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  order.quantity(std::clamp<std::int64_t>((closing / price) + 1, 1, std::abs(largest->quantity)));
  if (!std::exchange(job.said, true) && told_) {
    told_(account_id, largest->symbol, sell);
  }
  sessions_->submit(job.session, order, now);
  return false;
}

}  // namespace dse::gateway

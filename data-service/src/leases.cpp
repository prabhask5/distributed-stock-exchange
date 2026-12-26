#include "dse/data/leases.hpp"

#include <utility>

#include "dse/data/accounts.hpp"

namespace dse::data {

namespace {

using Error = std::unexpected<std::string>;

struct Held {
  std::int64_t gateway_id = 0;
  std::int64_t expires_at = 0;
  std::int64_t wanted_by = 0;
};

}  // namespace

std::expected<LeaseAnswer, std::string> lease(Database& database, LeaseAction action,
                                              std::int64_t account_id, std::int64_t gateway_id,
                                              std::int64_t now, std::int64_t instead_of) {
  auto row =
      database.prepare("SELECT gateway_id, expires_at, wanted_by FROM leases WHERE account_id = ?");
  if (!row) {
    return Error(std::move(row.error()));
  }
  row->bind(1, account_id);
  const auto found = row->step();
  if (!found) {
    return Error(found.error());
  }
  Held held;
  if (*found) {
    held = {
        .gateway_id = row->integer(0), .expires_at = row->integer(1), .wanted_by = row->integer(2)};
  }
  row->reset();
  const bool live = held.gateway_id != 0 && held.expires_at > now;
  const bool mine = live && held.gateway_id == gateway_id;
  const LeaseAnswer as_it_is{.granted = false,
                             .holder_gateway_id = live ? held.gateway_id : 0,
                             .expires_at = live ? held.expires_at : 0};

  if (action == LeaseAction::release) {
    if (!mine) {
      return as_it_is;
    }
    auto drop = database.prepare("DELETE FROM leases WHERE account_id = ?");
    if (!drop) {
      return Error(std::move(drop.error()));
    }
    if (auto dropped = drop->bind(1, account_id).run(); !dropped) {
      return Error(std::move(dropped.error()));
    }
    return LeaseAnswer{};
  }

  if (live && !mine) {
    // Another gateway's, which is told to let go by the first acquisition that names it.
    if (action == LeaseAction::acquire && instead_of == held.gateway_id &&
        held.wanted_by != gateway_id) {
      auto want = database.prepare("UPDATE leases SET wanted_by = ?2 WHERE account_id = ?1");
      if (!want) {
        return Error(std::move(want.error()));
      }
      if (auto wanted = want->bind(1, account_id).bind(2, gateway_id).run(); !wanted) {
        return Error(std::move(wanted.error()));
      }
      if (auto told = tell_gateway(database, account_id, event_kind::kLeaseKick, held.gateway_id);
          !told) {
        return Error(std::move(told.error()));
      }
    }
    return as_it_is;
  }
  if (mine && held.wanted_by != 0) {
    // Wanted by another: it is not extended, and is the other's when it runs out.
    return LeaseAnswer{.granted = action == LeaseAction::acquire,
                       .holder_gateway_id = held.gateway_id,
                       .expires_at = held.expires_at};
  }
  if (!live) {
    // Nobody's: it must be an account that someone can hold.
    auto account = database.prepare(
        "SELECT 1 FROM accounts WHERE account_id = ? AND merged_into IS NULL"
        " AND closed_at IS NULL");
    if (!account) {
      return Error(std::move(account.error()));
    }
    const auto known = account->bind(1, account_id).step();
    if (!known) {
      return Error(known.error());
    }
    if (!*known) {
      return LeaseAnswer{.known = false};
    }
  }
  auto take = database.prepare(
      "INSERT INTO leases (account_id, gateway_id, expires_at, wanted_by) VALUES (?1, ?2, ?3, 0)"
      " ON CONFLICT (account_id) DO UPDATE SET gateway_id = ?2, expires_at = ?3, wanted_by = 0");
  if (!take) {
    return Error(std::move(take.error()));
  }
  if (auto taken = take->bind(1, account_id).bind(2, gateway_id).bind(3, now + kLeaseTime).run();
      !taken) {
    return Error(std::move(taken.error()));
  }
  return LeaseAnswer{
      .granted = true, .holder_gateway_id = gateway_id, .expires_at = now + kLeaseTime};
}

}  // namespace dse::data

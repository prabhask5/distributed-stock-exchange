#include "dse/data/rpc.hpp"

#include <algorithm>
#include <chrono>
#include <deque>
#include <iterator>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "dse/data/accounts.hpp"
#include "dse/data/credentials.hpp"
#include "dse/data/history.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/leases.hpp"

#include "dse/dds/report_rows.hpp"
#include "dse/dds/topics.hpp"

namespace dse::data {

namespace {

/// Whether answering changes nothing, now or for the next asker: any copy of the data can do it.
bool only_reads(wire::RpcKind kind) noexcept {
  return kind == wire::RpcKind::HISTORY || kind == wire::RpcKind::LEADERBOARD;
}

/// One page of a market's symbols with the prices an engine starts from:
/// what the market data last said, and until the symbol has any, its
/// reference price as previous close and no last trade.
wire::RpcStatus last_prices(Store& store, const wire::LastPricesRequest& request,
                            wire::LastPricesPage& page) {
  return store.read([&](Database& database) {
    auto market = database.prepare("SELECT 1 FROM markets WHERE market_id = ?");
    auto rows = database.prepare(
        "SELECT i.symbol, COALESCE(p.last, 0), COALESCE(p.previous_close, i.reference_price)"
        " FROM instruments i LEFT JOIN last_prices p ON p.symbol = i.symbol"
        " WHERE i.market_id = ? AND i.symbol > ? ORDER BY i.symbol LIMIT ?");
    if (!market || !rows) {
      return wire::RpcStatus::RPC_BUSY;
    }
    market->bind(1, std::int64_t{request.market_id()});
    const auto known = market->step();
    if (!known) {
      return wire::RpcStatus::RPC_BUSY;
    }
    if (!*known) {
      return wire::RpcStatus::RPC_NOT_FOUND;
    }
    // One row more than a page holds says whether another page follows.
    rows->bind(1, std::int64_t{request.market_id()})
        .bind(2, std::string_view(request.after_symbol().c_str()))
        .bind(3, std::int64_t{wire::RPC_PAGE_ROWS} + 1);
    page.last_page(true);
    const auto number = recorded(database, request.market_id());
    if (!number) {
      return wire::RpcStatus::RPC_BUSY;
    }
    page.recorded(*number);
    while (true) {
      const auto more = rows->step();
      if (!more) {
        return wire::RpcStatus::RPC_BUSY;
      }
      if (!*more) {
        return wire::RpcStatus::RPC_OK;
      }
      if (page.prices().size() == wire::RPC_PAGE_ROWS) {
        page.last_page(false);
        return wire::RpcStatus::RPC_OK;
      }
      wire::LastPrice price;
      price.symbol(rows->text(0));
      price.last(rows->integer(1));
      price.previous_close(rows->integer(2));
      page.prices().push_back(price);
    }
  });
}

/// A body of `kind` with nothing in it: what a reply that is not `RPC_OK` carries.
void empty_body(wire::RpcKind kind, wire::RpcReplyBody& body) {
  switch (kind) {
    case wire::RpcKind::LAST_PRICES:
      body.last_prices(wire::LastPricesPage{});
      break;
    case wire::RpcKind::HISTORY:
      body.history(wire::HistoryPage{});
      break;
    case wire::RpcKind::ORDER_STATUS:
      body.order_status(wire::OrderStatusPage{});
      break;
    case wire::RpcKind::ACCOUNT_LOAD:
      body.account(wire::AccountPage{});
      break;
    case wire::RpcKind::LEASE:
      body.lease(wire::LeaseReply{});
      break;
    case wire::RpcKind::CREDENTIAL_CHECK:
      body.credential_check(wire::CredentialCheckReply{});
      break;
    case wire::RpcKind::ACCOUNT_CHANGE:
      body.account_change(wire::AccountChangeReply{});
      break;
    case wire::RpcKind::CREDENTIAL_CHANGE:
      body.credentials(wire::CredentialPage{});
      break;
    case wire::RpcKind::LEADERBOARD:
      body.leaderboard(wire::LeaderboardPage{});
      break;
  }
}

wire::LeaderboardRow to_wire(const Ranked& ranked) {
  wire::LeaderboardRow row;
  row.rank(static_cast<std::uint32_t>(ranked.rank));
  row.account_id(static_cast<std::uint64_t>(ranked.account_id));
  row.display_name(ranked.display_name);
  row.kind(ranked.kind == "github" ? wire::AccountKind::GITHUB : wire::AccountKind::GUEST);
  row.equity(ranked.equity);
  row.return_bp(ranked.return_bp);
  return row;
}

/// The board as it was last worked out.
wire::RpcStatus leaderboard_page(Store& store, const wire::LeaderboardRequest& request,
                                 wire::LeaderboardPage& page) {
  Period period = Period::day;
  switch (request.period()) {
    case wire::LeaderboardPeriod::PERIOD_DAY:
      break;
    case wire::LeaderboardPeriod::PERIOD_ALL:
      period = Period::all;
      break;
    case wire::LeaderboardPeriod::PERIOD_WEEK:
      period = Period::week;
      break;
    case wire::LeaderboardPeriod::PERIOD_MONTH:
      period = Period::month;
      break;
    default:
      return wire::RpcStatus::RPC_INVALID;
  }
  const auto board = store.read([&](Database& database) {
    return leaderboard(database, period, static_cast<std::int64_t>(request.account_id()),
                       wire::RPC_PAGE_ROWS);
  });
  if (!board) {
    return wire::RpcStatus::RPC_BUSY;
  }
  for (const Ranked& ranked : board->rows) {
    page.rows().push_back(to_wire(ranked));
  }
  page.own(to_wire(board->own));
  page.accounts(static_cast<std::uint32_t>(board->accounts));
  page.computed_at(board->computed_at);
  return wire::RpcStatus::RPC_OK;
}

/// An execution report as it was published.
wire::ExecutionReport to_wire(const Execution& e) {
  const auto number = [](std::int64_t value) { return static_cast<std::uint64_t>(value); };
  const auto small = [](std::int64_t value) { return static_cast<std::uint32_t>(value); };
  wire::ExecutionReport report;
  report.market_id(static_cast<std::uint16_t>(e.market_id));
  report.report_seq(number(e.report_seq));
  report.market_seq(number(e.market_seq));
  report.stream_seq(number(e.stream_seq));
  report.timestamp(e.time);
  report.gateway_id(number(e.gateway_id));
  report.account_id(number(e.account_id));
  report.client_order_id(number(e.client_order_id));
  report.original_client_order_id(number(e.original_client_order_id));
  report.order_id(number(e.order_id));
  report.exec_id(number(e.exec_id));
  report.exec_type(static_cast<wire::ExecType>(small(e.exec_type)));
  report.order_status(static_cast<wire::OrderStatus>(small(e.order_status)));
  report.reject_reason(static_cast<wire::RejectReason>(small(e.reject_reason)));
  report.symbol(e.symbol);
  report.side(static_cast<wire::Side>(small(e.side)));
  report.type(static_cast<wire::OrderType>(small(e.type)));
  report.time_in_force(static_cast<wire::TimeInForce>(small(e.time_in_force)));
  report.price(e.price);
  report.stop_price(e.stop_price);
  report.quantity(e.quantity);
  report.last_price(e.last_price);
  report.last_quantity(e.last_quantity);
  report.cumulative_quantity(e.cumulative_quantity);
  report.leaves_quantity(e.leaves_quantity);
  report.cumulative_notional(e.cumulative_notional);
  report.trade_id(number(e.trade_id));
  report.aggressor(e.aggressor != 0);
  report.trade_condition(static_cast<wire::TradeCondition>(small(e.trade_condition)));
  report.affected_orders(small(e.affected_orders));
  report.fee(e.fee);
  report.display(static_cast<wire::OrderDisplay>(small(e.display)));
  report.display_quantity(e.display_quantity);
  return report;
}

wire::Candle to_wire(const CandleRow& row) {
  wire::Candle candle;
  candle.start_time(row.start_time);
  candle.open(row.open);
  candle.high(row.high);
  candle.low(row.low);
  candle.close(row.close);
  candle.volume(row.volume);
  candle.notional(row.notional);
  return candle;
}

/// A page of history, newest first. The rows are of the kind asked, also when there are none.
wire::RpcStatus history_page(Store& store, const wire::HistoryRequest& request,
                             wire::HistoryPage& page) {
  const Window window{
      .from_time = request.from_time(), .to_time = request.to_time(), .cursor = request.cursor()};
  const std::string symbol = request.symbol().c_str();
  if (window.from_time < 0 || window.to_time < 0) {
    return wire::RpcStatus::RPC_INVALID;
  }
  return store.read([&](Database& database) {
    switch (request.kind()) {
      case wire::HistoryKind::CANDLES:
      case wire::HistoryKind::DAY_STATS: {
        const bool days = request.kind() == wire::HistoryKind::DAY_STATS;
        if (!days && !is_candle_interval(request.interval_seconds())) {
          return wire::RpcStatus::RPC_INVALID;
        }
        const auto rows = days ? day_stats(database, symbol, window, wire::RPC_PAGE_ROWS)
                               : candles(database, symbol, request.interval_seconds(), window,
                                         wire::RPC_PAGE_ROWS);
        if (!rows) {
          return wire::RpcStatus::RPC_BUSY;
        }
        std::vector<wire::Candle> bars;
        bars.reserve(rows->rows.size());
        for (const CandleRow& row : rows->rows) {
          bars.push_back(to_wire(row));
        }
        // The discriminator is the kind asked: both kinds are candles on the wire.
        page.rows().candles(bars);
        page.rows()._d(request.kind());
        page.next_cursor(rows->next_cursor);
        return wire::RpcStatus::RPC_OK;
      }
      case wire::HistoryKind::TRADES: {
        const auto rows = trades(database, symbol, window, wire::RPC_PAGE_ROWS);
        if (!rows) {
          return wire::RpcStatus::RPC_BUSY;
        }
        std::vector<wire::TradeRecord> prints;
        prints.reserve(rows->rows.size());
        for (const TradeRow& row : rows->rows) {
          wire::TradeRecord print;
          print.trade_id(static_cast<std::uint64_t>(row.trade_id));
          print.time(row.time);
          print.price(row.price);
          print.quantity(row.quantity);
          print.aggressor(static_cast<wire::Side>(static_cast<std::uint32_t>(row.aggressor)));
          print.condition(
              static_cast<wire::TradeCondition>(static_cast<std::uint32_t>(row.condition)));
          prints.push_back(print);
        }
        page.rows().trades(prints);
        page.next_cursor(rows->next_cursor);
        return wire::RpcStatus::RPC_OK;
      }
      case wire::HistoryKind::EXECUTIONS: {
        if (request.account_id() == 0) {
          return wire::RpcStatus::RPC_INVALID;
        }
        const auto rows = executions(database, static_cast<std::int64_t>(request.account_id()),
                                     symbol, window, wire::RPC_PAGE_ROWS);
        if (!rows) {
          return wire::RpcStatus::RPC_BUSY;
        }
        std::vector<wire::ReportRow> reports;
        for (const Execution& row : rows->rows) {
          dds::put_report(reports, page.more(), to_wire(row));
        }
        page.rows().executions(reports);
        page.next_cursor(rows->next_cursor);
        return wire::RpcStatus::RPC_OK;
      }
    }
    // A kind of a later version of the contract.
    return wire::RpcStatus::RPC_INVALID;
  });
}

/// How far each market's reports are counted in what the database says now. False when it cannot
/// be read.
bool read_counted(Database& database, std::vector<wire::Counted>& counted) {
  auto applied = database.prepare("SELECT market_id, report_seq FROM applied ORDER BY market_id");
  if (!applied) {
    return false;
  }
  while (counted.size() < wire::RPC_PAGE_ROWS) {
    const auto more = applied->step();
    if (!more) {
      return false;
    }
    if (!*more) {
      break;
    }
    wire::Counted market;
    market.market_id(static_cast<std::uint16_t>(applied->integer(0)));
    market.report_seq(static_cast<std::uint64_t>(applied->integer(1)));
    counted.push_back(market);
  }
  return true;
}

/// The latest state of an account's orders, by order id; or a market's open orders.
wire::RpcStatus order_status_page(Store& store, const wire::OrderStatusRequest& request,
                                  wire::OrderStatusPage& page) {
  const bool of_market = request.account_id() == 0;
  if (of_market && (request.market_id() == 0 || !request.open_only())) {
    return wire::RpcStatus::RPC_INVALID;
  }
  return store.read([&](Database& database) {
    const auto rows =
        of_market
            ? open_orders(database, request.market_id(), request.cursor(), wire::RPC_PAGE_ROWS)
            : order_status(database, static_cast<std::int64_t>(request.account_id()),
                           request.open_only(), request.cursor(), wire::RPC_PAGE_ROWS);
    if (!rows || !read_counted(database, page.counted())) {
      return wire::RpcStatus::RPC_BUSY;
    }
    for (const Execution& row : rows->rows) {
      dds::put_report(page.orders(), page.more(), to_wire(row));
    }
    page.next_cursor(rows->next_cursor);
    return wire::RpcStatus::RPC_OK;
  });
}

wire::RpcStatus status_of(ChangeStatus status) {
  switch (status) {
    case ChangeStatus::not_found:
      return wire::RpcStatus::RPC_NOT_FOUND;
    case ChangeStatus::invalid:
      return wire::RpcStatus::RPC_INVALID;
    case ChangeStatus::done:
      break;
  }
  return wire::RpcStatus::RPC_OK;
}

std::optional<LeaseAction> action_of(const wire::LeaseRequest& request) {
  if (request.gateway_id() == 0) {
    return std::nullopt;
  }
  switch (request.action()) {
    case wire::LeaseAction::ACQUIRE:
      return LeaseAction::acquire;
    case wire::LeaseAction::RENEW:
      return LeaseAction::renew;
    case wire::LeaseAction::RELEASE:
      return LeaseAction::release;
    default:
      return std::nullopt;
  }
}

/// Lease requests, one after the other and all in one transaction, committed before any is
/// answered. Each gateway renews what it holds every five seconds, a hundred accounts and more: a
/// commit for each, which a copy must have too, takes longer than that on a slow disk.
void lease_requests(Store& store, std::span<const wire::ServiceRequest> requests, std::int64_t now,
                    std::span<wire::ServiceReply> replies) {
  std::vector<LeaseAnswer> answers(requests.size());
  const auto written = store.write_now([&](Database& database) -> std::expected<void, std::string> {
    for (std::size_t i = 0; i < requests.size(); ++i) {
      const wire::LeaseRequest& request = requests[i].body().lease();
      const auto action = action_of(request);
      if (!action) {
        continue;
      }
      auto given = lease(database, *action, static_cast<std::int64_t>(request.account_id()),
                         static_cast<std::int64_t>(request.gateway_id()), now,
                         static_cast<std::int64_t>(request.instead_of_gateway_id()));
      if (!given) {
        return std::unexpected(std::move(given.error()));
      }
      answers[i] = *given;
    }
    return {};
  });
  for (std::size_t i = 0; i < requests.size(); ++i) {
    if (!action_of(requests[i].body().lease())) {
      replies[i].status(wire::RpcStatus::RPC_INVALID);
    } else if (!written) {
      replies[i].status(wire::RpcStatus::RPC_BUSY);
    } else if (!answers[i].known) {
      replies[i].status(wire::RpcStatus::RPC_NOT_FOUND);
    } else {
      wire::LeaseReply reply;
      reply.granted(answers[i].granted);
      reply.holder_gateway_id(static_cast<std::uint64_t>(answers[i].holder_gateway_id));
      reply.expires_at(answers[i].expires_at);
      replies[i].body().lease(reply);
      replies[i].status(wire::RpcStatus::RPC_OK);
    }
  }
}

wire::CredentialInfo to_wire(const Credential& credential) {
  wire::CredentialInfo info;
  info.credential_id(static_cast<std::uint64_t>(credential.credential_id));
  info.kind(credential.kind == "fix" ? wire::CredentialKind::FIX_LOGON
                                     : wire::CredentialKind::API_TOKEN);
  info.identity(credential.identity);
  info.label(credential.label);
  info.scope(credential.scope == scope::kRead ? wire::TokenScope::SCOPE_READ
                                              : wire::TokenScope::SCOPE_TRADE);
  info.cancel_on_disconnect(credential.cancel_on_disconnect);
  info.created_at(credential.created_at);
  info.last_used_at(credential.last_used_at);
  info.revoked(credential.revoked);
  return info;
}

/// What a client presented: valid or not is an answer, not an error.
wire::RpcStatus credential_check(Store& store, CredentialChecker& checker,
                                 const wire::CredentialCheckRequest& request, std::int64_t now,
                                 wire::CredentialCheckReply& reply) {
  const auto checked = store.read([&](Database& database) {
    return request.kind() == wire::CredentialKind::FIX_LOGON
               ? checker.fix_logon(database, request.identity().c_str(), request.secret().c_str(),
                                   now)
               : CredentialChecker::api_token(database, request.secret().c_str(), now);
  });
  if (!checked) {
    return wire::RpcStatus::RPC_BUSY;
  }
  reply.valid(checked->valid);
  if (checked->valid) {
    const Credential& credential = checked->credential;
    reply.account_id(static_cast<std::uint64_t>(credential.account_id));
    reply.credential_id(static_cast<std::uint64_t>(credential.credential_id));
    reply.cancel_on_disconnect(credential.cancel_on_disconnect);
    reply.scope(credential.scope == scope::kRead ? wire::TokenScope::SCOPE_READ
                                                 : wire::TokenScope::SCOPE_TRADE);
    // When it was last used need not be exact: with the next batch.
    store.write([id = credential.credential_id, now](Database& database) {
      return mark_used(database, id, now);
    });
  }
  return wire::RpcStatus::RPC_OK;
}

wire::RpcStatus credential_change(Store& store, const wire::CredentialChangeRequest& request,
                                  std::int64_t now, wire::CredentialPage& page) {
  const auto account = static_cast<std::int64_t>(request.account_id());
  page.last_page(true);
  if (request.action() == wire::CredentialAction::LIST_CREDENTIALS) {
    // One more than a page holds says whether another page follows.
    const auto listed = store.read([&](Database& database) {
      return list_credentials(database, account, static_cast<std::int64_t>(request.credential_id()),
                              std::int64_t{wire::RPC_PAGE_ROWS} + 1);
    });
    if (!listed) {
      return wire::RpcStatus::RPC_BUSY;
    }
    for (const Credential& credential : *listed) {
      if (page.credentials().size() == wire::RPC_PAGE_ROWS) {
        page.last_page(false);
        break;
      }
      page.credentials().push_back(to_wire(credential));
    }
    return wire::RpcStatus::RPC_OK;
  }
  CredentialChange change;
  switch (request.action()) {
    case wire::CredentialAction::CREATE_FIX_CREDENTIAL:
      change.action = CredentialAction::create_fix;
      break;
    case wire::CredentialAction::CREATE_API_TOKEN:
      change.action = CredentialAction::create_token;
      break;
    case wire::CredentialAction::REVOKE_CREDENTIAL:
      change.action = CredentialAction::revoke;
      break;
    default:
      return wire::RpcStatus::RPC_INVALID;
  }
  change.request_key = request.request_key();
  change.account_id = account;
  change.credential_id = static_cast<std::int64_t>(request.credential_id());
  change.secret = request.secret().c_str();
  change.label = request.label().c_str();
  change.scope = request.scope() == wire::TokenScope::SCOPE_READ ? scope::kRead : scope::kTrade;
  change.cancel_on_disconnect = request.cancel_on_disconnect();
  CredentialChanged changed;
  const auto written = store.write_for_good([&](Database& database) {
    return change_credential(database, change, now).transform([&](const CredentialChanged& made) {
      changed = made;
    });
  });
  if (!written) {
    return wire::RpcStatus::RPC_BUSY;
  }
  if (changed.status == ChangeStatus::done) {
    page.credentials().push_back(to_wire(changed.credential));
  }
  return status_of(changed.status);
}

/// One page of an account: who it is, its cash, and its positions by symbol.
/// An account that was merged or closed is nobody's any more.
wire::RpcStatus account_page(Store& store, const wire::AccountLoadRequest& request,
                             wire::AccountPage& page) {
  return store.read([&](Database& database) {
    const auto id = static_cast<std::int64_t>(request.account_id());
    auto account = database.prepare(
        "SELECT a.kind, a.display_name, a.self_trade_prevention, COALESCE(b.cash, 0),"
        " COALESCE(a.github_id, 0)"
        " FROM accounts a LEFT JOIN balances b ON b.account_id = a.account_id"
        " WHERE a.account_id = ? AND a.merged_into IS NULL AND a.closed_at IS NULL");
    auto positions = database.prepare(
        "SELECT symbol, quantity, cost FROM positions WHERE account_id = ? AND symbol > ?"
        " ORDER BY symbol LIMIT ?");
    if (!account || !positions || !read_counted(database, page.counted())) {
      return wire::RpcStatus::RPC_BUSY;
    }
    account->bind(1, id);
    const auto found = account->step();
    if (!found) {
      return wire::RpcStatus::RPC_BUSY;
    }
    if (!*found) {
      return wire::RpcStatus::RPC_NOT_FOUND;
    }
    const std::string kind = account->text(0);
    page.account_id(request.account_id());
    page.kind(kind == "github" ? wire::AccountKind::GITHUB
              : kind == "bot"  ? wire::AccountKind::BOT
                               : wire::AccountKind::GUEST);
    page.display_name(account->text(1));
    page.github_id(static_cast<std::uint64_t>(account->integer(4)));
    page.self_trade_prevention(
        static_cast<wire::SelfTradePrevention>(static_cast<std::uint32_t>(account->integer(2))));
    page.cash(account->integer(3));
    positions->bind(1, id)
        .bind(2, std::string_view(request.after_symbol().c_str()))
        .bind(3, std::int64_t{wire::RPC_PAGE_ROWS} + 1);
    page.last_page(true);
    while (true) {
      const auto more = positions->step();
      if (!more) {
        return wire::RpcStatus::RPC_BUSY;
      }
      if (!*more) {
        return wire::RpcStatus::RPC_OK;
      }
      if (page.positions().size() == wire::RPC_PAGE_ROWS) {
        page.last_page(false);
        return wire::RpcStatus::RPC_OK;
      }
      wire::Position position;
      position.symbol(positions->text(0));
      position.quantity(positions->integer(1));
      position.cost(positions->integer(2));
      page.positions().push_back(position);
    }
  });
}

/// Makes the change in a transaction of its own, committed before the answer.
wire::RpcStatus account_change(Store& store, const wire::AccountChangeRequest& request,
                               std::int64_t now, wire::AccountChangeReply& reply) {
  AccountChange change;
  switch (request.action()) {
    case wire::AccountAction::CREATE_GUEST:
      change.action = AccountAction::create_guest;
      break;
    case wire::AccountAction::SIGN_IN_GITHUB:
      change.action = AccountAction::sign_in_github;
      break;
    case wire::AccountAction::RESET:
      change.action = AccountAction::reset;
      break;
    case wire::AccountAction::MERGE:
      change.action = AccountAction::merge;
      break;
    case wire::AccountAction::SET_SELF_TRADE_PREVENTION:
      change.action = AccountAction::set_self_trade_prevention;
      break;
    case wire::AccountAction::CREATE_BOT:
      change.action = AccountAction::create_bot;
      break;
    default:
      // An action of a later version of the contract.
      return wire::RpcStatus::RPC_INVALID;
  }
  switch (request.keep()) {
    case wire::MergeKeep::KEEP_GUEST:
      change.keep = MergeKeep::guest;
      break;
    case wire::MergeKeep::KEEP_GITHUB:
      change.keep = MergeKeep::github;
      break;
    case wire::MergeKeep::KEEP_BOTH:
      change.keep = MergeKeep::both;
      break;
    default:
      return wire::RpcStatus::RPC_INVALID;
  }
  change.request_key = request.request_key();
  change.account_id = static_cast<std::int64_t>(request.account_id());
  change.other_account_id = static_cast<std::int64_t>(request.other_account_id());
  change.github_id = static_cast<std::int64_t>(request.github_id());
  change.github_login = request.github_login().c_str();
  change.bot_name = request.bot_name().c_str();
  change.self_trade_prevention =
      static_cast<std::int64_t>(static_cast<std::uint32_t>(request.self_trade_prevention()));

  AccountChanged changed;
  const auto written = store.write_for_good([&](Database& database) {
    return change_account(database, change, now).transform([&](const AccountChanged& made) {
      changed = made;
    });
  });
  if (!written) {
    return wire::RpcStatus::RPC_BUSY;
  }
  if (changed.status != ChangeStatus::done) {
    return status_of(changed.status);
  }
  reply.account_id(static_cast<std::uint64_t>(changed.account_id));
  reply.existed(changed.existed);
  return wire::RpcStatus::RPC_OK;
}

}  // namespace

namespace {

/// The reply to `request` with nothing in it yet.
wire::ServiceReply begun(const wire::ServiceRequest& request) {
  wire::ServiceReply reply;
  reply.protocol_version(wire::PROTOCOL_VERSION);
  reply.requester_id(request.requester_id());
  reply.correlation_id(request.correlation_id());
  empty_body(request.body()._d(), reply.body());
  return reply;
}

}  // namespace

bool is_lease(const wire::ServiceRequest& request) {
  return request.protocol_version() == wire::PROTOCOL_VERSION &&
         request.body()._d() == wire::RpcKind::LEASE;
}

std::vector<wire::ServiceReply> answer_leases(Store& store,
                                              std::span<const wire::ServiceRequest> requests,
                                              std::int64_t now) {
  std::vector<wire::ServiceReply> replies;
  replies.reserve(requests.size());
  std::ranges::transform(requests, std::back_inserter(replies), begun);
  lease_requests(store, requests, now, replies);
  return replies;
}

wire::ServiceReply answer(Store& store, const wire::ServiceRequest& request, std::int64_t now,
                          CredentialChecker* checker) {
  wire::ServiceReply reply = begun(request);
  const wire::RpcKind kind = request.body()._d();
  if (request.protocol_version() != wire::PROTOCOL_VERSION) {
    reply.status(wire::RpcStatus::RPC_VERSION_MISMATCH);
    return reply;
  }
  switch (kind) {
    case wire::RpcKind::LAST_PRICES: {
      wire::LastPricesPage page;
      reply.status(last_prices(store, request.body().last_prices(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().last_prices(page);
      }
      break;
    }
    case wire::RpcKind::ACCOUNT_LOAD: {
      wire::AccountPage page;
      reply.status(account_page(store, request.body().account_load(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().account(page);
      }
      break;
    }
    case wire::RpcKind::ACCOUNT_CHANGE: {
      wire::AccountChangeReply changed;
      reply.status(account_change(store, request.body().account_change(), now, changed));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().account_change(changed);
      }
      break;
    }
    case wire::RpcKind::LEASE:
      return answer_leases(store, std::span(&request, 1), now).front();
    case wire::RpcKind::CREDENTIAL_CHECK: {
      CredentialChecker once;
      wire::CredentialCheckReply checked;
      reply.status(credential_check(store, checker != nullptr ? *checker : once,
                                    request.body().credential_check(), now, checked));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().credential_check(checked);
      }
      break;
    }
    case wire::RpcKind::CREDENTIAL_CHANGE: {
      wire::CredentialPage page;
      reply.status(credential_change(store, request.body().credential_change(), now, page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().credentials(page);
      }
      break;
    }
    case wire::RpcKind::HISTORY: {
      wire::HistoryPage page;
      reply.status(history_page(store, request.body().history(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().history(page);
      }
      break;
    }
    case wire::RpcKind::LEADERBOARD: {
      wire::LeaderboardPage page;
      reply.status(leaderboard_page(store, request.body().leaderboard(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().leaderboard(page);
      }
      break;
    }
    case wire::RpcKind::ORDER_STATUS: {
      wire::OrderStatusPage page;
      reply.status(order_status_page(store, request.body().order_status(), page));
      if (reply.status() == wire::RpcStatus::RPC_OK) {
        reply.body().order_status(page);
      }
      break;
    }
    default:
      // A kind of a later version of the contract.
      reply.status(wire::RpcStatus::RPC_INVALID);
      break;
  }
  return reply;
}

namespace {

bool is_renewal(const wire::ServiceRequest& request) {
  return request.body().lease().action() == wire::LeaseAction::RENEW;
}

}  // namespace

struct RpcServer::State {
  Store* store = nullptr;
  dds::Participant* participant = nullptr;
  bool leads = true;
  dds::Reader<wire::ServiceRequest> requests;
  dds::Writer<wire::ServiceReply> replies;
  dds::Writer<wire::AccountEvent> events;
  CredentialChecker checker;
  std::uint64_t refused = 0;
  std::uint64_t answered = 0;
  std::uint64_t changes = 0;
  /// Taken and not answered yet, in the order they came.
  std::deque<wire::ServiceRequest> waiting;

  std::chrono::steady_clock::time_point committed_at;
  /// Renewals of leases, and when the first of them came. They are not urgent (a lease has ten
  /// seconds left when it is renewed) and come over a while: they wait for each other.
  std::vector<wire::ServiceRequest> renewals;
  std::chrono::steady_clock::time_point renewals_since;

  /// Leases that are to be answered now: all of them as soon as one is not a renewal, so that
  /// each account's stay in their order.
  [[nodiscard]] bool leases_are_due(std::chrono::steady_clock::time_point now) const {
    constexpr std::chrono::milliseconds kTogether{250};
    return !renewals.empty() &&
           (now - renewals_since >= kTogether || !std::ranges::all_of(renewals, is_renewal));
  }

  /// Before what is read of an account or of the market's history is read: what was recorded up to
  /// now is committed for it, unless that was done just before.
  void bring_up_to_date(wire::RpcKind kind) {
    constexpr std::chrono::milliseconds kFreshFor{50};
    const bool read = kind == wire::RpcKind::ACCOUNT_LOAD || kind == wire::RpcKind::ORDER_STATUS ||
                      kind == wire::RpcKind::HISTORY || kind == wire::RpcKind::LAST_PRICES;
    if (leads && read && std::chrono::steady_clock::now() - committed_at >= kFreshFor) {
      store->flush();
      committed_at = std::chrono::steady_clock::now();
    }
  }

  void reply_with(const wire::ServiceReply& reply) {
    refused += replies.write(reply) ? 0 : 1;
    ++answered;
  }
};

RpcServer::RpcServer(std::unique_ptr<State> state) : state_(std::move(state)) {}
RpcServer::~RpcServer() {
  // A reader that nobody takes from would fill, and hold up those who ask.
  state_->participant->close(state_->requests);
  state_->participant->close(state_->replies);
  if (state_->leads) {
    state_->participant->close(state_->events);
  }
}

std::expected<std::unique_ptr<RpcServer>, std::string> RpcServer::create(
    dds::Participant& participant, Store& store, std::uint32_t shard, std::uint64_t copy) {
  const std::vector<std::string> partition{dds::shard_partition(shard)};
  const std::vector<std::string> asked{copy == 0 ? partition.front()
                                                 : dds::copy_partition(shard, copy)};
  auto requests = participant.reader(dds::kRpcRequests, asked);
  if (!requests) {
    return std::unexpected(std::move(requests.error()));
  }
  auto replies = participant.writer(dds::kRpcReplies, partition.front());
  if (!replies) {
    return std::unexpected(std::move(replies.error()));
  }
  auto state = std::make_unique<State>();
  state->store = &store;
  state->participant = &participant;
  state->leads = copy == 0;
  if (state->leads) {
    auto events = participant.writer(dds::kAccountEvents, partition.front());
    if (!events) {
      return std::unexpected(std::move(events.error()));
    }
    state->events = *events;
  }
  state->requests = std::move(*requests);
  state->replies = *replies;
  return std::unique_ptr<RpcServer>(new RpcServer(std::move(state)));
}

std::size_t RpcServer::poll(std::chrono::milliseconds longest) {
  constexpr std::size_t kAtOnce = 256;
  const auto began = std::chrono::steady_clock::now();
  std::deque<wire::ServiceRequest>& waiting = state_->waiting;
  std::vector<wire::ServiceRequest>& leases = state_->renewals;
  std::size_t taken = 0;
  while (true) {
    // What has come meanwhile, so that the leases among it go together.
    state_->requests.take(
        [&](const wire::ServiceRequest& request) {
          // What is not a copy's to answer, the asker takes to the one that leads.
          if (state_->leads || only_reads(request.body()._d())) {
            waiting.push_back(request);
          }
        },
        kAtOnce - std::min(kAtOnce, waiting.size()));
    const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                 std::chrono::system_clock::now().time_since_epoch())
                                 .count();
    // Leases before all else: whoever does not get one renewed in time stops trading, and what
    // an account's gateway asks for beside its lease it asks for once it has that.
    std::erase_if(waiting, [&](wire::ServiceRequest& request) {
      if (!is_lease(request)) {
        return false;
      }
      if (leases.empty()) {
        state_->renewals_since = std::chrono::steady_clock::now();
      }
      leases.push_back(std::move(request));
      return true;
    });
    if (state_->leases_are_due(std::chrono::steady_clock::now())) {
      for (const wire::ServiceReply& reply : answer_leases(*state_->store, leases, now)) {
        state_->reply_with(reply);
      }
      taken += leases.size();
      // One that is asked for may tell another gateway to let go of it; a renewal tells nobody.
      state_->changes += std::ranges::all_of(leases, is_renewal) ? 0 : 1;
      leases.clear();
    } else if (waiting.empty()) {
      break;
    } else {
      const wire::ServiceRequest request = std::move(waiting.front());
      waiting.pop_front();
      state_->bring_up_to_date(request.body()._d());
      state_->reply_with(answer(*state_->store, request, now, &state_->checker));
      ++taken;
      // A change of an account may have something to tell, as a lease that is asked for has.
      state_->changes += request.body()._d() == wire::RpcKind::ACCOUNT_CHANGE ? 1 : 0;
    }
    if (std::chrono::steady_clock::now() - began >= longest) {
      break;
    }
  }
  return taken;
}

std::size_t RpcServer::publish_events() {
  const auto events =
      state_->store->read([](Database& database) { return unpublished_events(database); });
  if (!events || events->empty()) {
    return 0;
  }
  for (const AccountEventRow& row : *events) {
    wire::AccountEvent event;
    event.kind(static_cast<wire::AccountEventKind>(static_cast<std::uint32_t>(row.kind)));
    event.account_id(static_cast<std::uint64_t>(row.account_id));
    event.other_account_id(static_cast<std::uint64_t>(row.other_account_id));
    event.amount(row.amount);
    event.gateway_id(static_cast<std::uint64_t>(row.gateway_id));
    event.event_seq(static_cast<std::uint64_t>(row.event_seq));
    if (!state_->events.write(event)) {
      ++state_->refused;
      break;
    }
    state_->store->write([row](Database& database) { return mark_published(database, row); });
  }
  // Marked before the next look, so that none is published twice in one life.
  state_->store->flush();
  return events->size();
}

std::uint64_t RpcServer::account_changes() const noexcept { return state_->changes; }

void RpcServer::wake(dds::Waker& waker) {
  state_->participant->wake_on_data(state_->requests, waker);
}

bool RpcServer::wait(std::chrono::milliseconds timeout) { return state_->requests.wait(timeout); }

std::int32_t RpcServer::askers() const { return state_->requests.matched(); }
std::int32_t RpcServer::listeners() const { return state_->replies.matched(); }
std::uint64_t RpcServer::refused_replies() const noexcept { return state_->refused; }
std::uint64_t RpcServer::answered() const noexcept { return state_->answered; }

}  // namespace dse::data

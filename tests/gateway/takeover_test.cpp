#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <random>
#include <string>
#include <vector>

#include "dse/dds/report_rows.hpp"
#include "dse/gateway/sessions.hpp"
#include "stand_ins.hpp"

// An account changes hands while it trades (§ Matching engine, § Data service and § Gateway): its
// orders were another gateway's, fills go on, and the data service is some way behind the engines.
// Whatever the order in which things come about, the gateway that took it has every fill once: its
// cash, its shares and what it has set aside are what the engines' reports make them.

namespace dse::gateway {
namespace {

constexpr std::array<const char*, 2> kSymbols{"QUILO", "NIGHT"};
constexpr std::uint64_t kFormer = 77;

/// Two engines and a data service that follows them, both as slow as the draw has them.
class Exchange {
 public:
  explicit Exchange(std::uint64_t seed) : random_(seed) {
    // What the account did before: some orders of it are open.
    for (int i = 0; i < 12; ++i) {
      trade();
    }
    // The data service was down for a while, perhaps.
    for (std::size_t market = 0; market < 2; ++market) {
      counted_[market] = draw(logs_[market].size() + 1);
    }
    gateway_.sessions.open({.account_id = kAccount, .kind = SessionKind::web}, client_,
                           gateway_.now);
  }

  void run() {
    for (int step = 0; step < 400; ++step) {
      switch (draw(9)) {
        case 0:
        case 1:
          trade();
          break;
        case 2:
          count(draw(2), 1 + draw(4));
          break;
        case 3:
          engines_read();
          break;
        case 4:
          tell(draw(2));
          break;
        case 5:
          data_service_reads();
          break;
        case 6:
          answer();
          break;
        case 7:
          gateway_.now += static_cast<std::int64_t>(draw(20)) * 1'000'000;
          gateway_.sessions.tick(gateway_.now);
          break;
        default:
          if (draw(6) == 0) {
            credit();
          } else if (draw(4) == 0) {
            another_leads();
          }
          break;
      }
    }
    // Everything that is on its way arrives.
    for (int round = 0; round < 200; ++round) {
      engines_read();
      for (std::size_t market = 0; market < 2; ++market) {
        while (tell(market)) {
        }
        count(market, logs_[market].size());
      }
      data_service_reads();
      while (answer()) {
      }
      while (!events_.empty()) {
        gateway_.sessions.on_event(events_.front(), gateway_.now);
        events_.pop_front();
      }
      gateway_.now += 11'000'000;
      gateway_.sessions.tick(gateway_.now);
    }
  }

  void expect_right() const {
    ASSERT_EQ(client_.readies, 1);
    ASSERT_TRUE(client_.ends.empty());
    const AccountRisk* const risk = gateway_.sessions.risk_of(kAccount);
    ASSERT_NE(risk, nullptr);
    const Known all = known({logs_[0].size(), logs_[1].size()});
    EXPECT_EQ(risk->cash(), all.cash);
    Money reserved = 0;
    std::map<std::string, std::int64_t> shares;
    for (const auto& [id, order] : all.open) {
      if (order.side() == wire::Side::BUY) {
        reserved += order.price() * order.leaves_quantity();
      } else {
        shares[order.symbol().c_str()] += order.leaves_quantity();
      }
    }
    EXPECT_EQ(risk->reserved_cash(), reserved);
    for (const char* const symbol : kSymbols) {
      const auto held = all.shares.find(symbol);
      EXPECT_EQ(risk->position(symbol_key(symbol)), held != all.shares.end() ? held->second : 0);
      EXPECT_EQ(risk->reserved_shares(symbol_key(symbol)), shares[symbol]);
    }
    EXPECT_EQ(gateway_.sessions.open_orders(), all.open.size());
  }

 private:
  struct Known {
    Money cash = 0;
    std::map<std::string, std::int64_t> shares;
    std::map<std::uint64_t, wire::ExecutionReport> open;
  };

  std::size_t draw(std::size_t below) {
    return std::uniform_int_distribution<std::size_t>(0, below - 1)(random_);
  }

  /// What the first reports of each market make of the account.
  [[nodiscard]] Known known(std::array<std::size_t, 2> counted) const {
    Known known{.cash = (100'000 * kDollar) + credits_, .shares = {}, .open = {}};
    for (std::size_t market = 0; market < 2; ++market) {
      for (std::size_t i = 0; i < counted[market]; ++i) {
        const wire::ExecutionReport& report = logs_[market][i];
        if (report.exec_type() == ExecType::ORDERS_TAKEN) {
          continue;
        }
        if (report.exec_type() == ExecType::TRADE) {
          const std::int64_t moved =
              report.side() == wire::Side::BUY ? report.last_quantity() : -report.last_quantity();
          known.cash -= moved * report.last_price();
          known.shares[report.symbol().c_str()] += moved;
        }
        if (report.leaves_quantity() > 0) {
          known.open[report.order_id()] = report;
        } else {
          known.open.erase(report.order_id());
        }
      }
    }
    return known;
  }

  /// A market puts out a report about the account: a new order, or a fill or the end of an open
  /// one.
  void trade() {
    const std::size_t market = draw(2);
    std::map<std::uint64_t, wire::ExecutionReport>& open = open_[market];
    wire::ExecutionReport report;
    if (open.empty() || (draw(3) == 0 && owner_[market] == kFormer)) {
      report.market_id(static_cast<std::uint16_t>(market + 1));
      report.account_id(kAccount);
      report.order_id(++last_order_);
      report.client_order_id(1'000 + last_order_);
      report.symbol(kSymbols.at(market));
      report.side(draw(2) == 0 ? wire::Side::BUY : wire::Side::SELL);
      report.price(static_cast<std::int64_t>(20 + draw(10)) * kDollar);
      report.quantity(static_cast<std::int64_t>(1 + draw(100)));
      report.leaves_quantity(report.quantity());
      report.exec_type(ExecType::ORDER_ACCEPTED);
    } else {
      auto order = open.begin();
      std::advance(order, static_cast<std::ptrdiff_t>(draw(open.size())));
      report = order->second;
      if (draw(5) == 0) {
        report.exec_type(ExecType::EXPIRED);
        report.last_quantity(0);
        report.leaves_quantity(0);
      } else {
        const auto filled =
            static_cast<std::int64_t>(1 + draw(static_cast<std::size_t>(report.leaves_quantity())));
        report.exec_type(ExecType::TRADE);
        report.last_quantity(filled);
        report.last_price(report.price());
        report.leaves_quantity(report.leaves_quantity() - filled);
      }
    }
    if (report.leaves_quantity() > 0) {
      open[report.order_id()] = report;
    } else {
      open.erase(report.order_id());
    }
    put_out(market, report);
  }

  void put_out(std::size_t market, wire::ExecutionReport report) {
    report.gateway_id(owner_[market]);
    report.report_seq(logs_[market].size() + 1);
    logs_[market].push_back(report);
    if (owner_[market] == kGateway) {
      told_[market].push_back(report);
    }
  }

  /// The engines read what they were sent.
  void engines_read() {
    for (const wire::OrderRequest& request : gateway_.world.take_orders()) {
      ASSERT_EQ(request.body()._d(), wire::OrderRequestKind::TAKE_ORDERS);
      const std::size_t market = request.market_id() - 1U;
      const bool moves = owner_[market] != kGateway;
      owner_[market] = kGateway;
      wire::ExecutionReport taken;
      taken.market_id(request.market_id());
      taken.account_id(kAccount);
      taken.client_order_id(request.body().take().client_order_id());
      taken.exec_type(ExecType::ORDERS_TAKEN);
      taken.affected_orders(moves ? static_cast<std::uint32_t>(open_[market].size()) : 0U);
      put_out(market, taken);
    }
  }

  /// The gateway is told the next report of a market. False when there is none.
  bool tell(std::size_t market) {
    if (told_[market].empty()) {
      return false;
    }
    const wire::ExecutionReport report = told_[market].front();
    told_[market].pop_front();
    gateway_.sessions.on_report(report);
    return true;
  }

  /// The data service commits some more of a market's reports.
  void count(std::size_t market, std::size_t more) {
    counted_[market] = std::min(counted_[market] + more, logs_[market].size());
  }

  /// The data service that answers is gone, and a copy of it leads that was a little behind: from
  /// here on less is counted than was before, for as long as that one has to catch up.
  void another_leads() {
    for (std::size_t& counted : counted_) {
      counted -= draw(std::min<std::size_t>(counted, 6) + 1);
    }
  }

  /// Cash from outside: committed, and then said.
  void credit() {
    credits_ += 1'000 * kDollar;
    wire::AccountEvent event;
    event.kind(wire::AccountEventKind::ACCOUNT_CREDITED);
    event.account_id(kAccount);
    events_.push_back(event);
  }

  /// The data service answers what it was asked, as of what it has counted now; the answers are on
  /// their way.
  void data_service_reads() {
    for (const wire::ServiceRequest& request : gateway_.world.take_asked()) {
      wire::ServiceReply reply = Gateway::reply_to(request);
      std::vector<wire::Counted> counted(2);
      for (std::size_t market = 0; market < 2; ++market) {
        counted[market].market_id(static_cast<std::uint16_t>(market + 1));
        counted[market].report_seq(counted_[market]);
      }
      const Known now = known(counted_);
      switch (request.body()._d()) {
        case wire::RpcKind::LEASE: {
          wire::LeaseReply lease;
          lease.granted(true);
          lease.holder_gateway_id(kGateway);
          lease.expires_at(gateway_.now + (3'600 * kSecond));
          reply.body().lease(lease);
          break;
        }
        case wire::RpcKind::ACCOUNT_LOAD: {
          wire::AccountPage page;
          page.account_id(kAccount);
          page.cash(now.cash);
          page.counted(counted);
          page.last_page(true);
          // One symbol to a page.
          for (const auto& [symbol, shares] : now.shares) {
            if (symbol <= request.body().account_load().after_symbol().c_str()) {
              continue;
            }
            if (!page.positions().empty()) {
              page.last_page(false);
              break;
            }
            wire::Position position;
            position.symbol(symbol);
            position.quantity(shares);
            page.positions().push_back(position);
          }
          reply.body().account(page);
          break;
        }
        default: {
          wire::OrderStatusPage page;
          page.counted(counted);
          for (const auto& [id, order] : now.open) {
            if (id <= request.body().order_status().cursor()) {
              continue;
            }
            if (page.orders().size() == 2) {
              page.next_cursor(page.orders().back().order_id());
              break;
            }
            dds::put_report(page.orders(), page.more(), order);
          }
          reply.body().order_status(page);
          break;
        }
      }
      answers_.push_back(reply);
    }
  }

  bool answer() {
    if (draw(3) == 0 && !events_.empty()) {
      gateway_.sessions.on_event(events_.front(), gateway_.now);
      events_.pop_front();
      return true;
    }
    if (answers_.empty()) {
      return false;
    }
    gateway_.sessions.on_reply(answers_.front(), gateway_.now);
    answers_.pop_front();
    return true;
  }

  std::mt19937_64 random_;
  Gateway gateway_;
  Client client_;
  /// By market: every report, whose the account's orders are, the open ones, what is on its way to
  /// the gateway, and how many reports the data service counts.
  std::array<std::vector<wire::ExecutionReport>, 2> logs_;
  std::array<std::uint64_t, 2> owner_{kFormer, kFormer};
  std::array<std::map<std::uint64_t, wire::ExecutionReport>, 2> open_;
  std::array<std::deque<wire::ExecutionReport>, 2> told_;
  std::array<std::size_t, 2> counted_{};
  std::deque<wire::ServiceReply> answers_;
  std::deque<wire::AccountEvent> events_;
  Money credits_ = 0;
  std::uint64_t last_order_ = 0;
};

TEST(Takeover, EveryFillIsHadOnceWhateverTheOrderThingsComeIn) {
  for (std::uint64_t seed = 1; seed <= 400 && !::testing::Test::HasFailure(); ++seed) {
    SCOPED_TRACE(seed);
    Exchange exchange(seed);
    exchange.run();
    exchange.expect_right();
  }
}

}  // namespace
}  // namespace dse::gateway

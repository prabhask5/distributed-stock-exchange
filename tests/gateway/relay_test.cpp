#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "dse/gateway/relay.hpp"
#include "dse/gateway/sessions.hpp"
#include "stand_ins.hpp"

// Spec 07, "Any gateway serves any account": several gateways behind one address, and the clients
// of an account on whichever of them the load balancer chose. One gateway has the account; the
// others pass their sessions on to it. Whatever the order in which things come about, and also
// when messages between gateways are lost and gateways die, every client is told of everything
// that happens to its account, once, and sees the cash and the shares it has.

namespace dse::gateway {
namespace {

constexpr std::size_t kGateways = 3;
constexpr std::array<std::uint64_t, 2> kAccounts{1'000'001, 1'000'002};
constexpr Money kCash = 100'000 * kDollar;

/// A client of an account: its session is wherever it was sent last.
struct Person final : SessionSink {
  void ready() override {
    ++readies;
    is_ready = true;
    ready_at = *log_length;
  }
  void report(const wire::ExecutionReport& report) override {
    EXPECT_TRUE(is_ready) << "nothing is told before the session trades";
    if (report.client_order_id() != 0) {
      answered.insert(report.client_order_id());
    }
    if (report.report_seq() != 0) {
      EXPECT_TRUE(seen.insert(report.report_seq()).second)
          << "report " << report.report_seq() << " told twice";
    }
    if (report.leaves_quantity() > 0) {
      open[report.order_id()] = report.leaves_quantity();
    } else if (report.order_id() != 0) {
      open.erase(report.order_id());
    }
  }
  void ended(EndReason reason) override {
    is_open = is_ready = false;
    ++ends[reason];
  }

  const std::size_t* log_length = nullptr;
  std::uint64_t account = 0;
  std::size_t gateway = 0;
  SessionId session = 0;
  bool is_open = false;
  bool is_ready = false;
  int readies = 0;
  std::map<EndReason, int> ends;
  std::uint64_t last_number = 0;
  std::size_t ready_at = 0;
  std::set<std::uint64_t> asked;
  std::set<std::uint64_t> answered;
  std::set<std::uint64_t> seen;
  std::map<std::uint64_t, std::int64_t> open;
};

class Exchange {
 public:
  explicit Exchange(std::uint64_t seed, bool rough) : random_(seed), rough_(rough) {
    for (std::size_t i = 0; i < kGateways; ++i) {
      start(i);
    }
    for (std::size_t i = 0; i < 6; ++i) {
      auto& person = people_.emplace_back(std::make_unique<Person>());
      person->account = kAccounts.at(i % 2);
      person->log_length = &log_length_;
    }
  }

  void run(int steps) {
    for (int step = 0; step < steps; ++step) {
      switch (draw(12)) {
        case 0:
          come();
          break;
        case 1:
          if (draw(12) == 0) {
            leave();
          }
          break;
        case 2:
        case 3:
          ask();
          break;
        case 4:
          trade();
          break;
        case 5:
          engine_reads();
          break;
        case 6:
          tell(draw(kGateways));
          break;
        case 7:
          relay(draw(kGateways), draw(kGateways));
          break;
        case 8:
          data_service_reads(draw(kGateways));
          break;
        case 9:
          answer(draw(kGateways));
          break;
        case 10:
          // Slow enough for leases to run out and gateways to lose patience, or as it is.
          pass(static_cast<std::int64_t>(draw(rough_ ? 60 : 8)) * 1'000'000);
          break;
        default:
          count(draw(4));
          if (rough_ && draw(250) == 0) {
            die(draw(kGateways));
          }
          break;
      }
    }
  }

  /// Everything arrives, and those whose session ended come back.
  void settle() {
    rough_ = false;
    for (int round = 0; round < 400; ++round) {
      for (const auto& person : people_) {
        if (!person->is_open) {
          open(*person);
        }
      }
      for (int turn = 0; turn < 4; ++turn) {
        engine_reads();
        count(log_.size());
        for (std::size_t gateway = 0; gateway < kGateways; ++gateway) {
          while (tell(gateway)) {
          }
          data_service_reads(gateway);
          while (answer(gateway)) {
          }
          for (std::size_t other = 0; other < kGateways; ++other) {
            while (relay(gateway, other)) {
            }
          }
        }
      }
      pass(100'000'000);
    }
  }

  void expect_right() const {
    std::map<std::uint64_t, std::size_t> hosts;
    for (const auto& person : people_) {
      ASSERT_TRUE(person->is_ready)
          << "account " << person->account << " on gateway " << person->gateway;
      const Known all = known(person->account, log_.size());
      const auto standing = at(person->gateway).sessions->standing_of(person->account);
      ASSERT_TRUE(standing.has_value());
      EXPECT_EQ(standing->cash, all.cash);
      Money reserved = 0;
      std::int64_t shares_reserved = 0;
      for (const auto& [id, order] : all.open) {
        reserved += order.side() == wire::Side::BUY ? order.price() * order.leaves_quantity() : 0;
        shares_reserved += order.side() == wire::Side::SELL ? order.leaves_quantity() : 0;
      }
      EXPECT_EQ(standing->reserved_cash, reserved);
      std::int64_t shares = 0;
      std::int64_t set_aside = 0;
      for (const AccountRisk::Position& position : standing->positions) {
        shares += position.quantity;
        set_aside += position.reserved;
      }
      EXPECT_EQ(shares, all.shares);
      EXPECT_EQ(set_aside, shares_reserved);
      // Everything that happened to the account since the client's session was ready.
      for (std::size_t i = person->ready_at; i < log_.size(); ++i) {
        const wire::ExecutionReport& report = log_[i];
        if (report.account_id() == person->account && report.exec_type() == ExecType::TRADE) {
          EXPECT_TRUE(person->seen.contains(report.report_seq()))
              << "report " << report.report_seq() << " of " << log_.size() << " was not told";
        }
      }
      for (const std::uint64_t number : person->asked) {
        EXPECT_TRUE(person->answered.contains(number)) << "request " << number << " has no answer";
      }
      if (at(person->gateway).sessions->risk_of(person->account) != nullptr) {
        ++hosts[person->account];
      }
    }
    // Each account is on one gateway.
    for (const std::uint64_t account : kAccounts) {
      int holding = 0;
      for (std::size_t gateway = 0; gateway < kGateways; ++gateway) {
        holding += at(gateway).sessions->risk_of(account) != nullptr ? 1 : 0;
      }
      EXPECT_EQ(holding, 1) << "account " << account;
    }
  }

  [[nodiscard]] std::size_t passed_on() const {
    std::size_t all = 0;
    for (const auto& gateway : gateways_) {
      all += gateway->sessions->passed_on();
    }
    return all;
  }
  [[nodiscard]] int ended(EndReason reason) const {
    int all = 0;
    for (const auto& person : people_) {
      const auto found = person->ends.find(reason);
      all += found != person->ends.end() ? found->second : 0;
    }
    return all;
  }

 private:
  struct Known {
    Money cash = kCash;
    std::int64_t shares = 1'000;
    std::map<std::uint64_t, wire::ExecutionReport> open;
  };

  /// One gateway: what it sends waits here until the draw lets it arrive.
  struct Node final : Ports {
    explicit Node(Exchange& whole) : exchange(&whole) {}
    bool to_engine(const wire::OrderRequest& request) override {
      exchange->to_engine_.push_back(request);
      return true;
    }
    void to_data_service(const wire::ServiceRequest& request) override { asked.push_back(request); }
    [[nodiscard]] std::optional<SymbolInfo> symbol(SymbolKey /*symbol*/) const override {
      return SymbolInfo{.market_id = 1, .far_band = 55 * kDollar};
    }
    [[nodiscard]] std::vector<std::uint16_t> markets(std::int64_t /*now*/) const override {
      return {1};
    }
    bool to_gateway(const wire::RelayMessage& message) override {
      for (const auto& other : exchange->gateways_) {
        if (other && other->id == message.to_gateway()) {
          // One in many is lost on the way, now and then.
          if (!exchange->rough_ || exchange->draw(60) != 0) {
            other->relayed[id].push_back(message);
          }
          return true;
        }
      }
      return false;
    }

    Exchange* exchange;
    std::uint64_t id = 0;
    std::unique_ptr<Sessions> sessions;
    std::vector<wire::ServiceRequest> asked;
    std::deque<wire::ServiceReply> answers;
    std::deque<wire::AccountEvent> events;
    std::deque<wire::ExecutionReport> told;
    std::map<std::uint64_t, std::deque<wire::RelayMessage>> relayed;
  };

  struct Lease {
    std::uint64_t holder = 0;
    std::int64_t expires_at = 0;
    std::uint64_t wanted_by = 0;
  };

  [[nodiscard]] const Node& at(std::size_t gateway) const { return *gateways_.at(gateway); }

  std::size_t draw(std::size_t below) {
    return std::uniform_int_distribution<std::size_t>(0, below - 1)(random_);
  }

  void start(std::size_t gateway) {
    auto node = std::make_unique<Node>(*this);
    node->id = ++last_gateway_ * 100;
    node->sessions = std::make_unique<Sessions>(
        SessionsOptions{.gateway_id = node->id, .max_orders = 4096}, *node);
    gateways_.at(gateway) = std::move(node);
  }

  /// A gateway is gone at once, with what was on its way to it, and another takes its place.
  void die(std::size_t gateway) {
    if (std::getenv("TRACE") != nullptr) {
      std::printf("dies gw %lu\n", gateways_[gateway]->id);
    }
    for (const auto& person : people_) {
      if (person->is_open && person->gateway == gateway) {
        person->is_open = person->is_ready = false;
      }
    }
    start(gateway);
  }

  // --- people ----------------------------------------------------------------------

  void open(Person& person) {
    person.gateway = draw(kGateways);
    person.is_open = true;
    person.is_ready = false;
    person.asked.clear();
    person.answered.clear();
    person.seen.clear();
    person.open.clear();
    const SessionId session = gateways_[person.gateway]->sessions->open(
        {.account_id = person.account, .kind = SessionKind::web}, person, now_);
    person.session = session;
  }

  void come() {
    Person& person = *people_[draw(people_.size())];
    if (!person.is_open) {
      open(person);
    }
  }

  void leave() {
    Person& person = *people_[draw(people_.size())];
    if (person.is_open) {
      person.is_open = person.is_ready = false;
      gateways_[person.gateway]->sessions->close(person.session, now_);
    }
  }

  void ask() {
    Person& person = *people_[draw(people_.size())];
    if (!person.is_ready) {
      return;
    }
    Sessions& sessions = *gateways_[person.gateway]->sessions;
    const std::uint64_t number = ++person.last_number;
    person.asked.insert(number);
    const std::size_t kind = draw(10);
    if (kind < 6 || person.open.empty()) {
      sessions.submit(person.session,
                      Gateway::order(number, draw(2) == 0 ? wire::Side::BUY : wire::Side::SELL,
                                     static_cast<std::int64_t>(1 + draw(20)),
                                     static_cast<std::int64_t>(20 + draw(10))),
                      now_);
      return;
    }
    // Any open order of the account, by the exchange's id: also one placed on another gateway.
    auto order = person.open.begin();
    std::advance(order, static_cast<std::ptrdiff_t>(draw(person.open.size())));
    if (kind == 9 && draw(4) == 0) {
      wire::OrderMassCancel all;
      all.client_order_id(number);
      all.scope(wire::MassCancelScope::ALL_ORDERS);
      sessions.mass_cancel(person.session, all, now_);
    } else if (kind >= 8) {
      wire::OrderReplace replace;
      replace.client_order_id(number);
      replace.order_id(order->first);
      replace.symbol("QUILO");
      replace.price(static_cast<std::int64_t>(20 + draw(10)) * kDollar);
      replace.quantity(static_cast<std::int64_t>(1 + draw(30)));
      sessions.replace(person.session, replace, now_);
    } else {
      wire::OrderCancel cancel;
      cancel.client_order_id(number);
      cancel.order_id(order->first);
      sessions.cancel(person.session, cancel, now_);
    }
  }

  // --- the engine ------------------------------------------------------------------

  void put_out(wire::ExecutionReport report) {
    report.market_id(1);
    report.gateway_id(owner_[report.account_id()]);
    report.report_seq(log_.size() + 1);
    log_.push_back(report);
    if (std::getenv("TRACE") != nullptr) {
      std::printf(
          "engine seq %d account %d gw %d type %d order %d client %lu original %lu side %d qty %d "
          "leaves %d last %d affected %u\n",
          int(report.report_seq()), int(report.account_id()), int(report.gateway_id()),
          int(report.exec_type()), int(report.order_id()), report.client_order_id(),
          report.original_client_order_id(), int(report.side()), int(report.quantity()),
          int(report.leaves_quantity()), int(report.last_quantity()), report.affected_orders());
    }
    log_length_ = log_.size();
    for (const auto& gateway : gateways_) {
      if (gateway->id == report.gateway_id()) {
        gateway->told.push_back(report);
      }
    }
  }

  wire::ExecutionReport* order_of(std::uint64_t account, std::uint64_t client_order_id) {
    for (auto& [id, order] : book_) {
      if (order.account_id() == account && order.client_order_id() == client_order_id) {
        return &order;
      }
    }
    return nullptr;
  }

  void engine_reads() {
    for (const wire::OrderRequest& request : std::exchange(to_engine_, {})) {
      switch (request.body()._d()) {
        case wire::OrderRequestKind::TAKE_ORDERS: {
          const wire::OrderTake& take = request.body().take();
          const bool moves = owner_[take.account_id()] != request.gateway_id();
          owner_[take.account_id()] = request.gateway_id();
          wire::ExecutionReport taken;
          taken.account_id(take.account_id());
          taken.client_order_id(take.client_order_id());
          taken.exec_type(ExecType::ORDERS_TAKEN);
          taken.affected_orders(moves ? static_cast<std::uint32_t>(std::ranges::count_if(
                                            book_,
                                            [&](const auto& open) {
                                              return open.second.account_id() == take.account_id();
                                            }))
                                      : 0U);
          put_out(taken);
          break;
        }
        case wire::OrderRequestKind::NEW_ORDER: {
          if (owner_[request.body().new_order().account_id()] != request.gateway_id()) {
            break;  // of a gateway that has died since: nobody waits for it
          }
          wire::ExecutionReport order = Gateway::from_engine(request, ExecType::ORDER_ACCEPTED);
          order.order_id(++last_order_);
          book_[order.order_id()] = order;
          put_out(order);
          break;
        }
        case wire::OrderRequestKind::CANCEL_ORDER:
        case wire::OrderRequestKind::REPLACE_ORDER: {
          const bool cancels = request.body()._d() == wire::OrderRequestKind::CANCEL_ORDER;
          const std::uint64_t account = cancels ? request.body().cancel().account_id()
                                                : request.body().replace().account_id();
          const std::uint64_t original = cancels
                                             ? request.body().cancel().original_client_order_id()
                                             : request.body().replace().original_client_order_id();
          const std::uint64_t number = cancels ? request.body().cancel().client_order_id()
                                               : request.body().replace().client_order_id();
          if (owner_[account] != request.gateway_id()) {
            break;
          }
          wire::ExecutionReport* const order = order_of(account, original);
          wire::ExecutionReport report = order != nullptr ? *order : wire::ExecutionReport{};
          report.account_id(account);
          report.client_order_id(number);
          report.original_client_order_id(original);
          report.last_quantity(0);
          const std::int64_t filled = report.quantity() - report.leaves_quantity();
          if (order == nullptr || (!cancels && request.body().replace().quantity() <= filled)) {
            report.exec_type(ExecType::CANCEL_REJECTED);
            report.reject_reason(RejectReason::UNKNOWN_ORDER);
            put_out(report);
            break;
          }
          if (cancels) {
            report.exec_type(ExecType::CANCELED);
            report.leaves_quantity(0);
            book_.erase(report.order_id());
            put_out(report);
            break;
          }
          report.exec_type(ExecType::REPLACED);
          report.price(request.body().replace().price());
          report.quantity(request.body().replace().quantity());
          report.leaves_quantity(report.quantity() - filled);
          put_out(report);
          report.original_client_order_id(0);
          book_[report.order_id()] = report;
          break;
        }
        case wire::OrderRequestKind::MASS_CANCEL: {
          const wire::OrderMassCancel& all = request.body().mass_cancel();
          if (owner_[all.account_id()] != request.gateway_id()) {
            break;
          }
          std::uint32_t affected = 0;
          for (auto order = book_.begin(); order != book_.end();) {
            if (order->second.account_id() != all.account_id()) {
              ++order;
              continue;
            }
            wire::ExecutionReport report = order->second;
            report.exec_type(ExecType::CANCELED);
            report.leaves_quantity(0);
            report.last_quantity(0);
            order = book_.erase(order);
            ++affected;
            put_out(report);
          }
          wire::ExecutionReport done;
          done.account_id(all.account_id());
          done.client_order_id(all.client_order_id());
          done.exec_type(ExecType::MASS_CANCEL_DONE);
          done.affected_orders(affected);
          put_out(done);
          break;
        }
        case wire::OrderRequestKind::ADMIN:
          break;
      }
    }
  }

  /// Someone trades with an open order.
  void trade() {
    if (book_.empty()) {
      return;
    }
    auto order = book_.begin();
    std::advance(order, static_cast<std::ptrdiff_t>(draw(book_.size())));
    wire::ExecutionReport report = order->second;
    const auto filled =
        static_cast<std::int64_t>(1 + draw(static_cast<std::size_t>(report.leaves_quantity())));
    report.exec_type(ExecType::TRADE);
    report.last_quantity(filled);
    report.last_price(report.price());
    report.leaves_quantity(report.leaves_quantity() - filled);
    if (report.leaves_quantity() > 0) {
      order->second = report;
    } else {
      book_.erase(order);
    }
    put_out(report);
  }

  bool tell(std::size_t gateway) {
    Node& node = *gateways_[gateway];
    if (node.told.empty()) {
      return false;
    }
    const wire::ExecutionReport report = node.told.front();
    node.told.pop_front();
    if (std::getenv("TRACE") != nullptr) {
      std::printf("   told gw %lu seq %d\n", node.id, int(report.report_seq()));
    }
    node.sessions->on_report(report);
    return true;
  }

  bool relay(std::size_t from, std::size_t to) {
    if (from == to) {
      return false;
    }
    Node& node = *gateways_[to];
    auto& waiting = node.relayed[gateways_[from]->id];
    if (waiting.empty()) {
      return false;
    }
    const wire::RelayMessage message = waiting.front();
    waiting.pop_front();
    if (std::getenv("TRACE") != nullptr) {
      std::printf(
          "%d relay %lu -> %lu seq %lu session %lu kind %d end %d\n",
          int((now_ - kStart) / 1000000), message.from_gateway(), node.id, message.relay_seq(),
          message.session(), int(message.body()._d()),
          message.body()._d() == wire::RelayKind::SESSION_ENDED ? int(message.body().ended()) : -1);
    }
    node.sessions->on_relay(message, now_);
    return true;
  }

  void pass(std::int64_t time) {
    now_ += time;
    for (const auto& gateway : gateways_) {
      gateway->sessions->tick(now_);
    }
  }

  // --- the data service ------------------------------------------------------------

  void count(std::size_t more) { counted_ = std::min(counted_ + more, log_.size()); }

  [[nodiscard]] Known known(std::uint64_t account, std::size_t counted) const {
    Known known;
    for (std::size_t i = 0; i < counted; ++i) {
      const wire::ExecutionReport& report = log_[i];
      if (report.account_id() != account || report.exec_type() == ExecType::ORDERS_TAKEN ||
          report.exec_type() == ExecType::CANCEL_REJECTED ||
          report.exec_type() == ExecType::MASS_CANCEL_DONE) {
        continue;
      }
      if (report.exec_type() == ExecType::TRADE) {
        const std::int64_t moved =
            report.side() == wire::Side::BUY ? report.last_quantity() : -report.last_quantity();
        known.cash -= moved * report.last_price();
        known.shares += moved;
      }
      if (report.leaves_quantity() > 0) {
        wire::ExecutionReport open = report;
        open.original_client_order_id(0);
        known.open[report.order_id()] = open;
      } else {
        known.open.erase(report.order_id());
      }
    }
    return known;
  }

  wire::LeaseReply lease(const wire::LeaseRequest& request) {
    Lease& held = leases_[request.account_id()];
    const bool live = held.holder != 0 && held.expires_at > now_;
    const bool mine = live && held.holder == request.gateway_id();
    wire::LeaseReply reply;
    if (request.action() == wire::LeaseAction::RELEASE) {
      if (mine) {
        held = {};
      }
      return reply;
    }
    if (live && !mine) {
      if (request.action() == wire::LeaseAction::ACQUIRE &&
          request.instead_of_gateway_id() == held.holder &&
          held.wanted_by != request.gateway_id()) {
        held.wanted_by = request.gateway_id();
        for (const auto& gateway : gateways_) {
          wire::AccountEvent event;
          event.kind(wire::AccountEventKind::LEASE_KICK);
          event.account_id(request.account_id());
          event.gateway_id(held.holder);
          gateway->events.push_back(event);
        }
      }
      reply.holder_gateway_id(held.holder);
      reply.expires_at(held.expires_at);
      return reply;
    }
    if (mine && held.wanted_by != 0) {
      reply.granted(request.action() == wire::LeaseAction::ACQUIRE);
      reply.holder_gateway_id(held.holder);
      reply.expires_at(held.expires_at);
      return reply;
    }
    held = {.holder = request.gateway_id(), .expires_at = now_ + (15 * kSecond), .wanted_by = 0};
    reply.granted(true);
    reply.holder_gateway_id(held.holder);
    reply.expires_at(held.expires_at);
    return reply;
  }

  void data_service_reads(std::size_t gateway) {
    Node& node = *gateways_[gateway];
    for (const wire::ServiceRequest& request : std::exchange(node.asked, {})) {
      wire::ServiceReply reply = Gateway::reply_to(request);
      std::vector<wire::Counted> counted(1);
      counted[0].market_id(1);
      counted[0].report_seq(counted_);
      switch (request.body()._d()) {
        case wire::RpcKind::LEASE:
          reply.body().lease(lease(request.body().lease()));
          break;
        case wire::RpcKind::ACCOUNT_LOAD: {
          const Known now = known(request.body().account_load().account_id(), counted_);
          wire::AccountPage page;
          page.account_id(request.body().account_load().account_id());
          page.cash(now.cash);
          page.counted(counted);
          page.last_page(true);
          wire::Position position;
          position.symbol("QUILO");
          position.quantity(now.shares);
          page.positions({position});
          reply.body().account(page);
          break;
        }
        default: {
          const Known now = known(request.body().order_status().account_id(), counted_);
          wire::OrderStatusPage page;
          page.counted(counted);
          for (const auto& [id, order] : now.open) {
            page.orders().push_back(order);
          }
          reply.body().order_status(page);
          break;
        }
      }
      if (std::getenv("TRACE") != nullptr) {
        std::printf(
            "   answers gw %lu kind %d counted %d granted %d holder %d instead %d\n", node.id,
            int(request.body()._d()), int(counted_),
            request.body()._d() == wire::RpcKind::LEASE ? int(reply.body().lease().granted()) : -1,
            request.body()._d() == wire::RpcKind::LEASE
                ? int(reply.body().lease().holder_gateway_id())
                : -1,
            request.body()._d() == wire::RpcKind::LEASE
                ? int(request.body().lease().instead_of_gateway_id())
                : -1);
      }
      node.answers.push_back(reply);
    }
  }

  bool answer(std::size_t gateway) {
    Node& node = *gateways_[gateway];
    if (!node.events.empty()) {
      node.sessions->on_event(node.events.front(), now_);
      node.events.pop_front();
      return true;
    }
    if (node.answers.empty()) {
      return false;
    }
    node.sessions->on_reply(node.answers.front(), now_);
    node.answers.pop_front();
    return true;
  }

  std::mt19937_64 random_;
  bool rough_;
  std::int64_t now_ = kStart;
  std::uint64_t last_gateway_ = 0;
  std::uint64_t last_order_ = 0;
  std::array<std::unique_ptr<Node>, kGateways> gateways_;
  std::vector<std::unique_ptr<Person>> people_;
  std::vector<wire::OrderRequest> to_engine_;
  std::map<std::uint64_t, wire::ExecutionReport> book_;
  std::map<std::uint64_t, std::uint64_t> owner_;
  std::vector<wire::ExecutionReport> log_;
  std::size_t log_length_ = 0;
  std::size_t counted_ = 0;
  std::map<std::uint64_t, Lease> leases_;
};

/// How many draws: more with `DSE_RELAY_DRAWS`, by hand.
std::uint64_t draws(std::uint64_t usual) {
  const char* const more = std::getenv("DSE_RELAY_DRAWS");
  return more != nullptr ? std::strtoull(more, nullptr, 10) : usual;
}

std::uint64_t first() {
  const char* const one = std::getenv("DSE_RELAY_FIRST");
  return one != nullptr ? std::strtoull(one, nullptr, 10) : 1;
}

TEST(Relay, WhereverItsClientsAreAnAccountIsOneAndEveryClientIsToldOfAllOfIt) {
  std::size_t passed_on = 0;
  for (std::uint64_t seed = first(); seed <= draws(300); ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    Exchange exchange(seed, false);
    exchange.run(std::getenv("STEPS") != nullptr ? std::atoi(std::getenv("STEPS")) : 4000);
    // Nobody is thrown out for coming in on another gateway.
    EXPECT_EQ(exchange.ended(EndReason::kicked), 0);
    exchange.settle();
    exchange.expect_right();
    passed_on += exchange.passed_on();
    if (HasFatalFailure() || HasNonfatalFailure()) {
      return;
    }
  }
  EXPECT_GT(passed_on, 0U);
}

TEST(Relay, WhenGatewaysDieAndMessagesBetweenThemAreLostWhoComesBackFindsItAllRight) {
  int cut = 0;
  for (std::uint64_t seed = first(); seed <= draws(300); ++seed) {
    SCOPED_TRACE("seed " + std::to_string(seed));
    Exchange exchange(seed, true);
    exchange.run(std::getenv("STEPS") != nullptr ? std::atoi(std::getenv("STEPS")) : 6000);
    exchange.settle();
    exchange.expect_right();
    cut += exchange.ended(EndReason::lease_lost);
    if (HasFatalFailure() || HasNonfatalFailure()) {
      return;
    }
  }
  EXPECT_GT(cut, 0);
}

// --- two gateways, step by step --------------------------------------------------

/// Two gateways that hear each other at once; the test answers for the data service.
struct Pair {
  struct Side final : World {
    bool to_gateway(const wire::RelayMessage& message) override {
      if (!reachable) {
        return false;
      }
      to_other.push_back(message);
      return true;
    }
    bool reachable = true;
    std::vector<wire::RelayMessage> to_other;
  };

  Pair() : here({.gateway_id = 501}, here_world), there({.gateway_id = 502}, there_world) {
    here_world.at_work = there_world.at_work = {};
  }

  /// What the two have said to each other arrives, and what they answer to that.
  void talk() {
    while (!here_world.to_other.empty() || !there_world.to_other.empty()) {
      for (const wire::RelayMessage& message : std::exchange(here_world.to_other, {})) {
        there.on_relay(message, now);
      }
      for (const wire::RelayMessage& message : std::exchange(there_world.to_other, {})) {
        here.on_relay(message, now);
      }
    }
  }

  static wire::ServiceReply lease(const wire::ServiceRequest& asked, std::uint64_t holder,
                                  std::int64_t until) {
    wire::ServiceReply reply = Gateway::reply_to(asked);
    wire::LeaseReply given;
    given.granted(holder == asked.body().lease().gateway_id());
    given.holder_gateway_id(holder);
    given.expires_at(until);
    reply.body().lease(given);
    return reply;
  }

  /// The account opens on the first gateway, which has it from now on.
  SessionId open_here(Client& client) {
    const SessionId id = here.open({.account_id = kAccount, .kind = SessionKind::web}, client, now);
    here.on_reply(lease(here_world.take_asked().at(0), 501, now + (15 * kSecond)), now);
    wire::AccountPage page;
    page.account_id(kAccount);
    page.cash(100'000 * kDollar);
    page.last_page(true);
    wire::ServiceReply reply = Gateway::reply_to(here_world.take_asked().at(0));
    reply.body().account(page);
    here.on_reply(reply, now);
    reply = Gateway::reply_to(here_world.take_asked().at(0));
    wire::OrderStatusPage orders;
    reply.body().order_status(orders);
    here.on_reply(reply, now);
    EXPECT_EQ(client.readies, 1);
    return id;
  }

  /// And a client of it comes to the second.
  SessionId open_there(Client& client, SessionKind kind = SessionKind::web,
                       bool cancel_on_disconnect = false) {
    const SessionId id = there.open(
        {.account_id = kAccount, .kind = kind, .cancel_on_disconnect = cancel_on_disconnect},
        client, now);
    there.on_reply(lease(there_world.take_asked().at(0), 501, now + (15 * kSecond)), now);
    talk();
    return id;
  }

  Side here_world;
  Side there_world;
  Sessions here;
  Sessions there;
  std::int64_t now = kStart;
};

TEST(Relay, AClientOnAnotherGatewayTradesThroughTheOneThatHasItsAccount) {
  Pair gateways;
  Client first;
  Client second;
  gateways.open_here(first);
  const SessionId session = gateways.open_there(second);
  EXPECT_EQ(second.readies, 1);
  EXPECT_EQ(gateways.there.passed_on(), 1U);
  EXPECT_EQ(gateways.here.served_for_others(), 1U);
  EXPECT_THAT(gateways.there_world.take_asked(), ::testing::IsEmpty())
      << "the account is not asked away";

  gateways.there.submit(session, Gateway::order(7, wire::Side::BUY, 100, 50), gateways.now);
  EXPECT_THAT(gateways.there_world.take_orders(), ::testing::IsEmpty());
  gateways.talk();
  const auto sent = gateways.here_world.take_orders();
  ASSERT_EQ(sent.size(), 1U) << "the gateway that has the account sends it to the engine";
  gateways.here.on_report(Gateway::from_engine(sent[0], ExecType::ORDER_ACCEPTED));
  gateways.here.tick(gateways.now);
  gateways.talk();
  // The one that asked knows it by its number, the other as an order of its account.
  auto told = second.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 7U);
  told = first.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].client_order_id(), 0U);
  const auto standing = gateways.there.standing_of(kAccount);
  ASSERT_TRUE(standing.has_value());
  EXPECT_EQ(standing->reserved_cash, 5'000 * kDollar);

  // Its client goes: nothing is left of it where it was served.
  gateways.there.close(session, gateways.now);
  gateways.talk();
  gateways.here.tick(gateways.now);
  EXPECT_EQ(gateways.here.served_for_others(), 0U);
  EXPECT_EQ(gateways.there.accounts(), 0U);
  EXPECT_EQ(gateways.here.accounts(), 1U);
}

TEST(Relay, ARequestThatDoesNotReachTheOtherGatewayIsRefused) {
  Pair gateways;
  Client first;
  Client second;
  gateways.open_here(first);
  const SessionId session = gateways.open_there(second);
  gateways.there_world.reachable = false;
  gateways.there.submit(session, Gateway::order(7, wire::Side::BUY, 100, 50), gateways.now);
  const auto told = second.take();
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::REJECTED);
  EXPECT_EQ(told[0].reject_reason(), RejectReason::EXCHANGE_BUSY);
}

TEST(Relay, AGatewayThatStopsLetsTheClientsOfOthersGoAtOnceAndTheirAccounts) {
  Pair gateways;
  Client first;
  Client second;
  const SessionId own = gateways.open_here(first);
  gateways.open_there(second);
  gateways.here.leave(gateways.now);
  gateways.talk();
  EXPECT_THAT(second.ends, ::testing::ElementsAre(EndReason::lease_lost));
  EXPECT_THAT(first.ends, ::testing::IsEmpty()) << "its own are logged out by who serves them";
  gateways.here.close(own, gateways.now);
  const auto asked = gateways.here_world.take_asked();
  ASSERT_EQ(asked.size(), 1U);
  EXPECT_EQ(asked[0].body().lease().action(), wire::LeaseAction::RELEASE);
  // One that still comes to it is sent on to ask who has the account now.
  Client again;
  gateways.open_there(again);
  EXPECT_EQ(again.readies, 0);
  EXPECT_THAT(again.ends, ::testing::IsEmpty());
  EXPECT_EQ(gateways.there_world.take_asked().size(), 1U);
}

TEST(Relay, AClientThatIsCutOffElsewhereHasItsOrdersCancelledIfItAskedForThat) {
  Pair gateways;
  Client first;
  Client second;
  gateways.open_here(first);
  const SessionId session = gateways.open_there(second, SessionKind::fix, true);
  gateways.there.submit(session, Gateway::order(7, wire::Side::BUY, 100, 50), gateways.now);
  gateways.talk();
  const auto sent = gateways.here_world.take_orders();
  gateways.here.on_report(Gateway::from_engine(sent.at(0), ExecType::ORDER_ACCEPTED));
  gateways.talk();
  gateways.there.close(session, gateways.now);
  gateways.talk();
  const auto after = gateways.here_world.take_orders();
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after[0].body()._d(), wire::OrderRequestKind::MASS_CANCEL);
}

TEST(Relay, AGatewayThatHasTheAccountAndDoesNotAnswerIsToldToLetGo) {
  Pair gateways;
  Client first;
  Client second;
  gateways.open_here(first);
  gateways.there.open({.account_id = kAccount}, second, gateways.now);
  gateways.there_world.reachable = false;
  std::uint64_t told = 0;
  for (int half = 0; half < 10 && told == 0; ++half) {
    for (const wire::ServiceRequest& asked : gateways.there_world.take_asked()) {
      told = asked.body().lease().instead_of_gateway_id();
      EXPECT_TRUE(told == 0 || half >= 6) << "it has three seconds to answer";
      gateways.there.on_reply(Pair::lease(asked, 501, gateways.now + (15 * kSecond)), gateways.now);
    }
    gateways.now += kSecond / 2;
    gateways.there.tick(gateways.now);
  }
  EXPECT_EQ(told, 501U);
}

TEST(Relay, ASessionThatOnlyWaitsForTheAccountIsNotPassedOn) {
  Pair gateways;
  Client first;
  Client bot;
  gateways.open_here(first);
  gateways.there.open({.account_id = kAccount, .kind = SessionKind::bot, .only_here = true}, bot,
                      gateways.now);
  for (int half = 0; half < 100; ++half) {
    for (const wire::ServiceRequest& asked : gateways.there_world.take_asked()) {
      EXPECT_EQ(asked.body().lease().instead_of_gateway_id(), 0U);
      gateways.there.on_reply(Pair::lease(asked, 501, gateways.now + (15 * kSecond)), gateways.now);
    }
    gateways.now += kSecond / 2;
    gateways.there.tick(gateways.now);
    gateways.talk();
  }
  EXPECT_THAT(bot.ends, ::testing::IsEmpty()) << "for as long as it takes";
  EXPECT_EQ(gateways.there.passed_on(), 0U);
}

// --- the link --------------------------------------------------------------------

TEST(RelayLinks, AMessageIsActedOnOnceAndOneAfterALostOneIsToldApart) {
  std::vector<wire::RelayMessage> sent;
  RelayLinks from(1, [&](const wire::RelayMessage& message) {
    sent.push_back(message);
    return true;
  });
  RelayLinks to(2, [](const wire::RelayMessage&) { return true; });
  wire::RelayBody body;
  for (int i = 0; i < 4; ++i) {
    EXPECT_TRUE(from.send(2, 9, body, kStart));
  }
  EXPECT_EQ(to.hear(sent[0], kStart), RelayLinks::Heard::next);
  EXPECT_EQ(to.hear(sent[0], kStart), RelayLinks::Heard::nothing);
  EXPECT_EQ(to.hear(sent[2], kStart), RelayLinks::Heard::after_a_gap);
  EXPECT_EQ(to.hear(sent[3], kStart), RelayLinks::Heard::next);
  sent[3].to_gateway(3);
  EXPECT_EQ(to.hear(sent[3], kStart), RelayLinks::Heard::nothing) << "for another gateway";
}

TEST(RelayLinks, AGatewayThatSaysNothingIsGoneAndOneWithNothingToSayIsNot) {
  std::vector<wire::RelayMessage> sent;
  RelayLinks links(1, [&](const wire::RelayMessage& message) {
    sent.push_back(message);
    return true;
  });
  // An hour since there was anything between the two: its time begins now.
  EXPECT_TRUE(links.tick({2}, kStart).empty());
  ASSERT_EQ(sent.size(), 1U);
  EXPECT_EQ(sent[0].body()._d(), wire::RelayKind::RELAY_ALIVE);
  EXPECT_TRUE(links.tick({2}, kStart + (RelayLinks::kSilence / 2)).empty());
  EXPECT_EQ(links.tick({2}, kStart + RelayLinks::kSilence).size(), 1U);
  EXPECT_TRUE(links.tick({2}, kStart + RelayLinks::kSilence).empty()) << "and may come back";
}

}  // namespace
}  // namespace dse::gateway

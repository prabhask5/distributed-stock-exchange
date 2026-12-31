#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <map>
#include <thread>

#include "dds_loopback.hpp"
#include "dse/common/http.hpp"
#include "dse/data/database.hpp"
#include "dse/dds/node.hpp"
#include "dse/dds/topics.hpp"
#include "dse/gateway/connection.hpp"
#include "dse/gateway/fix_messages.hpp"
#include "open_day.hpp"
#include "process.hpp"
#include "support.hpp"

// § Messaging and § Gateway: the gateway's sessions on real Fast DDS against the real
// `dse-matching-engine` and `dse-data-service`. What the session tests say
// with stand-ins is checked here against the programs themselves.

namespace dse::gateway {
namespace {

using dse::test::DdsLoopback;
using dse::test::eventually;
using dse::test::Process;
using ::testing::ElementsAre;
using ::testing::IsEmpty;
using wire::ExecType;

constexpr std::int64_t kPrice = 1'000'000;  // $100.00
constexpr Money kDollar = 10'000;

std::int64_t wall_clock() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

struct Client : SessionSink {
  void ready() override { is_ready = true; }
  void report(const wire::ExecutionReport& report) override { reports.push_back(report); }
  void ended(EndReason reason) override { ends.push_back(reason); }
  std::vector<wire::ExecutionReport> take() { return std::exchange(reports, {}); }

  bool is_ready = false;
  std::vector<wire::ExecutionReport> reports;
  std::vector<EndReason> ends;
};

/// A data service and an engine of one market that trades all day, on a
/// domain of the test's own.
struct Exchange {
  Exchange()
      : discovery_port(dse::test::free_port()),
        data_health(dse::test::free_port()),
        engine_health(dse::test::free_port()) {
    std::filesystem::create_directories(scratch.directory() / "seed");
    std::ofstream(scratch.directory() / "seed" / "exchange.toml") << R"(
[[market]]
id = 1
name = "main"
)" << dse::test::open_all_day() << R"(
[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
)";
    const std::string discovery = "127.0.0.1:" + std::to_string(discovery_port);
    const std::string domain = std::to_string(dse::test::own_domain());
    data_service = std::make_unique<Process>(
        DSE_DATA_SERVICE_BINARY, std::vector<std::string>{},
        std::map<std::string, std::string>{
            {"DSE_DATA_DIR", (scratch.directory() / "data").string()},
            {"DSE_SEED_DIR", (scratch.directory() / "seed").string()},
            {"DSE_DISCOVERY_SERVER", discovery},
            {"DSE_DISCOVERY", discovery},
            {"DSE_DOMAIN_ID", domain},
            {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(data_health)}});
    engine = std::make_unique<Process>(
        DSE_MATCHING_ENGINE_BINARY, std::vector<std::string>{},
        std::map<std::string, std::string>{
            {"DSE_DATA_DIR", (scratch.directory() / "engine").string()},
            {"DSE_DISCOVERY", discovery},
            {"DSE_DOMAIN_ID", domain},
            {"DSE_MAX_ORDERS", "20000"},
            {"DSE_JOURNAL_SEGMENT_RECORDS", "4096"},
            {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(engine_health)}});
    options.discovery = {SocketAddress{.host = "127.0.0.1", .port = discovery_port}};
    options.domain_id = static_cast<std::uint32_t>(std::stoul(domain));
  }

  [[nodiscard]] bool ready() const {
    return eventually(
        [this] {
          return std::ranges::all_of(
              std::array{data_health, engine_health}, [](std::uint16_t port) {
                const auto health = http_get({.host = "127.0.0.1", .port = port}, "/health",
                                             std::chrono::seconds(2));
                return health && health->status == 200;
              });
        },
        std::chrono::seconds(40));
  }

  [[nodiscard]] std::unique_ptr<dds::Participant> join(const std::string& name) const {
    dds::ParticipantOptions mine = options;
    mine.name = name;
    return DdsLoopback::join(std::move(mine));
  }

  /// Gives an account shares, as the books would have them after a credit:
  /// written beside the running service, which reads them when it loads the account.
  void give(std::uint64_t account, const std::string& symbol, std::int64_t quantity) const {
    data::Database database =
        std::move(data::Database::open(scratch.directory() / "data" / "dse.db").value());
    ASSERT_TRUE(database.execute(
        std::format("INSERT INTO adjustments (account_id, time, reason, symbol, quantity)"
                    " VALUES ({0}, 1, 'credit', '{1}', {2});"
                    "INSERT INTO positions (account_id, symbol, quantity) VALUES ({0}, '{1}', {2})",
                    account, symbol, quantity)));
  }

  data::test::Scratch scratch;
  std::uint16_t discovery_port;
  std::uint16_t data_health;
  std::uint16_t engine_health;
  std::unique_ptr<Process> data_service;
  std::unique_ptr<Process> engine;
  dds::ParticipantOptions options;
};

/// One gateway: its participant and its connection, turned by the test.
struct Gateway {
  Gateway(const Exchange& exchange, std::uint64_t id)
      : participant(exchange.join("gateway")),
        connection(
            std::move(Connection::create(*participant, {.sessions = {.gateway_id = id}}).value())) {
  }

  /// Turns the gateway until `done` holds.
  [[nodiscard]] bool until(const std::function<bool()>& done) const {
    return eventually([&] {
      connection->poll(wall_clock());
      return done();
    });
  }

  /// Turns it until `client` has been told `count` reports, and returns them.
  [[nodiscard]] std::vector<wire::ExecutionReport> reports(Client& client,
                                                           std::size_t count) const {
    EXPECT_TRUE(until([&] { return client.reports.size() >= count; }))
        << client.reports.size() << " of " << count << " reports";
    return client.take();
  }

  std::unique_ptr<dds::Participant> participant;
  std::unique_ptr<Connection> connection;
};

wire::OrderNew order(std::uint64_t id, wire::Side side, std::int64_t quantity, std::int64_t price,
                     wire::OrderType type = wire::OrderType::LIMIT) {
  wire::OrderNew made;
  made.client_order_id(id);
  made.symbol("TESTA");
  made.side(side);
  made.type(type);
  made.time_in_force(type == wire::OrderType::LIMIT ? wire::TimeInForce::GOOD_TILL_CANCEL
                                                    : wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  made.price(price);
  made.quantity(quantity);
  return made;
}

/// A helper's desk at the data service: asks until it is answered.
struct Desk {
  explicit Desk(const Exchange& exchange)
      : participant(exchange.join("helper")),
        requests(participant->writer(dds::kRpcRequests, dds::shard_partition(0)).value()),
        replies(
            participant->reader(dds::kRpcReplies, std::array{dds::shard_partition(0)}).value()) {}

  /// The answer to `request`, which is given `key` to be known by.
  [[nodiscard]] wire::ServiceReply ask(wire::ServiceRequest request, std::uint64_t key) {
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(9);
    request.correlation_id(key);
    wire::ServiceReply answer;
    EXPECT_TRUE(eventually([&] {
      EXPECT_TRUE(requests.write(request));
      for (const wire::ServiceReply& reply :
           dse::test::collect(replies, 1, std::chrono::milliseconds(500))) {
        if (reply.correlation_id() == key && reply.status() == wire::RpcStatus::RPC_OK) {
          answer = reply;
          return true;
        }
      }
      return false;
    }));
    return answer;
  }

  /// A new guest account, as the web API will make them.
  [[nodiscard]] std::uint64_t guest(std::uint64_t key) {
    wire::AccountChangeRequest body;
    body.action(wire::AccountAction::CREATE_GUEST);
    body.request_key(key);
    wire::ServiceRequest request;
    request.body().account_change(body);
    return ask(request, key).body().account_change().account_id();
  }

  /// A FIX credential of `account` with `password`; returns its SenderCompID.
  [[nodiscard]] std::string credential(std::uint64_t account, const std::string& password,
                                       std::uint64_t key) {
    wire::CredentialChangeRequest body;
    body.action(wire::CredentialAction::CREATE_FIX_CREDENTIAL);
    body.request_key(key);
    body.account_id(account);
    body.secret(password.c_str());
    body.label("test");
    body.cancel_on_disconnect(true);
    wire::ServiceRequest request;
    request.body().credential_change(body);
    const wire::ServiceReply answer = ask(request, key);
    EXPECT_EQ(answer.body().credentials().credentials().size(), 1U);
    return answer.body().credentials().credentials().empty()
               ? std::string{}
               : std::string{answer.body().credentials().credentials().front().identity().c_str()};
  }

  std::unique_ptr<dds::Participant> participant;
  dds::Writer<wire::ServiceRequest> requests;
  dds::Reader<wire::ServiceReply> replies;
};

TEST(Gateway, SessionsTradeThroughTheRealEngineAndASecondGatewayTakesAnAccountOver) {
  const Exchange exchange;
  ASSERT_TRUE(exchange.ready()) << exchange.engine->standard_error();
  Gateway gateway(exchange, 601);
  ASSERT_TRUE(gateway.until(
      [&] { return gateway.connection->markets() == 1 && gateway.connection->symbols() == 1; }));

  // Two guests, made as the web API will make them; the second is given shares to sell.
  Desk desk(exchange);
  const std::uint64_t buyer_account = desk.guest(1);
  const std::uint64_t seller_account = desk.guest(2);
  exchange.give(seller_account, "TESTA", 500);

  Client buyer;
  Client seller;
  const SessionId buying =
      gateway.connection->sessions().open({.account_id = buyer_account}, buyer, wall_clock());
  const SessionId selling =
      gateway.connection->sessions().open({.account_id = seller_account}, seller, wall_clock());
  ASSERT_TRUE(gateway.until([&] { return buyer.is_ready && seller.is_ready; }));
  const AccountRisk& buyer_risk = *gateway.connection->sessions().risk_of(buyer_account);
  const AccountRisk& seller_risk = *gateway.connection->sessions().risk_of(seller_account);
  EXPECT_EQ(buyer_risk.cash(), 100'000 * kDollar);
  EXPECT_EQ(seller_risk.position(symbol_key("TESTA")), 500);

  // A buy rests.
  gateway.connection->sessions().submit(buying, order(1, wire::Side::BUY, 100, kPrice),
                                        wall_clock());
  auto told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::ORDER_ACCEPTED);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_NE(told[0].order_id(), 0U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 10'000 * kDollar);
  // The gateway's book of the symbol is the engine's: whole from a snapshot, with the order in it.
  const Book* const book = gateway.connection->books().find(symbol_key("TESTA"));
  ASSERT_NE(book, nullptr);
  ASSERT_TRUE(gateway.until([&] { return book->whole && !book->bids.empty(); }));
  EXPECT_THAT(book->bids, ElementsAre(BookLevel{kPrice, 100, 1}));
  EXPECT_THAT(book->asks, IsEmpty());
  EXPECT_EQ(book->phase, wire::Phase::CONTINUOUS);
  EXPECT_GT(book->upper_band, kPrice);

  // A sell of 40 meets it: both are told, and both accounts are what the trade makes them.
  gateway.connection->sessions().submit(selling, order(1, wire::Side::SELL, 40, kPrice),
                                        wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::TRADE);
  EXPECT_EQ(told[0].client_order_id(), 1U);
  EXPECT_EQ(told[0].last_quantity(), 40);
  EXPECT_EQ(told[0].leaves_quantity(), 60);
  ASSERT_TRUE(gateway.until([&] {
    return std::ranges::any_of(seller.reports, [](const wire::ExecutionReport& report) {
      return report.exec_type() == ExecType::TRADE;
    });
  }));
  seller.take();
  EXPECT_EQ(buyer_risk.cash(), 96'000 * kDollar);
  EXPECT_EQ(buyer_risk.position(symbol_key("TESTA")), 40);
  EXPECT_EQ(buyer_risk.reserved_cash(), 6'000 * kDollar);
  EXPECT_EQ(seller_risk.cash(), 104'000 * kDollar);
  EXPECT_EQ(seller_risk.position(symbol_key("TESTA")), 460);
  EXPECT_EQ(seller_risk.reserved_shares(symbol_key("TESTA")), 0);
  EXPECT_EQ(gateway.connection->sessions().open_orders(), 1U);

  // The buy is replaced: what is left of it, at $99.
  wire::OrderReplace replace;
  replace.client_order_id(2);
  replace.original_client_order_id(1);
  replace.symbol("TESTA");
  replace.price(kPrice - 10'000);
  replace.quantity(100);
  gateway.connection->sessions().replace(buying, replace, wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::REPLACED) << static_cast<int>(told[0].reject_reason());
  EXPECT_EQ(told[0].client_order_id(), 2U);
  EXPECT_EQ(told[0].original_client_order_id(), 1U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 5'940 * kDollar);
  EXPECT_TRUE(buyer_risk.consistent());

  // And cancelled under its new number.
  wire::OrderCancel cancel;
  cancel.client_order_id(3);
  cancel.original_client_order_id(2);
  cancel.symbol("TESTA");
  gateway.connection->sessions().cancel(buying, cancel, wall_clock());
  told = gateway.reports(buyer, 1);
  ASSERT_EQ(told.size(), 1U);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCELED) << static_cast<int>(told[0].reject_reason());
  EXPECT_EQ(told[0].client_order_id(), 3U);
  EXPECT_EQ(told[0].original_client_order_id(), 2U);
  EXPECT_EQ(buyer_risk.reserved_cash(), 0);
  EXPECT_EQ(gateway.connection->sessions().open_orders(), 0U);

  // A cancel of what is not there is refused by the gateway itself.
  gateway.connection->sessions().cancel(buying, cancel, wall_clock());
  told = gateway.reports(buyer, 1);
  EXPECT_EQ(told[0].exec_type(), ExecType::CANCEL_REJECTED);
  EXPECT_EQ(told[0].reject_reason(), wire::RejectReason::UNKNOWN_ORDER);

  // An order without a limit is set aside at the upper band, which the trade's statistics gave.
  gateway.connection->sessions().submit(selling, order(2, wire::Side::SELL, 10, kPrice),
                                        wall_clock());
  ASSERT_EQ(gateway.reports(seller, 1).size(), 1U);
  gateway.connection->sessions().submit(
      buying, order(4, wire::Side::BUY, 10, 0, wire::OrderType::MARKET), wall_clock());
  ASSERT_TRUE(gateway.until([&] {
    return std::ranges::any_of(buyer.reports, [](const wire::ExecutionReport& report) {
      return report.exec_type() == ExecType::TRADE && report.leaves_quantity() == 0;
    });
  })) << (buyer.reports.empty() ? -1 : static_cast<int>(buyer.reports[0].reject_reason()));
  buyer.take();
  EXPECT_EQ(buyer_risk.position(symbol_key("TESTA")), 50);
  EXPECT_EQ(buyer_risk.cash(), 95'000 * kDollar);
  EXPECT_EQ(buyer_risk.reserved_cash(), 0);
  EXPECT_TRUE(buyer_risk.consistent());

  // The buyer leaves an order resting, and signs in through another gateway.
  gateway.connection->sessions().submit(buying, order(5, wire::Side::BUY, 5, kPrice - 40'000),
                                        wall_clock());
  ASSERT_EQ(gateway.reports(buyer, 1).size(), 1U);
  Gateway second(exchange, 602);
  ASSERT_TRUE(second.until([&] { return second.connection->symbols() == 1; }));
  Client moved;
  second.connection->sessions().open({.account_id = buyer_account}, moved, wall_clock());
  ASSERT_TRUE(eventually([&] {
    gateway.connection->poll(wall_clock());
    second.connection->poll(wall_clock());
    return moved.is_ready;
  }));
  // The first gateway was told to let go, and did.
  EXPECT_THAT(buyer.ends, ElementsAre(EndReason::kicked));
  EXPECT_EQ(gateway.connection->sessions().risk_of(buyer_account), nullptr);
  EXPECT_THAT(seller.ends, IsEmpty());
  // The second has the account as the trades left it, with its resting order set aside for.
  const AccountRisk& moved_risk = *second.connection->sessions().risk_of(buyer_account);
  EXPECT_EQ(moved_risk.cash(), 95'000 * kDollar);
  EXPECT_EQ(moved_risk.position(symbol_key("TESTA")), 50);
  EXPECT_EQ(moved_risk.reserved_cash(), 480 * kDollar);
  EXPECT_EQ(second.connection->sessions().open_orders(), 1U);
  EXPECT_EQ(gateway.connection->refused_orders(), 0U);

  // The resting order is the second gateway's now: the engine tells it, not the first, when the
  // seller (still at the first gateway) sells two of the five into it at its price, $96.
  moved.take();
  gateway.connection->sessions().submit(selling, order(9, wire::Side::SELL, 2, kPrice - 40'000),
                                        wall_clock());
  ASSERT_TRUE(eventually([&] {
    gateway.connection->poll(wall_clock());
    second.connection->poll(wall_clock());
    return std::ranges::any_of(moved.reports, [](const wire::ExecutionReport& report) {
      return report.exec_type() == ExecType::TRADE;
    });
  })) << "the seller was told "
      << seller.reports.size() << " reports, the last of kind "
      << (seller.reports.empty() ? -1 : static_cast<int>(seller.reports.back().exec_type()))
      << " reason "
      << (seller.reports.empty() ? -1 : static_cast<int>(seller.reports.back().reject_reason()))
      << "; the mover " << moved.reports.size() << "; its stream is at "
      << second.connection->report_stream(1).next << " holding "
      << second.connection->report_stream(1).held;
  const wire::ExecutionReport fill = moved.take().back();
  EXPECT_EQ(fill.last_quantity(), 2);
  EXPECT_EQ(fill.leaves_quantity(), 3);
  EXPECT_EQ(moved_risk.position(symbol_key("TESTA")), 52);
  EXPECT_EQ(moved_risk.reserved_cash(), 288 * kDollar);
  EXPECT_EQ(moved_risk.cash(), 94'808 * kDollar);

  // The second gateway joined a stream that had long begun, and has the same
  // book as the first, which followed it from the start: the buyer's five
  // at $96, and what the trades made of the day.
  const Book* late = nullptr;
  ASSERT_TRUE(eventually([&] {
    gateway.connection->poll(wall_clock());
    second.connection->poll(wall_clock());
    late = second.connection->books().find(symbol_key("TESTA"));
    return late != nullptr && late->whole && late->statistics.volume() == book->statistics.volume();
  }));
  EXPECT_THAT(late->bids, ElementsAre(BookLevel{960'000, 3, 1}));
  EXPECT_EQ(late->bids, book->bids);
  EXPECT_EQ(late->asks, book->asks);
  EXPECT_EQ(late->statistics, book->statistics);
  EXPECT_EQ(late->statistics.last(), kPrice - 40'000);
  EXPECT_GT(late->statistics.volume(), 40);
  // Snapshots went on coming all the while, each of them compared with the book where it could
  // be: the stream and the snapshots never disagreed, and nothing was lost.
  EXPECT_EQ(gateway.connection->books().disagreements(), 0U);
  EXPECT_EQ(second.connection->books().disagreements(), 0U);
  EXPECT_EQ(gateway.connection->book_resyncs(), 0U);
}

/// A FIX client on a blocking socket: it numbers what it says and gives up
/// on hearing after ten seconds.
class FixClient {
 public:
  FixClient(std::uint16_t port, std::string sender)
      : fd_(::socket(AF_INET, SOCK_STREAM, 0)), sender_(std::move(sender)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    connected_ = ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
    const timeval patience{.tv_sec = 10, .tv_usec = 0};
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
  }
  FixClient(const FixClient&) = delete;
  FixClient& operator=(const FixClient&) = delete;
  FixClient(FixClient&&) = delete;
  FixClient& operator=(FixClient&&) = delete;
  ~FixClient() { hang_up(); }

  [[nodiscard]] bool connected() const { return connected_; }
  void hang_up() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  /// Sends a message of `type` with `body`, written with bars for the separators.
  void say(std::string_view type, std::string_view body) {
    std::string inner = std::format("35={}|49={}|56=DSE|34={}|52={}|", type, sender_, ++sequence_,
                                    fix::time_text(wall_clock()).substr(0, 21));
    if (!body.empty()) {
      inner += std::string{body} + "|";
    }
    std::ranges::replace(inner, '|', '\x01');
    std::string text = std::format(
        "8=FIX.4.4\x01"
        "9={}\x01{}",
        inner.size(), inner);
    unsigned sum = 0;
    for (const char c : text) {
      sum += static_cast<unsigned char>(c);
    }
    text += std::format("10={:03}\x01", sum % 256);
    ::send(fd_, text.data(), text.size(), MSG_NOSIGNAL);
  }

  void log_on(const std::string& password) {
    say("A", std::format("98=0|108=30|553={}|554={}", sender_, password));
  }

  /// The next message, its fields by tag; empty at the end of the connection or after ten seconds.
  [[nodiscard]] std::map<int, std::string> hear() {
    for (;;) {
      const std::size_t trailer = buffer_.find(
          "\x01"
          "10=");
      const std::size_t end =
          trailer == std::string::npos ? trailer : buffer_.find('\x01', trailer + 1);
      if (end != std::string::npos) {
        std::map<int, std::string> fields;
        std::string_view rest{buffer_.data(), end};
        while (!rest.empty()) {
          const std::size_t stop = rest.find('\x01');
          const std::string_view field = rest.substr(0, stop);
          const std::size_t equals = field.find('=');
          fields.emplace(std::stoi(std::string{field.substr(0, equals)}),
                         std::string{field.substr(equals + 1)});
          rest = stop == std::string_view::npos ? std::string_view{} : rest.substr(stop + 1);
        }
        buffer_.erase(0, end + 1);
        return fields;
      }
      std::array<char, 4096> bytes{};
      const ssize_t got = ::recv(fd_, bytes.data(), bytes.size(), 0);
      if (got <= 0) {
        return {};
      }
      buffer_.append(bytes.data(), static_cast<std::size_t>(got));
    }
  }

  /// The next message that is not a heartbeat or a test request.
  [[nodiscard]] std::map<int, std::string> told() {
    for (;;) {
      std::map<int, std::string> message = hear();
      if (message.empty() || (message[35] != "0" && message[35] != "1")) {
        return message;
      }
    }
  }

 private:
  int fd_;
  std::string sender_;
  bool connected_ = false;
  int sequence_ = 0;
  std::string buffer_;
};

// § Messaging and § Web API: who is running is known from what each says of itself, and how fast
// each is from two things it said.
TEST(Gateway, HearsWhoIsRunningAndWorksOutHowFastEachIs) {
  const DdsLoopback domain;
  const auto mine = domain.join("gateway");
  const auto connection =
      std::move(Connection::create(*mine, {.sessions = {.gateway_id = 1}}).value());
  const auto other = domain.join("others");
  auto data = std::move(
      dds::NodeAnnouncer::create(*other, wire::NodeKind::NODE_DATA_SERVICE, "data-1").value());
  auto engines = other->writer(dds::kEngineStatus).value();
  constexpr std::int64_t kSecond = 1'000'000'000;
  std::int64_t now = 100 * kSecond;
  const auto engine_says = [&](std::uint64_t put_out,
                               wire::EngineHealth health = wire::EngineHealth::ENGINE_READY) {
    wire::MarketStatus market;
    market.market_id(1);
    market.market_seq(put_out);
    wire::EngineStatus status;
    status.engine_id(77);
    status.protocol_version(wire::PROTOCOL_VERSION);
    status.node_name("engine-a");
    status.health(health);
    status.markets({market});
    EXPECT_TRUE(engines.write(status));
  };
  const auto heard = [&](const std::function<bool(const std::vector<Connection::Node>&)>& what) {
    return eventually([&] {
      connection->poll(now);
      return what(connection->nodes(now));
    });
  };
  data.tick(now, HealthState::Phase::ready, {.messages = 1'000});
  engine_says(5'000);
  ASSERT_TRUE(heard([](const auto& nodes) { return nodes.size() == 2; }));
  auto nodes = connection->nodes(now);
  // Engines first; nothing is known of a rate from one saying.
  EXPECT_EQ(nodes[0].kind, Connection::Node::Kind::engine);
  EXPECT_EQ(nodes[0].name, "engine-a");
  EXPECT_THAT(nodes[0].markets, ElementsAre(1));
  EXPECT_EQ(nodes[0].rate, 0U);
  EXPECT_EQ(nodes[1].kind, Connection::Node::Kind::data_service);
  EXPECT_EQ(nodes[1].name, "data-1");
  EXPECT_EQ(nodes[1].health, Connection::Node::Health::ready);

  // Two seconds later each says how much it has done by now.
  now += 2 * kSecond;
  data.tick(now, HealthState::Phase::degraded, {.messages = 2'000});
  engine_says(5'400);
  ASSERT_TRUE(heard(
      [](const auto& all) { return all.size() == 2 && all[0].rate != 0 && all[1].rate != 0; }));
  nodes = connection->nodes(now);
  EXPECT_EQ(nodes[0].rate, 200U);
  EXPECT_EQ(nodes[1].rate, 500U);
  EXPECT_EQ(nodes[1].health, Connection::Node::Health::degraded);

  // One that starts again does not know at first how much it did before, and then says all of it:
  // that is not what it did in this second.
  using Health = Connection::Node::Health;
  const auto engine_is = [](Health health) {
    return [health](const auto& all) { return !all.empty() && all[0].health == health; };
  };
  now += kSecond;
  engine_says(0, wire::EngineHealth::ENGINE_STARTING);
  ASSERT_TRUE(heard(engine_is(Health::starting)));
  now += kSecond;
  data.tick(now, HealthState::Phase::degraded, {.messages = 2'000});
  engine_says(4'294'967'297);
  ASSERT_TRUE(heard(engine_is(Health::ready)));
  EXPECT_EQ(connection->nodes(now)[0].rate, 0U);

  // One that says nothing for five seconds is not there any more.
  EXPECT_EQ(connection->nodes(now + (5 * kSecond)).size(), 2U);
  EXPECT_THAT(connection->nodes(now + (5 * kSecond) + 1), IsEmpty());
}

// § Messaging: a peer of another release that speaks another version is named, not misunderstood.
TEST(Gateway, KnowsAnEngineThatSpeaksAnotherVersionForAsLongAsItIsThere) {
  const DdsLoopback domain;
  const auto mine = domain.join("gateway");
  const auto connection =
      std::move(Connection::create(*mine, {.sessions = {.gateway_id = 1}}).value());
  const auto other = domain.join("others");
  auto engines = other->writer(dds::kEngineStatus).value();
  constexpr std::int64_t kSecond = 1'000'000'000;
  std::int64_t now = 100 * kSecond;
  const auto engine_says = [&](std::uint32_t version) {
    wire::EngineStatus status;
    status.engine_id(77);
    status.protocol_version(version);
    status.node_name("engine-a");
    status.health(wire::EngineHealth::ENGINE_READY);
    EXPECT_TRUE(engines.write(status));
  };
  const auto stranger = [&] {
    connection->poll(now);
    return connection->stranger(now);
  };
  engine_says(wire::PROTOCOL_VERSION + 1);
  ASSERT_TRUE(eventually([&] { return !stranger().empty(); }));
  EXPECT_EQ(connection->stranger(now),
            std::format("engine engine-a speaks protocol version {}, "
                        "this gateway {}",
                        wire::PROTOCOL_VERSION + 1, wire::PROTOCOL_VERSION));
  // Gone, it is not a trouble any more; and one that was brought up to date is none.
  EXPECT_EQ(connection->stranger(now + (5 * kSecond) + 1), "");
  now += kSecond;
  engine_says(wire::PROTOCOL_VERSION);
  EXPECT_TRUE(eventually([&] { return stranger().empty(); }));
}

TEST(Gateway, FixClientsTradeThroughTheGatewayProcess) {
  const Exchange exchange;
  ASSERT_TRUE(exchange.ready()) << exchange.engine->standard_error();
  const std::uint16_t fix_port = dse::test::free_port();
  const std::uint16_t health_port = dse::test::free_port();
  const Process gateway(
      DSE_FIX_GATEWAY_BINARY, std::vector<std::string>{},
      std::map<std::string, std::string>{
          {"DSE_DISCOVERY", "127.0.0.1:" + std::to_string(exchange.discovery_port)},
          {"DSE_DOMAIN_ID", std::to_string(exchange.options.domain_id)},
          {"DSE_FIX_ADDR", "127.0.0.1:" + std::to_string(fix_port)},
          {"DSE_HTTP_ADDR", "off"},
          // The seller comes back as often as it takes.
          {"DSE_FIX_LOGONS_PER_MINUTE", "1000"},
          {"DSE_HEALTH_ADDR", "127.0.0.1:" + std::to_string(health_port)}});
  // It is ready when it has heard of the market.
  ASSERT_TRUE(eventually(
      [&] {
        const auto health = http_get({.host = "127.0.0.1", .port = health_port}, "/health",
                                     std::chrono::seconds(2));
        return health && health->status == 200;
      },
      std::chrono::seconds(40)))
      << gateway.standard_error();

  Desk desk(exchange);
  const std::uint64_t buyer_account = desk.guest(11);
  const std::uint64_t seller_account = desk.guest(12);
  exchange.give(seller_account, "TESTA", 500);
  const std::string buyer_name = desk.credential(buyer_account, "FAKEPASSWORD-buyer-1", 13);
  const std::string seller_name = desk.credential(seller_account, "FAKEPASSWORD-seller-1", 14);
  ASSERT_FALSE(buyer_name.empty());

  {
    // The wrong password: told so, and the connection is closed.
    FixClient stranger(fix_port, buyer_name);
    ASSERT_TRUE(stranger.connected());
    stranger.log_on("FAKEPASSWORD-not-it-1");
    auto told = stranger.hear();
    EXPECT_EQ(told[35], "5");
    EXPECT_EQ(told[58], "invalid credentials");
    EXPECT_THAT(stranger.hear(), IsEmpty());
  }

  FixClient buyer(fix_port, buyer_name);
  FixClient seller(fix_port, seller_name);
  buyer.log_on("FAKEPASSWORD-buyer-1");
  seller.log_on("FAKEPASSWORD-seller-1");
  auto told = buyer.hear();
  ASSERT_EQ(told[35], "A") << told[58] << gateway.standard_error();
  EXPECT_EQ(told[49], "DSE");
  EXPECT_EQ(told[56], buyer_name);
  ASSERT_EQ(seller.hear()[35], "A");

  // A buy rests; a sell meets 40 of it.
  buyer.say("D", "11=buy-1|55=TESTA|54=1|38=100|40=2|44=100|59=1");
  told = buyer.told();
  ASSERT_EQ(told[35], "8") << told[58];
  EXPECT_EQ(told[150], "0");
  EXPECT_EQ(told[11], "buy-1");
  EXPECT_EQ(told[44], "100.00");
  const std::string order_id = told[37];
  EXPECT_NE(order_id, "NONE");

  seller.say("D", "11=sell-1|55=TESTA|54=2|38=40|40=2|44=100|59=3");
  told = seller.told();
  EXPECT_EQ(told[150], "0") << told[58];
  told = seller.told();
  EXPECT_EQ(told[150], "F");
  EXPECT_EQ(told[39], "2");
  EXPECT_EQ(told[32], "40");
  EXPECT_EQ(told[31], "100.00");
  EXPECT_EQ(told[851], "2") << "it took";
  const std::string trade = told[880];
  told = buyer.told();
  EXPECT_EQ(told[150], "F");
  EXPECT_EQ(told[39], "1");
  EXPECT_EQ(told[11], "buy-1");
  EXPECT_EQ(told[14], "40");
  EXPECT_EQ(told[151], "60");
  EXPECT_EQ(told[6], "100.00");
  EXPECT_EQ(told[851], "1") << "it was resting";
  EXPECT_EQ(told[880], trade) << "one trade, the same number on both sides";

  // What is left is replaced and then cancelled under its new id.
  buyer.say("G", "11=buy-2|41=buy-1|55=TESTA|54=1|38=90|40=2|44=99");
  told = buyer.told();
  EXPECT_EQ(told[150], "5") << told[58];
  EXPECT_EQ(told[11], "buy-2");
  EXPECT_EQ(told[41], "buy-1");
  EXPECT_EQ(told[44], "99.00");
  EXPECT_EQ(told[151], "50");
  buyer.say("F", "11=cancel-1|41=buy-2|55=TESTA|54=1");
  told = buyer.told();
  EXPECT_EQ(told[150], "4") << told[58];
  EXPECT_EQ(told[11], "cancel-1");
  EXPECT_EQ(told[41], "buy-2");
  // More than its cash buys: the gateway's own refusal.
  buyer.say("D", "11=buy-3|55=TESTA|54=1|38=5000|40=2|44=100");
  told = buyer.told();
  EXPECT_EQ(told[150], "8");
  EXPECT_EQ(told[58], "insufficient buying power");
  EXPECT_EQ(told[37], "NONE");

  // A logout is answered and the connection closed.
  buyer.say("5", "");
  EXPECT_EQ(buyer.told()[35], "5");
  EXPECT_THAT(buyer.hear(), IsEmpty());

  // The seller offers every share it has left and goes without a word: its
  // credential says its orders are cancelled then, so the shares can be
  // offered again when it is back.
  seller.say("D", "11=sell-2|55=TESTA|54=2|38=460|40=2|44=120|59=1");
  EXPECT_EQ(seller.told()[150], "0");
  seller.hang_up();
  bool offered_again = false;
  for (int attempt = 0; attempt < 40 && !offered_again; ++attempt) {
    FixClient back(fix_port, seller_name);
    back.log_on("FAKEPASSWORD-seller-1");
    told = back.hear();
    if (told[35] == "A") {
      back.say("D", "11=sell-3|55=TESTA|54=2|38=460|40=2|44=120|59=1");
      told = back.told();
      offered_again = told[150] == "0";
    }
    if (!offered_again) {
      std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
  }
  EXPECT_TRUE(offered_again) << told[58];
}

}  // namespace
}  // namespace dse::gateway

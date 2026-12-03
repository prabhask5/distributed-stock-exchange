// dse-loadgen: orders at a fixed rate through a running exchange, and how
// long each took to be acknowledged (spec 11). Configured like a service
// (DSE_DISCOVERY, DSE_DOMAIN_ID).
//
//   dse-loadgen session <symbol> <price> <orders a second> <seconds>
//       the session API in this process: order -> engine -> report
//   dse-loadgen fix <host:port> <symbol> <price> <orders a second> <seconds>
//       a FIX client of a gateway: D -> gateway -> engine -> gateway -> 8
//   dse-loadgen book <symbol> <price> <orders a second> <seconds>
//       like `session`, with orders that rest: each is a day order at one of ten prices
//       from <price> down, cancelled when ten more have followed it, so that the book
//       changes twice for every order and never holds more than ten of them
//
// Each order is an immediate-or-cancel buy at <price> (dollars, below the
// market: it is accepted, then cancelled, and nothing trades). Orders are
// due at fixed times whatever became of the ones before, and an order's time
// is counted from when it was due, so a stall shows in every order it delays
// (no coordinated omission). Prints `<name> <value> <unit>` lines for
// scripts/check-budgets.py: the median, the 99th percentile, and the rate
// that was kept.

#include <arpa/inet.h>
#include <hdr/hdr_histogram.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <vector>

#include "dse/common/config.hpp"
#include "dse/common/net.hpp"
#include "dse/dds/participant.hpp"
#include "dse/gateway/connection.hpp"
#include "dse/gateway/fix_messages.hpp"
#include "dse/gateway/reasons.hpp"

namespace dse {
namespace {

using Clock = std::chrono::steady_clock;

constexpr std::chrono::seconds kPatience{60};
constexpr char kSoh = '\x01';
constexpr const char* kPassword = "FAKEPASSWORD-loadgen-1";

std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::int64_t nanoseconds(Clock::duration time) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(time).count();
}

int fail(std::string_view text) {
  std::println(stderr, "dse-loadgen: {}", text);
  return 1;
}

struct Plan {
  std::string symbol;
  std::int64_t price = 0;
  std::int64_t rate = 0;
  std::int64_t seconds = 0;
  /// The orders rest and are cancelled later (`book`), so that the book changes.
  bool resting = false;

  [[nodiscard]] std::size_t orders() const { return static_cast<std::size_t>(rate * seconds); }
  /// When order `index` is due after the start.
  [[nodiscard]] Clock::duration due(std::size_t index) const {
    return std::chrono::nanoseconds(static_cast<std::int64_t>(index) * 1'000'000'000 / rate);
  }
};

/// The times the orders took, from when each was due to its acknowledgement.
class Times {
 public:
  Times() { hdr_init(1, 60'000'000'000, 3, &histogram_); }
  Times(const Times&) = delete;
  Times& operator=(const Times&) = delete;
  Times(Times&&) = delete;
  Times& operator=(Times&&) = delete;
  ~Times() { hdr_close(histogram_); }

  /// The first `count` orders are not timed: the warm-up.
  void skip(std::size_t count) { skipped_ = count; }

  /// Order `index` took `time`.
  void took(std::size_t index, Clock::duration time) {
    if (index < skipped_) {
      ++warmed_;
      return;
    }
    hdr_record_value(histogram_, std::max<std::int64_t>(1, nanoseconds(time)));
    if (index == 0) {
      first_ = time;
    }
    if (time > worst_) {
      worst_ = time;
      worst_at_ = index;
    }
  }
  /// Orders answered, timed or not.
  [[nodiscard]] std::int64_t count() const { return histogram_->total_count + warmed_; }

  void print(std::string_view name, const Plan& plan, Clock::duration elapsed) const {
    const auto microseconds = [this](double percentile) {
      return (hdr_value_at_percentile(histogram_, percentile) + 500) / 1000;
    };
    std::println("{}.p50 {} us", name, microseconds(50.0));
    std::println("{}.p99 {} us", name, microseconds(99.0));
    std::println("{}.max {} us", name, (hdr_max(histogram_) + 500) / 1000);
    std::println("{}.rate {} orders/s", name,
                 count() * 1'000'000'000 / std::max<std::int64_t>(1, nanoseconds(elapsed)));
    std::println("{}.asked {} orders/s", name, plan.rate);
    // Where the slowest came: a stall at the start is a different thing from one now and then.
    std::println("{}.first {} us", name, nanoseconds(first_) / 1000);
    std::println("{}.worst_at {} s", name,
                 static_cast<std::int64_t>(worst_at_) / std::max<std::int64_t>(1, plan.rate));
  }

 private:
  hdr_histogram* histogram_ = nullptr;
  std::size_t skipped_ = 0;
  std::int64_t warmed_ = 0;
  Clock::duration first_{};
  Clock::duration worst_{};
  std::size_t worst_at_ = 0;
};

/// What the load generator's one session is told.
struct Told : gateway::SessionSink {
  void ready() override { is_ready = true; }
  void report(const wire::ExecutionReport& report) override {
    if (warming) {
      // The warm-up order's answer: anything about it will do.
      warming = report.exec_type() != wire::ExecType::ORDER_ACCEPTED &&
                report.exec_type() != wire::ExecType::REJECTED;
      return;
    }
    if (report.exec_type() == wire::ExecType::ORDER_ACCEPTED ||
        report.exec_type() == wire::ExecType::REJECTED) {
      const std::size_t index = report.client_order_id() - 1;
      if (index < due_at->size()) {
        times->took(index, Clock::now() - (*due_at)[index]);
      }
      if (report.exec_type() == wire::ExecType::REJECTED) {
        ++refused;
        why = report.reject_reason();
      }
    }
  }
  void ended(gateway::EndReason /*reason*/) override { is_over = true; }

  bool is_ready = false;
  bool is_over = false;
  /// The warm-up order is on its way.
  bool warming = false;
  std::uint64_t refused = 0;
  wire::RejectReason why = wire::RejectReason::NONE;
  Times* times = nullptr;
  const std::vector<Clock::time_point>* due_at = nullptr;
};

/// The answers to this process's own questions to the data service.
struct Answers : gateway::Replies {
  void on_reply(const wire::ServiceReply& reply, std::int64_t /*now*/) override {
    if (reply.status() == wire::RpcStatus::RPC_OK) {
      last = reply;
    }
  }
  std::optional<wire::ServiceReply> last;
};

/// Asks until answered. The key makes asking again the same request.
std::optional<wire::ServiceReply> ask(gateway::Connection& connection, Answers& answers,
                                      const wire::ServiceRequest& request) {
  answers.last.reset();
  const auto deadline = Clock::now() + kPatience;
  auto asked = Clock::time_point{};
  while (!answers.last && Clock::now() < deadline) {
    if (Clock::now() - asked > std::chrono::seconds(1)) {
      connection.ask(request);
      asked = Clock::now();
    }
    connection.poll(unix_now());
  }
  return answers.last;
}

std::optional<std::uint64_t> guest(gateway::Connection& connection, Answers& answers,
                                   std::uint64_t key) {
  wire::AccountChangeRequest body;
  body.action(wire::AccountAction::CREATE_GUEST);
  body.request_key(key);
  wire::ServiceRequest request;
  request.body().account_change(body);
  const auto made = ask(connection, answers, request);
  if (!made || made->body()._d() != wire::RpcKind::ACCOUNT_CHANGE) {
    return std::nullopt;
  }
  return made->body().account_change().account_id();
}

int run_session(gateway::Connection& connection, Answers& answers, const Plan& plan) {
  const auto account = guest(connection, answers, static_cast<std::uint64_t>(unix_now()));
  if (!account) {
    return fail("no account was made");
  }
  Times times;
  // The first second of the run is a warm-up too: timed, it would measure this process's
  // start, not the exchange.
  times.skip(static_cast<std::size_t>(plan.rate));
  std::vector<Clock::time_point> due_at(plan.orders());
  Told told;
  told.times = &times;
  told.due_at = &due_at;
  const gateway::SessionId session = connection.sessions().open(
      {.account_id = *account, .kind = gateway::SessionKind::web}, told, unix_now());
  const auto deadline = Clock::now() + kPatience;
  while (!told.is_ready && Clock::now() < deadline) {
    connection.poll(unix_now());
  }
  if (!told.is_ready) {
    return fail("the account did not load");
  }
  wire::OrderNew order;
  // A warm-up order, untimed: this process is a new participant, and its first order waits for
  // discovery with the engine, which a client of a gateway that is running never does. What it
  // took is said apart (`e2e.<mode>.warmup`).
  {
    wire::OrderNew first;
    first.symbol(plan.symbol.c_str());
    first.side(wire::Side::BUY);
    first.type(wire::OrderType::LIMIT);
    first.time_in_force(wire::TimeInForce::IMMEDIATE_OR_CANCEL);
    first.price(plan.price);
    first.quantity(1);
    first.client_order_id((plan.orders() * 3) + 1);
    const Clock::time_point sent = Clock::now();
    told.warming = true;
    connection.sessions().submit(session, first, unix_now());
    while (told.warming && Clock::now() < deadline) {
      connection.poll(unix_now());
    }
    std::println("{}.warmup {} us", plan.resting ? "e2e.book" : "e2e.session",
                 nanoseconds(Clock::now() - sent) / 1000);
  }
  order.symbol(plan.symbol.c_str());
  order.side(wire::Side::BUY);
  order.type(wire::OrderType::LIMIT);
  order.time_in_force(plan.resting ? wire::TimeInForce::DAY
                                   : wire::TimeInForce::IMMEDIATE_OR_CANCEL);
  order.price(plan.price);
  order.quantity(1);
  constexpr std::size_t kResting = 10;
  constexpr std::int64_t kCent = 100;

  const Clock::time_point start = Clock::now();
  std::size_t next = 0;
  while ((next < plan.orders() || times.count() < static_cast<std::int64_t>(plan.orders())) &&
         !told.is_over && Clock::now() - start < std::chrono::seconds(plan.seconds) + kPatience) {
    while (next < plan.orders() && Clock::now() - start >= plan.due(next)) {
      due_at[next] = start + plan.due(next);
      order.client_order_id(next + 1);
      if (plan.resting) {
        order.price(plan.price - (static_cast<std::int64_t>(next % kResting) * kCent));
      }
      connection.sessions().submit(session, order, unix_now());
      if (plan.resting && next >= kResting) {
        // The one ten back goes: its request has a number no order has.
        wire::OrderCancel cancel;
        cancel.client_order_id(plan.orders() + next + 1);
        cancel.original_client_order_id(next + 1 - kResting);
        cancel.symbol(plan.symbol.c_str());
        connection.sessions().cancel(session, cancel, unix_now());
      }
      ++next;
    }
    connection.poll(unix_now());
  }
  const Clock::duration elapsed = Clock::now() - start;
  times.print(plan.resting ? "e2e.book" : "e2e.session", plan, elapsed);
  std::println("{}.refused {} orders", plan.resting ? "e2e.book" : "e2e.session", told.refused);
  if (told.refused != 0) {
    std::println(stderr, "dse-loadgen: orders were refused: {}", gateway::reason_text(told.why));
  }
  return times.count() == static_cast<std::int64_t>(plan.orders()) && told.refused == 0 ? 0 : 1;
}

// --- FIX ---------------------------------------------------------------------

std::string fix_message(std::string_view type, std::string_view sender, std::uint64_t sequence,
                        std::string_view body) {
  std::string inner = std::format("35={}|49={}|56=DSE|34={}|52={}|{}", type, sender, sequence,
                                  gateway::fix::time_text(unix_now()).substr(0, 21), body);
  for (char& c : inner) {
    c = c == '|' ? kSoh : c;
  }
  std::string text = std::format("8=FIX.4.4{}9={}{}{}", kSoh, inner.size(), kSoh, inner);
  unsigned sum = 0;
  for (const char c : text) {
    sum += static_cast<unsigned char>(c);
  }
  return text + std::format("10={:03}{}", sum % 256, kSoh);
}

/// The value of `tag` in a FIX message, where `tag` is written with its `=` and a separator
/// before it.
std::string_view field(std::string_view message, std::string_view tag) {
  const std::size_t at = message.find(tag);
  if (at == std::string_view::npos) {
    return {};
  }
  const std::size_t from = at + tag.size();
  return message.substr(from, message.find(kSoh, from) - from);
}

int run_fix(gateway::Connection& connection, Answers& answers, const SocketAddress& address,
            const Plan& plan) {
  const auto key = static_cast<std::uint64_t>(unix_now());
  const auto account = guest(connection, answers, key);
  if (!account) {
    return fail("no account was made");
  }
  wire::CredentialChangeRequest credential;
  credential.action(wire::CredentialAction::CREATE_FIX_CREDENTIAL);
  credential.request_key(key + 1);
  credential.account_id(*account);
  credential.secret(kPassword);
  credential.label("loadgen");
  credential.cancel_on_disconnect(true);
  wire::ServiceRequest request;
  request.body().credential_change(credential);
  const auto given = ask(connection, answers, request);
  if (!given || given->body()._d() != wire::RpcKind::CREDENTIAL_CHANGE ||
      given->body().credentials().credentials().empty()) {
    return fail("no credential was made");
  }
  const std::string sender = given->body().credentials().credentials().front().identity().c_str();

  addrinfo hints{};
  hints.ai_socktype = SOCK_STREAM;
  addrinfo* resolved = nullptr;
  if (::getaddrinfo(address.host.c_str(), std::to_string(address.port).c_str(), &hints,
                    &resolved) != 0) {
    return fail("cannot resolve the gateway's address");
  }
  const int fd = ::socket(resolved->ai_family, resolved->ai_socktype, resolved->ai_protocol);
  const bool connected = fd >= 0 && ::connect(fd, resolved->ai_addr, resolved->ai_addrlen) == 0;
  ::freeaddrinfo(resolved);
  if (!connected) {
    return fail("cannot connect to the gateway");
  }
  const int enable = 1;
  ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof enable);

  std::uint64_t sequence = 0;
  std::string received;
  const auto send = [&](std::string_view type, std::string_view body) {
    const std::string message = fix_message(type, sender, ++sequence, body);
    return ::send(fd, message.data(), message.size(), MSG_NOSIGNAL) ==
           static_cast<ssize_t>(message.size());
  };
  /// The next whole message, waiting up to `wait_ms` for it; empty if none came.
  const auto next_message = [&](int wait_ms) -> std::string {
    for (;;) {
      const std::size_t trailer = received.find(std::string{kSoh} + "10=");
      const std::size_t end =
          trailer == std::string::npos ? trailer : received.find(kSoh, trailer + 1);
      if (end != std::string::npos) {
        std::string message = received.substr(0, end + 1);
        received.erase(0, end + 1);
        return message;
      }
      pollfd watched{.fd = fd, .events = POLLIN, .revents = 0};
      if (::poll(&watched, 1, wait_ms) <= 0) {
        return {};
      }
      std::array<char, 65536> bytes{};
      const ssize_t got = ::recv(fd, bytes.data(), bytes.size(), 0);
      if (got <= 0) {
        return {};
      }
      received.append(bytes.data(), static_cast<std::size_t>(got));
    }
  };

  send("A", std::format("98=0|108=30|553={}|554={}|", sender, kPassword));
  const std::string logon = next_message(30'000);
  if (field(logon,
            "\x01"
            "35=") != "A") {
    ::close(fd);
    return fail("the gateway did not take the logon: " + std::string{field(logon,
                                                                           "\x01"
                                                                           "58=")});
  }

  Times times;
  std::vector<Clock::time_point> due_at(plan.orders());
  std::uint64_t refused = 0;
  const std::string order_body = std::format("55={}|54=1|38=1|40=2|44={}|59=3|", plan.symbol,
                                             gateway::fix::price_text(plan.price));
  const Clock::time_point start = Clock::now();
  std::size_t next = 0;
  bool broken = false;
  while ((next < plan.orders() || times.count() < static_cast<std::int64_t>(plan.orders())) &&
         !broken && Clock::now() - start < std::chrono::seconds(plan.seconds) + kPatience) {
    while (next < plan.orders() && Clock::now() - start >= plan.due(next)) {
      due_at[next] = start + plan.due(next);
      broken = !send("D", std::format("11={}|{}", next + 1, order_body)) || broken;
      ++next;
    }
    for (std::string message = next_message(0); !message.empty(); message = next_message(0)) {
      if (field(message,
                "\x01"
                "35=") != "8") {
        broken = broken || field(message,
                                 "\x01"
                                 "35=") == "5";
        continue;
      }
      const std::string_view kind = field(message,
                                          "\x01"
                                          "150=");
      if (kind != "0" && kind != "8") {
        continue;
      }
      std::size_t index = 0;
      const std::string_view id = field(message,
                                        "\x01"
                                        "11=");
      std::from_chars(id.data(), id.data() + id.size(), index);
      if (index >= 1 && index <= due_at.size()) {
        times.took(index - 1, Clock::now() - due_at[index - 1]);
      }
      refused += kind == "8" ? 1 : 0;
    }
  }
  const Clock::duration elapsed = Clock::now() - start;
  send("5", "");
  ::close(fd);
  times.print("e2e.fix", plan, elapsed);
  std::println("e2e.fix.refused {} orders", refused);
  return times.count() == static_cast<std::int64_t>(plan.orders()) && refused == 0 ? 0 : 1;
}

std::optional<std::int64_t> number(std::string_view text) {
  std::int64_t value = 0;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
  return error == std::errc{} && end == text.data() + text.size() && value > 0
             ? std::optional(value)
             : std::nullopt;
}

int run(int argc, char** argv) {
  const std::vector<std::string_view> arguments(argv + 1, argv + argc);
  const bool fix = !arguments.empty() && arguments[0] == "fix";
  const std::size_t first = fix ? 2 : 1;
  const bool book = !arguments.empty() && arguments[0] == "book";
  if (arguments.empty() || (!fix && !book && arguments[0] != "session") ||
      arguments.size() != first + 4) {
    std::println(stderr,
                 "usage: dse-loadgen session <symbol> <price> <orders a second> <seconds>\n"
                 "       dse-loadgen book <symbol> <price> <orders a second> <seconds>\n"
                 "       dse-loadgen fix <host:port> <symbol> <price> <orders a second> "
                 "<seconds>");
    return 2;
  }
  Plan plan;
  plan.symbol = arguments[first];
  const auto dollars = number(arguments[first + 1]);
  const auto rate = number(arguments[first + 2]);
  const auto seconds = number(arguments[first + 3]);
  if (!dollars || !rate || !seconds || plan.symbol.size() > 8) {
    return fail("the symbol, price, rate and time are not what they should be");
  }
  plan.price = *dollars * 10'000;
  plan.rate = *rate;
  plan.seconds = *seconds;
  plan.resting = book;

  const auto loaded = load_config(Component::fix_gateway, process_environment());
  if (!loaded) {
    for (const std::string& error : loaded.error()) {
      std::println(stderr, "dse-loadgen: {}", error);
    }
    return 2;
  }
  const auto participant = dds::Participant::create(dds::ParticipantOptions::from(loaded->config));
  if (!participant) {
    return fail(participant.error());
  }
  // This process is a gateway of its own: no session of it is held to a client's rate.
  gateway::SessionsOptions sessions;
  sessions.gateway_id = static_cast<std::uint64_t>(unix_now());
  sessions.web_rate = {.per_second = 10'000'000, .burst = 10'000'000};
  auto connection = gateway::Connection::create(**participant, {.sessions = sessions});
  if (!connection) {
    return fail(connection.error());
  }
  Answers answers;
  (*connection)->answers_to(&answers);
  const auto deadline = Clock::now() + kPatience;
  while (!(*connection)->listed(gateway::symbol_key(plan.symbol)) && Clock::now() < deadline) {
    (*connection)->poll(unix_now());
  }
  if (!(*connection)->listed(gateway::symbol_key(plan.symbol))) {
    return fail("the exchange does not have the symbol, or is not there");
  }
  if (!fix) {
    return run_session(**connection, answers, plan);
  }
  const auto address = parse_socket_address(arguments[1]);
  if (!address) {
    return fail(address.error());
  }
  return run_fix(**connection, answers, *address, plan);
}

}  // namespace
}  // namespace dse

int main(int argc, char** argv) {
  try {
    return dse::run(argc, argv);
  } catch (const std::exception&) {
    return 1;
  }
}

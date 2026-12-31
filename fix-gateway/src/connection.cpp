#include "dse/gateway/connection.hpp"

#include <algorithm>
#include <deque>
#include <format>
#include <map>
#include <string>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

#include "dse/dds/bundle.hpp"
#include "dse/dds/follower.hpp"
#include "dse/dds/topics.hpp"
#include "dse/gateway/ack_times.hpp"
#include "dse/wire/engine.hpp"
#include "dse/wire/retransmit.hpp"

namespace dse::gateway {

namespace {

/// One market's traffic: orders to its engine, and its reports and market data back.
struct MarketLink {
  std::uint16_t market_id = 0;
  dds::Writer<wire::OrderRequest> orders;
  dds::Bundler<wire::OrderRequestPubSubType> order_bundles;
  dds::Reader<wire::ExecutionReport> reports;
  dds::Reader<wire::MarketDataUpdate> market_data;
  dds::BundleReader<wire::ExecutionReportPubSubType> report_bundles;
  dds::BundleReader<wire::MarketDataUpdatePubSubType> market_data_bundles;
  dds::Reader<wire::BookSnapshot> snapshots;
  dds::Writer<wire::RetransmitRequest> asks;
  dds::Reader<wire::RetransmitReply> answers;
  /// The market-data stream, through its gaps.
  dds::Follower<wire::MarketDataUpdate> stream;
  /// The gateway's own execution reports, likewise.
  dds::Follower<wire::ExecutionReport> report_stream;
  /// The last market-data update the engine says it has put out, and since
  /// when the stream has been short of it.
  std::uint64_t told_last = 0;
  std::int64_t short_since = 0;
  /// When the end of the gateway's reports was last asked for.
  std::int64_t reports_asked_at = 0;
  /// How long the engine took to acknowledge the gateway's last orders.
  AckTimes acks;
};

/// A stream that is still short of what its engine says it has put out after
/// this long has lost its end: nothing later will come to show the gap.
constexpr std::int64_t kTailPatience = 500'000'000;
/// A node that has said nothing for longer is not there any more.
constexpr std::int64_t kHeardWithin = 5'000'000'000;
/// The reference data comes in one go: when no more has come for this long, that was all.
constexpr std::int64_t kReferenceQuiet = 100'000'000;
/// After this long nothing is kept for another gateway.
constexpr std::int64_t kForgetGateway = 60'000'000'000;
/// A copy of the data service that has said nothing for this long is not asked.
constexpr std::int64_t kCopyHeardWithin = 2'500'000'000;
/// A question that changes nothing and has no answer by then is asked again, of the data service
/// that leads, and so many times: who asked gives up after five seconds.
constexpr std::int64_t kReadAgain = 1'000'000'000;
constexpr int kReadsAgain = 4;

/// Whether the question can be asked twice and nothing comes of it but a second answer.
constexpr bool changes_nothing(wire::RpcKind kind) {
  switch (kind) {
    case wire::RpcKind::LEASE:
    case wire::RpcKind::ACCOUNT_CHANGE:
    case wire::RpcKind::CREDENTIAL_CHANGE:
      return false;
    case wire::RpcKind::LAST_PRICES:
    case wire::RpcKind::HISTORY:
    case wire::RpcKind::ORDER_STATUS:
    case wire::RpcKind::ACCOUNT_LOAD:
    case wire::RpcKind::CREDENTIAL_CHECK:
    case wire::RpcKind::LEADERBOARD:
      return true;
  }
  return false;
}
/// Up to wherever a stream has come.
constexpr std::uint64_t kToTheEnd = ~std::uint64_t{0};

}  // namespace

struct Connection::State final : Ports {
  State(dds::Participant& joined, const ConnectionOptions& given)
      : participant(&joined), options(given), sessions(given.sessions, *this) {}

  bool to_engine(const wire::OrderRequest& request) override {
    for (MarketLink& link : links) {
      if (link.market_id == request.market_id()) {
        // What a turn asks goes to the engine at its end (`flush`); one by one to an engine of a
        // release before the bundles, for as long as there is one.
        std::uint64_t not_taken = link.order_bundles.add(request);
        if (link.orders.matched() > link.order_bundles.matched()) {
          not_taken += link.orders.write(request) ? 0 : 1;
        }
        if (not_taken == 0) {
          return true;
        }
        break;
      }
    }
    ++refused;
    return false;
  }

  void flush() {
    for (MarketLink& link : links) {
      refused += link.order_bundles.flush();
    }
  }

  bool to_gateway(const wire::RelayMessage& message) override {
    const auto peer = peers.find(message.to_gateway());
    return peer != peers.end() && peer->second.matched() > 0 && peer->second.write(message);
  }

  /// Another gateway of the exchange: it can be written to a moment after it is first heard of.
  void meet_gateway(std::uint64_t gateway_id) {
    if (gateway_id == options.sessions.gateway_id || peers.contains(gateway_id)) {
      return;
    }
    if (auto writer = participant->writer(dds::kRelay, dds::gateway_partition(gateway_id))) {
      peers.emplace(gateway_id, *writer);
    } else {
      ++refused;
    }
  }

  /// Gateways that have not been heard of for a while are not written to any more.
  void forget_gateways(std::int64_t now) {
    std::erase_if(peers, [&](auto& peer) {
      const auto found = heard.find({Node::Kind::gateway, peer.first});
      if (found != heard.end() && now - found->second.at < kForgetGateway) {
        return false;
      }
      participant->close(peer.second);
      return true;
    });
  }

  // --- the data service, which may be several (§ Data service, "Copies") ---

  /// Hears of a data service: which one leads, and which copies answer what is only read.
  void meet_data_service(const wire::NodeStatus& status, std::int64_t now) {
    const std::uint64_t id = status.node_id();
    if (status.leads()) {
      if (leader != id) {
        // Another one, or the same one started again.
        leader = id;
        ++leaders;
      }
      leader_heard = now;
    } else if (leader == id) {
      leader = 0;
    }
    const auto known_copy = copies.find(id);
    if (status.leads() || status.health() != wire::NodeHealth::NODE_READY) {
      if (known_copy != copies.end()) {
        participant->close(known_copy->second.requests);
        copies.erase(known_copy);
      }
      return;
    }
    if (known_copy != copies.end()) {
      known_copy->second.heard = now;
    } else if (auto writer =
                   participant->writer(dds::kRpcRequests, dds::copy_partition(options.shard, id))) {
      copies.emplace(id, Copy{.requests = *writer, .heard = now});
    }
  }

  /// What is only read is asked of the copies in turn, which leaves the one that leads to its
  /// writing. False when there is none to ask.
  bool ask_a_copy(const wire::ServiceRequest& request, std::int64_t now) {
    const wire::RpcKind kind = request.body()._d();
    if (kind != wire::RpcKind::HISTORY && kind != wire::RpcKind::LEADERBOARD) {
      return false;
    }
    for (std::size_t tries = copies.size(); tries > 0; --tries) {
      auto copy = copies.upper_bound(last_copy);
      copy = copy != copies.end() ? copy : copies.begin();
      last_copy = copy->first;
      if (now - copy->second.heard < kCopyHeardWithin && copy->second.requests.matched() > 0 &&
          copy->second.requests.write(request)) {
        return true;
      }
    }
    return false;
  }

  /// What has not been answered is asked again, of the one that leads: a question can be lost with
  /// the data service it went to. Copies that are gone are let go.
  void mind_copies(std::int64_t now) {
    while (!reads.empty() && now - reads.front().at >= kReadAgain) {
      Asked again = std::move(reads.front());
      reads.pop_front();
      to_data_service(again.request);
      again.at = now;
      if (++again.times < kReadsAgain) {
        reads.push_back(std::move(again));
      }
    }
    // One that changes something is not asked twice of the same data service, which may only be
    // slow. When another leads since, the one it went to is gone, and it has most likely died
    // with it.
    std::erase_if(changes, [&](Asked& change) {
      if (change.leaders != leaders && leader != 0) {
        to_data_service(change.request);
        change.leaders = leaders;
      }
      return now - change.at >= kReadAgain * (kReadsAgain + 1);
    });
    std::erase_if(copies, [&](auto& copy) {
      if (now - copy.second.heard < kForgetGateway) {
        return false;
      }
      participant->close(copy.second.requests);
      return true;
    });
  }

  void to_data_service(const wire::ServiceRequest& request) override {
    // One that is not written is asked again when no answer comes.
    [[maybe_unused]] const bool written = requests.write(request);
  }

  [[nodiscard]] std::optional<SymbolInfo> symbol(SymbolKey key) const override {
    const auto found = known.find(key);
    if (found == known.end()) {
      return std::nullopt;
    }
    // The band as the market data last told it; none yet is 0, and an order
    // that needs one is refused until there is.
    const Book* const book = books.find(key);
    const std::int64_t last = book == nullptr               ? 0
                              : book->statistics.last() > 0 ? book->statistics.last()
                                                            : book->statistics.previous_close();
    return SymbolInfo{.market_id = found->second,
                      .far_band = book != nullptr ? book->upper_band : 0,
                      .last = last,
                      .borrowable = borrowable.contains(key)
                                        ? borrowable.at(key)
                                        : std::numeric_limits<std::int64_t>::max()};
  }

  [[nodiscard]] std::vector<std::uint16_t> markets(std::int64_t now) const override {
    std::vector<std::uint16_t> at_work;
    for (const auto& [key, entry] : heard) {
      if (key.first != Node::Kind::engine || entry.node.health == Node::Health::starting ||
          now - entry.at >= kHeardWithin) {
        continue;
      }
      for (const std::uint16_t market_id : entry.node.markets) {
        // One that this gateway can write to, and once, though its engine was just replaced.
        if (std::ranges::contains(links, market_id, &MarketLink::market_id) &&
            !std::ranges::contains(at_work, market_id)) {
          at_work.push_back(market_id);
        }
      }
    }
    return at_work;
  }

  /// A market the reference data tells of for the first time: its engine is written to and read.
  void meet(std::uint16_t market_id) {
    for (const MarketLink& link : links) {
      if (link.market_id == market_id) {
        return;
      }
    }
    const std::vector<std::string> partition{dds::market_partition(market_id)};
    const dds::ContentFilter mine = dds::gateway_filter(options.sessions.gateway_id);
    auto orders = participant->writer(dds::kOrders, partition.front());
    auto order_bundles = participant->writer(dds::kOrderBundles, partition.front());
    auto reports = participant->reader(dds::kExecutionReports, partition, &mine);
    auto market_data = participant->reader(dds::kMarketData, partition);
    auto report_bundles = participant->reader(dds::kExecutionBundles, partition, &mine);
    auto market_data_bundles = participant->reader(dds::kMarketDataBundles, partition);
    auto snapshots = participant->reader(dds::kSnapshots, partition);
    auto asks = participant->writer(dds::kRetransmitRequests, partition.front());
    auto answers = participant->reader(dds::kRetransmitReplies, partition);
    if (!orders || !order_bundles || !reports || !market_data || !report_bundles ||
        !market_data_bundles || !snapshots || !asks || !answers) {
      ++refused;
      return;
    }
    links.push_back({.market_id = market_id,
                     .orders = *orders,
                     .order_bundles = {},
                     .reports = std::move(*reports),
                     .market_data = std::move(*market_data),
                     .report_bundles = dds::BundleReader<wire::ExecutionReportPubSubType>(
                         std::move(*report_bundles)),
                     .market_data_bundles = dds::BundleReader<wire::MarketDataUpdatePubSubType>(
                         std::move(*market_data_bundles)),
                     .snapshots = std::move(*snapshots),
                     .asks = *asks,
                     .answers = std::move(*answers),
                     .stream = {},
                     .report_stream = {},
                     .acks = {}});
    links.back().order_bundles.writes_to(*order_bundles);
    // A gateway's reports are numbered from 1 for it alone, and its id is new at every start.
    links.back().report_stream.join_at(1);
    watch(links.back());
  }

  /// The waiter is woken by everything the market sends.
  void watch(const MarketLink& link) const {
    if (waker != nullptr) {
      participant->wake_on_data(link.reports, *waker);
      participant->wake_on_data(link.market_data, *waker);
      participant->wake_on_data(link.report_bundles.reader(), *waker);
      participant->wake_on_data(link.market_data_bundles.reader(), *waker);
      participant->wake_on_data(link.snapshots, *waker);
      participant->wake_on_data(link.answers, *waker);
    }
  }

  /// One market's market data: the stream in its order into the books, the
  /// snapshots as they come, and what is missing asked for.
  std::size_t follow(MarketLink& link, std::int64_t now) {
    const auto apply = [this](const wire::MarketDataUpdate& update) { books.update(update); };
    const auto report = [this](const wire::ExecutionReport& told) { sessions.on_report(told); };
    const auto reported = [&](const wire::ExecutionReport& told) {
      if (told.exec_type() == wire::ExecType::ORDER_ACCEPTED) {
        // The number the gateway gave the order is the time it sent it, in microseconds
        // (`Sessions`, `next_id`).
        link.acks.add(now - Sessions::given_at(told.client_order_id()));
      }
      if (told.stream_seq() == 0) {
        // An answer that is in no stream (the engine had no room for the request).
        sessions.on_report(told);
      } else {
        link.report_stream.arrive(told.stream_seq(), told, report);
      }
    };
    const auto updated = [&](const wire::MarketDataUpdate& update) {
      if (!link.stream.joined()) {
        // The stream is joined where it is; the books come from the next snapshots.
        link.stream.join_at(update.stream_seq());
        books.resume(link.market_id, update.stream_seq());
      }
      link.stream.arrive(update.stream_seq(), update, apply);
    };
    // From an engine that bundles what it puts out, or from one of a release before.
    const std::size_t reports = link.report_bundles.take(reported) + link.reports.take(reported);
    std::size_t taken = link.market_data_bundles.take(updated) + link.market_data.take(updated);
    taken += link.answers.take([&](const wire::RetransmitReply& reply) {
      if (reply.requester_id() != options.sessions.gateway_id) {
        return;
      }
      switch (reply.body()._d()) {
        case wire::RetransmitKind::MARKET_DATA_MESSAGE:
          link.stream.arrive(reply.body().update().stream_seq(), reply.body().update(), apply);
          break;
        case wire::RetransmitKind::RANGE_DONE:
          link.stream.done(reply.request_id());
          link.report_stream.done(reply.request_id());
          break;
        case wire::RetransmitKind::OUT_OF_WINDOW:
          // The engine no longer has what was missed, and starts a round of
          // snapshots for the asking: the books are made anew from those, and nothing that came
          // since is put into the old ones.
          link.stream.out_of_window(
              reply.request_id(), reply.body().first_available_seq(),
              [&] {
                ++resyncs;
                books.resume(link.market_id, reply.body().first_available_seq());
              },
              apply);
          // Or reports: then nothing known of any account can be trusted.
          if (link.report_stream.out_of_window(
                  reply.request_id(), reply.body().first_available_seq(), [] {}, report) > 0) {
            ++report_resyncs;
            sessions.reports_lost(now);
          }
          break;
        case wire::RetransmitKind::EXECUTION_REPORT_MESSAGE:
          if (reply.body().report().gateway_id() == options.sessions.gateway_id) {
            link.report_stream.arrive(reply.body().report().stream_seq(), reply.body().report(),
                                      report);
          }
          break;
      }
    });
    taken += link.snapshots.take([&](const wire::BookSnapshot& chunk) {
      if (!link.stream.joined()) {
        // Nothing of the stream has been seen (it was quiet since before the gateway read it):
        // it is joined where the snapshot stands, and the next update leads on from the book.
        link.stream.join_at(chunk.md_stream_seq() + 1);
        books.resume(link.market_id, chunk.md_stream_seq() + 1);
      }
      books.snapshot(chunk);
    });
    // The engine's status says how far the stream has come. What is on its way arrives by
    // itself; what has not after a while is asked for like any other gap.
    std::uint64_t known_last = 0;
    if (link.stream.joined() && link.told_last >= link.stream.next()) {
      link.short_since = link.short_since == 0 ? now : link.short_since;
      known_last = now - link.short_since >= kTailPatience ? link.told_last : 0;
    } else {
      link.short_since = 0;
    }
    if (const auto missing = link.stream.ask(last_ask + 1, now, known_last)) {
      wire::RetransmitRequest request;
      request.protocol_version(wire::PROTOCOL_VERSION);
      request.market_id(link.market_id);
      request.requester_id(options.sessions.gateway_id);
      request.request_id(++last_ask);
      request.stream(wire::StreamKind::MARKET_DATA);
      request.first_seq(missing->first);
      request.last_seq(missing->last);
      // One that is not written is made again when its time is up.
      [[maybe_unused]] const bool written = link.asks.write(request);
    }
    // Nothing says how far the gateway's own reports have come. But when a request has had no
    // answer for a while, the last of them may be what was lost, with nothing after it to show
    // the gap: whatever follows is asked for, before the request is given up.
    std::uint64_t reports_last = 0;
    if (const std::int64_t since = sessions.unanswered_since();
        since != 0 && now - std::max(since, link.reports_asked_at) >= kTailPatience) {
      link.reports_asked_at = now;
      reports_last = kToTheEnd;
    }
    if (const auto missing = link.report_stream.ask(last_ask + 1, now, reports_last)) {
      wire::RetransmitRequest request;
      request.protocol_version(wire::PROTOCOL_VERSION);
      request.market_id(link.market_id);
      request.requester_id(options.sessions.gateway_id);
      request.request_id(++last_ask);
      request.stream(wire::StreamKind::EXECUTION_REPORTS);
      request.gateway_id(options.sessions.gateway_id);
      request.first_seq(missing->first);
      request.last_seq(missing->last);
      [[maybe_unused]] const bool written = link.asks.write(request);
    }
    return taken + reports;
  }

  dds::Participant* participant;
  ConnectionOptions options;
  Sessions sessions;
  dds::Reader<wire::ReferenceRecord> reference;
  dds::Reader<wire::EngineStatus> engines;
  dds::Reader<wire::NodeStatus> node_statuses;
  dds::Writer<wire::GatewayTimes> own_times;
  dds::Reader<wire::GatewayTimes> all_times;
  dds::Reader<wire::FirmFigures> firms;
  dds::Reader<wire::ResultChunk> results;
  dds::Reader<wire::FloorSecond> floor;
  dds::Writer<wire::Headline> news_asked;
  dds::Reader<wire::Headline> news;
  dds::Writer<wire::Said> speak;
  dds::Reader<wire::Said> remarks;
  dds::Reader<wire::Company> companies;
  dds::Reader<wire::RecordSet> records;
  dds::Reader<wire::DayReport> days;
  dds::Reader<wire::WholePause> pauses;
  dds::Reader<wire::Fortune> fortunes;
  dds::Reader<wire::ExchangeDays> exchange_days;
  dds::Reader<wire::MarginCall> margin_calls;
  dds::Writer<wire::RaceRun> say_race;
  dds::Reader<wire::RaceRun> races;
  dds::Writer<wire::Quoting> say_quoting;
  dds::Reader<wire::Quoting> quoting;
  dds::Reader<wire::ClosedFirms> closed_firms;
  /// Shares that are left to borrow, by symbol, as the data service last counted them.
  std::unordered_map<SymbolKey, std::int64_t> borrowable;
  WorldEvents* world_events = nullptr;
  bool met_firms = false;
  FirmEvents* firm_events = nullptr;
  /// The nodes heard of, by kind and id: what each last said, when, and how much it had
  /// done the time before.
  struct Heard {
    Node node;
    std::uint64_t messages = 0;
    std::int64_t at = 0;
  };
  std::map<std::pair<Node::Kind, std::uint64_t>, Heard> heard;

  /// What each gateway, this one too, last said of how long the engines take to answer it.
  struct Times {
    std::vector<wire::AnswerTimes> engines;
    std::int64_t at = 0;
  };
  std::map<std::uint64_t, Times> times;
  std::int64_t times_said_at = 0;

  /// Tells every gateway how long each engine took to acknowledge this one's last orders.
  void say_times(std::int64_t now) {
    constexpr std::int64_t kEvery = 1'000'000'000;
    if (times_said_at != 0 && now - times_said_at < kEvery) {
      return;
    }
    times_said_at = now;
    wire::GatewayTimes said;
    said.gateway_id(options.sessions.gateway_id);
    for (const auto& [key, entry] : heard) {
      if (entry.node.kind != Node::Kind::engine || now - entry.at > kHeardWithin) {
        continue;
      }
      std::vector<std::uint32_t> kept;
      std::uint64_t timed = 0;
      for (const auto& link : links) {
        if (std::ranges::contains(entry.node.markets, link.market_id)) {
          kept.insert(kept.end(), link.acks.kept().begin(), link.acks.kept().end());
          timed += link.acks.timed();
        }
      }
      constexpr std::size_t kMost = 64;
      if (timed == 0 || said.engines().size() == kMost) {
        continue;
      }
      wire::AnswerTimes& of = said.engines().emplace_back();
      of.engine_id(entry.node.id);
      of.p50_us(percentile(kept, 50));
      of.p99_us(percentile(kept, 99));
      of.timed(timed);
    }
    [[maybe_unused]] const bool written = own_times.write(said);
  }

  /// A node has said how much it has done by now: its rate since it last did.
  void hear(Node node, std::uint64_t messages, std::int64_t now) {
    Heard& entry = heard[{node.kind, node.id}];
    constexpr std::int64_t kSecond = 1'000'000'000;
    // One that was only starting had not found out yet how much it did before: what it says next
    // is all of that, and not what it did in a second.
    const bool started = entry.node.health != Node::Health::starting &&
                         std::ranges::equal(entry.node.markets, node.markets);
    if (entry.at != 0 && now > entry.at && messages >= entry.messages && started) {
      // To the nearest message a second.
      const std::int64_t elapsed = now - entry.at;
      node.rate = static_cast<std::uint64_t>(
          ((static_cast<std::int64_t>(messages - entry.messages) * kSecond) + (elapsed / 2)) /
          elapsed);
    } else {
      node.rate = started ? entry.node.rate : 0;
    }
    if (entry.at != 0 && now == entry.at) {
      return;  // heard twice in one turn: nothing to tell a rate by
    }
    entry.node = std::move(node);
    entry.messages = messages;
    entry.at = now;
  }
  dds::Writer<wire::ServiceRequest> requests;
  /// The data service that leads, as it says itself; 0 when none has for a while.
  std::uint64_t leader = 0;
  std::int64_t leader_heard = 0;
  /// How many have led so far: one that was started again counts again.
  std::uint64_t leaders = 0;
  struct Copy {
    dds::Writer<wire::ServiceRequest> requests;
    std::int64_t heard = 0;
  };
  /// The copies that are in step with it, by their numbers, and the one last asked.
  std::map<std::uint64_t, Copy> copies;
  std::uint64_t last_copy = 0;
  /// The questions that change nothing and have no answer yet, the one asked longest ago first.
  struct Asked {
    wire::ServiceRequest request;
    std::int64_t at = 0;
    int times = 0;
    std::uint64_t leaders = 0;
  };
  std::deque<Asked> reads;
  /// And those that change something.
  std::vector<Asked> changes;
  /// The time of the last turn.
  std::int64_t clock = 0;
  dds::Reader<wire::ServiceReply> replies;
  dds::Reader<wire::AccountEvent> events;
  /// What other gateways pass on to this one or answer, and the writers to them.
  dds::Reader<wire::RelayMessage> relayed;
  std::unordered_map<std::uint64_t, dds::Writer<wire::RelayMessage>> peers;
  std::vector<MarketLink> links;
  /// Every symbol of the reference data, and its market.
  std::unordered_map<SymbolKey, std::uint16_t> known;
  std::vector<wire::Instrument> instruments;
  /// When the last word of the reference data came.
  std::int64_t referred_at = 0;
  /// Every market of the reference data, as last told.
  /// The newest revision heard of, by market or symbol.
  std::map<std::pair<std::uint16_t, SymbolKey>, std::uint32_t> revisions;
  std::vector<wire::Market> market_records;
  Books books;
  std::uint64_t last_ask = 0;
  /// Times a market's books had to be made anew because updates were lost for good.
  std::uint64_t resyncs = 0;
  std::uint64_t report_resyncs = 0;
  std::uint64_t refused = 0;
  /// The questions that are not the sessions': their ids have the top bit, the sessions' do not.
  std::uint64_t asked = 0;
  Replies* others = nullptr;
  dds::Waker* waker = nullptr;
};

namespace {
constexpr std::uint64_t kOthers = std::uint64_t{1} << 63;
}  // namespace

Connection::Connection(std::unique_ptr<State> state) : state_(std::move(state)) {}
Connection::~Connection() = default;

std::expected<std::unique_ptr<Connection>, std::string> Connection::create(
    dds::Participant& participant, const ConnectionOptions& options) {
  if (options.sessions.gateway_id == 0) {
    return std::unexpected("a gateway has an id that is not 0");
  }
  auto state = std::make_unique<State>(participant, options);
  const std::vector<std::string> shard{dds::shard_partition(options.shard)};
  auto reference = participant.reader(dds::kReference);
  auto engines = participant.reader(dds::kEngineStatus);
  auto node_statuses = participant.reader(dds::kNodeStatus);
  auto own_times = participant.writer(dds::kGatewayTimes);
  auto all_times = participant.reader(dds::kGatewayTimes);
  auto firms = participant.reader(dds::kFirms);
  auto results = participant.reader(dds::kResults);
  auto floor = participant.reader(dds::kFloor);
  auto news_asked = participant.writer(dds::kNewsAsked);
  auto news = participant.reader(dds::kNews);
  auto say = participant.writer(dds::kSaid);
  auto said = participant.reader(dds::kSaid);
  auto companies = participant.reader(dds::kCompanies);
  auto records = participant.reader(dds::kRecords);
  auto days = participant.reader(dds::kDays);
  auto pauses = participant.reader(dds::kWholePause);
  auto fortunes = participant.reader(dds::kFortunes);
  auto exchange_days = participant.reader(dds::kExchangeDays);
  auto margin_calls = participant.reader(dds::kMarginCalls);
  auto say_race = participant.writer(dds::kRaces);
  auto races = participant.reader(dds::kRaces);
  auto say_quoting = participant.writer(dds::kQuoting);
  auto quoting = participant.reader(dds::kQuoting);
  auto closed_firms = participant.reader(dds::kClosedFirms);
  auto requests = participant.writer(dds::kRpcRequests, shard.front());
  auto replies = participant.reader(dds::kRpcReplies, shard);
  auto events = participant.reader(dds::kAccountEvents, shard);
  const std::vector<std::string> own{dds::gateway_partition(options.sessions.gateway_id)};
  auto relayed = participant.reader(dds::kRelay, own);
  for (const std::string* error : {reference ? nullptr : &reference.error(),
                                   engines ? nullptr : &engines.error(),
                                   requests ? nullptr : &requests.error(),
                                   replies ? nullptr : &replies.error(),
                                   events ? nullptr : &events.error(),
                                   node_statuses ? nullptr : &node_statuses.error(),
                                   relayed ? nullptr : &relayed.error(),
                                   own_times ? nullptr : &own_times.error(),
                                   all_times ? nullptr : &all_times.error(),
                                   firms ? nullptr : &firms.error(),
                                   results ? nullptr : &results.error(),
                                   floor ? nullptr : &floor.error(),
                                   news_asked ? nullptr : &news_asked.error(),
                                   news ? nullptr : &news.error(),
                                   say ? nullptr : &say.error(),
                                   said ? nullptr : &said.error(),
                                   companies ? nullptr : &companies.error(),
                                   records ? nullptr : &records.error(),
                                   days ? nullptr : &days.error(),
                                   pauses ? nullptr : &pauses.error(),
                                   fortunes ? nullptr : &fortunes.error(),
                                   exchange_days ? nullptr : &exchange_days.error(),
                                   margin_calls ? nullptr : &margin_calls.error(),
                                   say_race ? nullptr : &say_race.error(),
                                   races ? nullptr : &races.error(),
                                   say_quoting ? nullptr : &say_quoting.error(),
                                   quoting ? nullptr : &quoting.error(),
                                   closed_firms ? nullptr : &closed_firms.error()}) {
    if (error != nullptr) {
      return std::unexpected(*error);
    }
  }
  state->reference = std::move(*reference);
  state->engines = std::move(*engines);
  state->node_statuses = std::move(*node_statuses);
  state->own_times = *own_times;
  state->all_times = std::move(*all_times);
  state->firms = std::move(*firms);
  state->results = std::move(*results);
  state->floor = std::move(*floor);
  state->news_asked = *news_asked;
  state->news = std::move(*news);
  state->speak = *say;
  state->remarks = std::move(*said);
  state->companies = std::move(*companies);
  state->records = std::move(*records);
  state->days = std::move(*days);
  state->pauses = std::move(*pauses);
  state->fortunes = std::move(*fortunes);
  state->exchange_days = std::move(*exchange_days);
  state->say_race = *say_race;
  state->races = std::move(*races);
  state->say_quoting = *say_quoting;
  state->quoting = std::move(*quoting);
  state->closed_firms = std::move(*closed_firms);
  state->margin_calls = std::move(*margin_calls);
  state->requests = *requests;
  state->replies = std::move(*replies);
  state->events = std::move(*events);
  state->relayed = std::move(*relayed);
  return std::unique_ptr<Connection>(new Connection(std::move(state)));
}

void Connection::wake(dds::Waker& waker) {
  State& state = *state_;
  state.waker = &waker;
  state.participant->wake_on_data(state.reference, waker);
  state.participant->wake_on_data(state.engines, waker);
  state.participant->wake_on_data(state.node_statuses, waker);
  state.participant->wake_on_data(state.replies, waker);
  state.participant->wake_on_data(state.events, waker);
  state.participant->wake_on_data(state.relayed, waker);
  state.participant->wake_on_data(state.news, waker);
  for (const MarketLink& link : state.links) {
    state.watch(link);
  }
}

void Connection::flush() { state_->flush(); }

std::size_t Connection::poll(std::int64_t now) {
  State& state = *state_;
  state.flush();
  state.clock = now;
  std::size_t taken = state.reference.take([&](const wire::ReferenceRecord& record) {
    state.referred_at = now;
    // A copy of the data service may still tell of how it was: the newest counts.
    const bool is_market = record.kind() == wire::ReferenceKind::MARKET_RECORD;
    std::uint32_t& newest = state.revisions[{
        is_market ? record.body().market().market_id() : std::uint16_t{0},
        is_market ? SymbolKey{} : symbol_key(record.body().instrument().symbol().c_str())}];
    if (record.revision() < newest) {
      return;
    }
    newest = record.revision();
    if (is_market) {
      const wire::Market& market = record.body().market();
      state.meet(market.market_id());
      const auto known = std::ranges::find_if(state.market_records, [&](const wire::Market& each) {
        return each.market_id() == market.market_id();
      });
      if (known == state.market_records.end()) {
        state.market_records.push_back(market);
      } else {
        *known = market;
      }
      return;
    }
    const wire::Instrument& instrument = record.body().instrument();
    state.meet(instrument.market_id());
    const SymbolKey key = symbol_key(instrument.symbol().c_str());
    if (instrument.gone()) {
      // It has left the exchange: nobody here knows it any more.
      std::erase_if(state.instruments, [&](const wire::Instrument& listed) {
        return symbol_key(listed.symbol().c_str()) == key;
      });
      state.known.erase(key);
      return;
    }
    if (!state.known.contains(key)) {
      state.instruments.push_back(instrument);
    } else {
      // Told again because it changed.
      for (wire::Instrument& listed : state.instruments) {
        if (symbol_key(listed.symbol().c_str()) == key) {
          listed = instrument;
        }
      }
    }
    state.known[key] = instrument.market_id();
  });
  taken += state.node_statuses.take([&](const wire::NodeStatus& status) {
    if (status.kind() == wire::NodeKind::NODE_GATEWAY) {
      state.meet_gateway(status.node_id());
    } else {
      state.meet_data_service(status, now);
    }
    state.hear(
        {.kind = status.kind() == wire::NodeKind::NODE_GATEWAY ? Node::Kind::gateway
                                                               : Node::Kind::data_service,
         .id = status.node_id(),
         .name = status.node_name().c_str(),
         .health = status.health() == wire::NodeHealth::NODE_READY      ? Node::Health::ready
                   : status.health() == wire::NodeHealth::NODE_DEGRADED ? Node::Health::degraded
                                                                        : Node::Health::starting,
         .rate = 0,
         .markets = {},
         .ack_p50_us = 0,
         .ack_p99_us = 0,
         .fix_sessions = status.fix_sessions(),
         .web_connections = status.web_connections(),
         .leads = status.leads(),
         .protocol_version = status.protocol_version()},
        status.messages(), now);
  });
  taken += state.all_times.take([&](const wire::GatewayTimes& said) {
    state.times[said.gateway_id()] = {.engines = {said.engines().begin(), said.engines().end()},
                                      .at = now};
  });
  // Nothing here wakes the gateway: a page is as well served by the next turn.
  taken += state.firms.take([&](const wire::FirmFigures& figures) {
    state.met_firms = true;
    if (state.firm_events != nullptr) {
      state.firm_events->figures(figures);
    }
  });
  taken += state.results.take([&](const wire::ResultChunk& chunk) {
    if (state.firm_events != nullptr) {
      state.firm_events->results(chunk);
    }
  });
  // A second names the firms by their accounts: whose those are is to be known before it is read.
  if (state.met_firms) {
    taken += state.floor.take([&](const wire::FloorSecond& second) {
      if (state.firm_events != nullptr) {
        state.firm_events->traded(second);
      }
    });
  }
  if (WorldEvents* const world = state.world_events; world != nullptr) {
    // The companies first: a headline is of them.
    taken += state.companies.take([&](const wire::Company& company) {
      if (company.lendable() > 0 || company.lent() > 0) {
        state.borrowable[symbol_key(company.symbol().c_str())] =
            std::max<std::int64_t>(0, company.lendable() - company.lent());
      }
      world->company(company);
    });
    taken += state.races.take([&](const wire::RaceRun& race) { world->race(race); });
    taken += state.quoting.take([&](const wire::Quoting& quoting) { world->quoting(quoting); });
    taken += state.closed_firms.take([&](const wire::ClosedFirms& all) { world->closed(all); });
    taken += state.news.take([&](const wire::Headline& headline) { world->headline(headline); });
    taken += state.remarks.take([&](const wire::Said& each) { world->said(each); });
    taken += state.records.take([&](const wire::RecordSet& record) { world->record(record); });
    taken += state.days.take([&](const wire::DayReport& day) { world->day(day); });
    taken += state.pauses.take([&](const wire::WholePause& pause) { world->whole_pause(pause); });
    taken += state.fortunes.take([&](const wire::Fortune& fortune) { world->fortune(fortune); });
    taken +=
        state.exchange_days.take([&](const wire::ExchangeDays& all) { world->exchange_days(all); });
    taken +=
        state.margin_calls.take([&](const wire::MarginCall& call) { world->margin_call(call); });
  }
  std::erase_if(state.times, [&](const auto& each) { return now - each.second.at > kHeardWithin; });
  state.say_times(now);
  taken += state.engines.take([&](const wire::EngineStatus& status) {
    // What an engine has done is what its markets have put out.
    Node engine{.kind = Node::Kind::engine,
                .id = status.engine_id(),
                .name = status.node_name().c_str(),
                .health = status.health() == wire::EngineHealth::ENGINE_READY ? Node::Health::ready
                          : status.health() == wire::EngineHealth::ENGINE_DEGRADED
                              ? Node::Health::degraded
                              : Node::Health::starting,
                .rate = 0,
                .markets = {},
                .ack_p50_us = 0,
                .ack_p99_us = 0,
                .fix_sessions = 0,
                .web_connections = 0,
                .protocol_version = status.protocol_version()};
    std::uint64_t put_out = 0;
    for (const wire::MarketStatus& market : status.markets()) {
      engine.markets.push_back(market.market_id());
      put_out += market.market_seq();
    }
    state.hear(std::move(engine), put_out, now);
    for (const wire::MarketStatus& market : status.markets()) {
      for (MarketLink& link : state.links) {
        if (link.market_id == market.market_id()) {
          link.told_last = std::max(link.told_last, market.md_stream_seq());
        }
      }
    }
  });
  for (MarketLink& link : state.links) {
    taken += state.follow(link, now);
  }
  taken += state.replies.take([&](const wire::ServiceReply& reply) {
    if (reply.requester_id() == state.options.sessions.gateway_id) {
      const auto answered = [&](const auto& asked) {
        return asked.request.correlation_id() == reply.correlation_id();
      };
      std::erase_if(state.reads, answered);
      std::erase_if(state.changes, answered);
    }
    if ((reply.correlation_id() & kOthers) == 0) {
      state.sessions.on_reply(reply, now);
    } else if (state.others != nullptr &&
               reply.requester_id() == state.options.sessions.gateway_id) {
      state.others->on_reply(reply, now);
    }
  });
  taken += state.events.take(
      [&](const wire::AccountEvent& event) { state.sessions.on_event(event, now); });
  taken += state.relayed.take(
      [&](const wire::RelayMessage& message) { state.sessions.on_relay(message, now); });
  state.sessions.tick(now);
  state.forget_gateways(now);
  state.mind_copies(now);
  return taken;
}

std::uint64_t Connection::ask(wire::ServiceRequest request) {
  State& state = *state_;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.requester_id(state.options.sessions.gateway_id);
  request.correlation_id(kOthers | ++state.asked);
  if (!state.ask_a_copy(request, state.clock)) {
    state.to_data_service(request);
  }
  if (changes_nothing(request.body()._d())) {
    state.reads.push_back({.request = request, .at = state.clock});
  } else {
    state.changes.push_back({.request = request, .at = state.clock, .leaders = state.leaders});
  }
  return request.correlation_id();
}

void Connection::answers_to(Replies* replies) noexcept { state_->others = replies; }

std::uint64_t Connection::id() const noexcept { return state_->options.sessions.gateway_id; }

Sessions& Connection::sessions() noexcept { return state_->sessions; }
std::size_t Connection::markets() const noexcept { return state_->links.size(); }
bool Connection::knows_what_is_listed(std::int64_t now) const noexcept {
  return !state_->instruments.empty() && now - state_->referred_at >= kReferenceQuiet;
}
std::size_t Connection::symbols() const noexcept { return state_->known.size(); }
const Books& Connection::books() const noexcept { return state_->books; }
std::uint64_t Connection::book_resyncs() const noexcept { return state_->resyncs; }
void Connection::book_events(BookEvents* events) noexcept { state_->books.listen(events); }
void Connection::world_events(WorldEvents* events) noexcept { state_->world_events = events; }

void Connection::ask_for(const wire::Headline& headline) {
  if (!state_->news_asked.write(headline)) {
    ++state_->refused;
  }
}

void Connection::tell(const wire::Said& said) {
  [[maybe_unused]] const bool written = state_->speak.write(said);
}

void Connection::tell(const wire::RaceRun& race) {
  [[maybe_unused]] const bool written = state_->say_race.write(race);
}
void Connection::tell(const wire::Quoting& quoting) {
  [[maybe_unused]] const bool written = state_->say_quoting.write(quoting);
}

void Connection::firm_events(FirmEvents* events) noexcept { state_->firm_events = events; }

Connection::Stream Connection::market_data_stream(std::uint16_t market_id) const noexcept {
  for (const MarketLink& link : state_->links) {
    if (link.market_id == market_id) {
      return {.next = link.stream.joined() ? link.stream.next() : 0,
              .repeats = link.stream.repeats(),
              .held = link.stream.held()};
    }
  }
  return {};
}

Connection::Stream Connection::report_stream(std::uint16_t market_id) const noexcept {
  for (const MarketLink& link : state_->links) {
    if (link.market_id == market_id) {
      return {.next = link.report_stream.next(),
              .repeats = link.report_stream.repeats(),
              .held = link.report_stream.held()};
    }
  }
  return {};
}

std::uint64_t Connection::report_resyncs() const noexcept { return state_->report_resyncs; }
std::uint64_t Connection::asked_again() const noexcept { return state_->last_ask; }
bool Connection::listed(SymbolKey symbol) const noexcept { return state_->known.contains(symbol); }
const std::vector<wire::Instrument>& Connection::instruments() const noexcept {
  return state_->instruments;
}
const std::vector<wire::Market>& Connection::market_records() const noexcept {
  return state_->market_records;
}
std::uint64_t Connection::refused_orders() const noexcept { return state_->refused; }

std::vector<Connection::Node> Connection::nodes(std::int64_t now) const {
  std::vector<Node> nodes;
  for (const auto& [key, entry] : state_->heard) {
    if (now - entry.at <= kHeardWithin) {
      nodes.push_back(entry.node);
    }
  }
  // This gateway's own times are among them as it said them, for it hears itself.
  for (Node& engine : nodes) {
    std::uint64_t most = 0;
    for (const auto& [gateway, times] : state_->times) {
      for (const wire::AnswerTimes& of : times.engines) {
        if (of.engine_id() == engine.id && of.timed() > most) {
          most = of.timed();
          engine.ack_p50_us = of.p50_us();
          engine.ack_p99_us = of.p99_us();
        }
      }
    }
  }
  const auto order = [](Node::Kind kind) {
    return kind == Node::Kind::engine ? 0 : kind == Node::Kind::gateway ? 1 : 2;
  };
  std::ranges::sort(nodes, [&](const Node& a, const Node& b) {
    return std::tuple{order(a.kind), a.name, a.id} < std::tuple{order(b.kind), b.name, b.id};
  });
  return nodes;
}

std::uint64_t Connection::data_service(std::int64_t now) const noexcept {
  constexpr std::int64_t kGoneAfter = 2'000'000'000;
  return now - state_->leader_heard < kGoneAfter ? state_->leader : 0;
}

std::size_t Connection::other_gateways() const noexcept { return state_->peers.size(); }

std::string Connection::stranger(std::int64_t now) const {
  for (const auto& [key, entry] : state_->heard) {
    const Node& node = entry.node;
    // Gateways have nothing to say to each other.
    if (node.kind == Node::Kind::gateway || node.protocol_version == wire::PROTOCOL_VERSION ||
        now - entry.at > kHeardWithin) {
      continue;
    }
    return std::format("{} {} speaks protocol version {}, this gateway {}",
                       node.kind == Node::Kind::engine ? "engine" : "data service", node.name,
                       node.protocol_version, wire::PROTOCOL_VERSION);
  }
  return {};
}

}  // namespace dse::gateway

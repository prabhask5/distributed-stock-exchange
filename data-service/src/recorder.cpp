#include "dse/data/recorder.hpp"

#include <algorithm>
#include <format>
#include <map>
#include <utility>

#include "dse/data/ledger.hpp"
#include "dse/dds/bundle.hpp"
#include "dse/dds/sequence.hpp"
#include "dse/dds/topics.hpp"
#include "dse/wire/exec.hpp"
#include "dse/wire/md.hpp"
#include "dse/wire/retransmit.hpp"

namespace dse::data {

namespace {

constexpr std::uint64_t kToTheEnd = ~std::uint64_t{0};

Execution from_wire(const wire::ExecutionReport& report) {
  const auto number = [](auto value) { return static_cast<std::int64_t>(value); };
  Execution e;
  e.market_id = report.market_id();
  e.report_seq = number(report.report_seq());
  e.market_seq = number(report.market_seq());
  e.stream_seq = number(report.stream_seq());
  e.time = report.timestamp();
  e.gateway_id = number(report.gateway_id());
  e.account_id = number(report.account_id());
  e.client_order_id = number(report.client_order_id());
  e.original_client_order_id = number(report.original_client_order_id());
  e.order_id = number(report.order_id());
  e.exec_id = number(report.exec_id());
  e.exec_type = number(report.exec_type());
  e.order_status = number(report.order_status());
  e.reject_reason = number(report.reject_reason());
  e.symbol = report.symbol().c_str();
  e.side = number(report.side());
  e.type = number(report.type());
  e.time_in_force = number(report.time_in_force());
  e.price = report.price();
  e.stop_price = report.stop_price();
  e.quantity = report.quantity();
  e.last_price = report.last_price();
  e.last_quantity = report.last_quantity();
  e.cumulative_quantity = report.cumulative_quantity();
  e.leaves_quantity = report.leaves_quantity();
  e.cumulative_notional = report.cumulative_notional();
  e.trade_id = number(report.trade_id());
  e.aggressor = report.aggressor() ? 1 : 0;
  e.trade_condition = number(report.trade_condition());
  e.affected_orders = report.affected_orders();
  e.fee = report.fee();
  e.display = static_cast<std::int64_t>(report.display());
  e.display_quantity = report.display_quantity();
  return e;
}

/// The ledger on the store's writer connection, made by the first write that needs it.
using SharedLedger = std::shared_ptr<std::unique_ptr<Ledger>>;

std::expected<Ledger*, std::string> ledger_on(const SharedLedger& shared, Database& database) {
  if (*shared == nullptr) {
    auto made = Ledger::on(database);
    if (!made) {
      return std::unexpected(std::move(made.error()));
    }
    *shared = std::make_unique<Ledger>(std::move(*made));
  }
  return shared->get();
}

/// One stream being followed: where it is, what came early, and what has been asked.
template <class Message>
struct Following {
  dds::SequenceTracker tracker;
  std::map<std::uint64_t, Message> held;
  /// The request that is out, if one is; and when the stream last asked.
  std::uint64_t open_request = 0;
  std::uint64_t open_first = 0;
  std::int64_t asked_at = 0;
  bool ever_asked = false;
  /// When the first of the requests went out that nothing has answered; 0 when none is out.
  std::int64_t unanswered_since = 0;
  /// The last answer was as long as they get: there may be more behind it, so the stream asks
  /// again at once.
  bool ask_on = false;
};

}  // namespace

struct Recorder::State {
  struct Market {
    std::uint16_t market_id = 0;
    dds::Reader<wire::ExecutionReport> reports;
    dds::Reader<wire::MarketDataUpdate> market_data;
    dds::BundleReader<wire::ExecutionReportPubSubType> report_bundles;
    dds::BundleReader<wire::MarketDataUpdatePubSubType> market_data_bundles;
    dds::Reader<wire::RetransmitReply> replies;
    dds::Writer<wire::RetransmitRequest> requests;
    Following<wire::ExecutionReport> report_stream;
    Following<wire::MarketDataUpdate> data_stream;
  };

  Store* store = nullptr;
  dds::Participant* participant = nullptr;
  RecorderOptions options;
  std::vector<std::unique_ptr<Market>> markets;
  SharedLedger ledger = std::make_shared<std::unique_ptr<Ledger>>();
  Counters counters;
  std::uint64_t last_request_id = 0;

  void record(const wire::ExecutionReport& report) {
    ++counters.reports;
    if (options.heard) {
      options.heard(report);
    }
    store->write([shared = ledger, execution = from_wire(report)](
                     Database& database) -> std::expected<void, std::string> {
      const auto on = ledger_on(shared, database);
      if (!on) {
        return std::unexpected(on.error());
      }
      return (*on)->apply(execution).transform([](bool) {});
    });
  }

  void record(const wire::MarketDataUpdate& update) {
    ++counters.market_data;
    const std::string symbol = update.symbol().c_str();
    const auto stream_seq = static_cast<std::int64_t>(update.stream_seq());
    if (update.body()._d() == wire::MarketDataKind::TRADE_PRINT) {
      const wire::TradePrint& trade = update.body().trade();
      const Print print{.market_id = update.market_id(),
                        .stream_seq = stream_seq,
                        .trade_id = static_cast<std::int64_t>(trade.trade_id()),
                        .symbol = symbol,
                        .time = update.timestamp(),
                        .price = trade.price(),
                        .quantity = trade.quantity(),
                        .aggressor = static_cast<std::int64_t>(trade.aggressor()),
                        .condition = static_cast<std::int64_t>(trade.condition())};
      store->write(
          [shared = ledger, print](Database& database) -> std::expected<void, std::string> {
            const auto on = ledger_on(shared, database);
            return on ? (*on)->apply(print) : std::unexpected(on.error());
          });
    } else if (update.body()._d() == wire::MarketDataKind::STATISTICS) {
      const wire::Statistics& statistics = update.body().statistics();
      const Prices prices{.market_id = update.market_id(),
                          .stream_seq = stream_seq,
                          .symbol = symbol,
                          .time = update.timestamp(),
                          .last = statistics.last(),
                          .previous_close = statistics.previous_close()};
      store->write(
          [shared = ledger, prices](Database& database) -> std::expected<void, std::string> {
            const auto on = ledger_on(shared, database);
            return on ? (*on)->apply(prices) : std::unexpected(on.error());
          });
    }
    // Levels, phases, indicatives and halts are not kept: gateways follow those themselves.
  }

  /// Asks a market's engine for `first..last` of a stream.
  template <class Message>
  void ask(Market& market, Following<Message>& stream, wire::StreamKind kind, std::uint64_t first,
           std::uint64_t last, std::int64_t now) {
    wire::RetransmitRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.market_id(market.market_id);
    request.requester_id(options.requester_id);
    request.request_id(++last_request_id);
    request.stream(kind);
    request.first_seq(first);
    request.last_seq(last);
    stream.open_request = request.request_id();
    stream.open_first = first;
    stream.ask_on = false;
    stream.asked_at = now;
    stream.ever_asked = true;
    if (stream.unanswered_since == 0) {
      stream.unanswered_since = now;
    }
    ++counters.requests;
    // A request the writer does not take is made again when its time is up.
    [[maybe_unused]] const bool written = market.requests.write(request);
  }

  /// One message of a stream, live or sent again: applied if it is the next,
  /// kept if it is early, dropped if it has been seen.
  template <class Message>
  void arrive(Following<Message>& stream, std::uint64_t seq, const Message& message) {
    const dds::SequenceTracker::Observation seen = stream.tracker.observe(seq);
    if (seen.kind == dds::SequenceTracker::Kind::duplicate) {
      ++counters.repeats;
      return;
    }
    if (seen.kind == dds::SequenceTracker::Kind::gap) {
      if (stream.held.size() < options.held_limit) {
        stream.held.emplace(seq, message);
      }
      return;
    }
    record(message);
    // What was kept and now follows on.
    while (!stream.held.empty() && stream.held.begin()->first <= stream.tracker.next()) {
      const auto first = stream.held.begin();
      if (stream.tracker.observe(first->first).kind == dds::SequenceTracker::Kind::in_order) {
        record(first->second);
      }
      stream.held.erase(first);
    }
  }

  /// The end of an answer: the stream may ask again.
  /// True when some of it is lost for good.
  template <class Message>
  bool answered(Following<Message>& stream, const wire::RetransmitReply& reply,
                std::uint64_t& lost) {
    if (reply.request_id() != stream.open_request) {
      return false;
    }
    stream.open_request = 0;
    if (reply.body()._d() == wire::RetransmitKind::RANGE_DONE) {
      // A full answer may have more behind it. One that is not went to the end, and what came
      // after that is on its way by itself.
      stream.ask_on = reply.body().last_seq() + 1 >= stream.open_first + options.longest_answer;
    } else if (reply.body()._d() == wire::RetransmitKind::OUT_OF_WINDOW) {
      stream.ask_on = true;
      // What lies before the engine's window cannot be had any more.
      const std::uint64_t available = reply.body().first_available_seq();
      if (available > stream.tracker.next()) {
        lost += dds::missing_between(stream.tracker.next(), available);
        stream.tracker.resume_at(available);
        stream.held.erase(stream.held.begin(), stream.held.lower_bound(available));
        return true;
      }
    }
    return false;
  }

  /// A market's data was lost, as with the disk of an engine that was killed: the prints among it
  /// are in the reports, which are recorded up to here.
  void print_what_was_reported(std::uint16_t market_id) const {
    store->write(
        [shared = ledger, market_id](Database& database) -> std::expected<void, std::string> {
          const auto on = ledger_on(shared, database);
          return on ? (*on)->print_what_was_reported(market_id).transform([](std::int64_t) {})
                    : std::unexpected(on.error());
        });
  }

  /// Asks for what a stream is missing, if it is time to.
  template <class Message>
  void follow_up(Market& market, Following<Message>& stream, wire::StreamKind kind,
                 std::int64_t now) {
    const auto since = std::chrono::nanoseconds(now - stream.asked_at);
    if (stream.open_request != 0 && since < options.retry) {
      return;  // an answer is on its way
    }
    const std::uint64_t next = stream.tracker.next();
    if (!stream.held.empty() && stream.held.begin()->first > next) {
      // A gap: everything up to the first message that came early.
      ask(market, stream, kind, next, stream.held.begin()->first - 1, now);
    } else if (!stream.ever_asked || stream.ask_on || stream.open_request != 0 ||
               since >= options.sweep) {
      // At start, when a request went unanswered, and now and then: whatever follows.
      ask(market, stream, kind, next, kToTheEnd, now);
    }
  }
};

Recorder::Recorder(std::unique_ptr<State> state) : state_(std::move(state)) {}
Recorder::~Recorder() {
  for (const auto& market : state_->markets) {
    state_->participant->close(market->reports);
    state_->participant->close(market->market_data);
    state_->participant->close(market->report_bundles.reader());
    state_->participant->close(market->market_data_bundles.reader());
    state_->participant->close(market->replies);
    state_->participant->close(market->requests);
  }
  // Its statements are of the writer's connection, which only the writer's thread may touch: they
  // go with the last write.
  state_->store->write([shared = std::exchange(state_->ledger, nullptr)](
                           Database& /*database*/) -> std::expected<void, std::string> {
    shared->reset();
    return {};
  });
}

void Recorder::wake(dds::Waker& waker) {
  for (const auto& market : state_->markets) {
    state_->participant->wake_on_data(market->reports, waker);
    state_->participant->wake_on_data(market->market_data, waker);
    state_->participant->wake_on_data(market->report_bundles.reader(), waker);
    state_->participant->wake_on_data(market->market_data_bundles.reader(), waker);
    state_->participant->wake_on_data(market->replies, waker);
  }
}

std::expected<std::unique_ptr<Recorder>, std::string> Recorder::create(
    dds::Participant& participant, Store& store, RecorderOptions options) {
  auto state = std::make_unique<State>();
  state->store = &store;
  state->participant = &participant;
  for (const std::uint16_t market_id : options.markets) {
    auto market = std::make_unique<State::Market>();
    market->market_id = market_id;
    const std::vector<std::string> partition{dds::market_partition(market_id)};
    auto reports = participant.reader(dds::kExecutionReports, partition);
    auto market_data = participant.reader(dds::kMarketData, partition);
    auto report_bundles = participant.reader(dds::kExecutionBundles, partition);
    auto market_data_bundles = participant.reader(dds::kMarketDataBundles, partition);
    auto replies = participant.reader(dds::kRetransmitReplies, partition);
    auto requests = participant.writer(dds::kRetransmitRequests, partition.front());
    for (const std::string* error :
         {reports ? nullptr : &reports.error(), market_data ? nullptr : &market_data.error(),
          report_bundles ? nullptr : &report_bundles.error(),
          market_data_bundles ? nullptr : &market_data_bundles.error(),
          replies ? nullptr : &replies.error(), requests ? nullptr : &requests.error()}) {
      if (error != nullptr) {
        return std::unexpected(std::format("market {}: {}", market_id, *error));
      }
    }
    market->reports = std::move(*reports);
    market->market_data = std::move(*market_data);
    market->report_bundles =
        dds::BundleReader<wire::ExecutionReportPubSubType>(std::move(*report_bundles));
    market->market_data_bundles =
        dds::BundleReader<wire::MarketDataUpdatePubSubType>(std::move(*market_data_bundles));
    market->replies = std::move(*replies);
    market->requests = *requests;
    // Where the database says this market's streams have been applied to.
    const auto applied =
        store.read([market_id](Database& database) { return applied_to(database, market_id); });
    if (!applied) {
      return std::unexpected(std::format("market {}: {}", market_id, applied.error()));
    }
    market->report_stream.tracker.resume_at(static_cast<std::uint64_t>(applied->report_seq) + 1);
    market->data_stream.tracker.resume_at(static_cast<std::uint64_t>(applied->md_stream_seq) + 1);
    state->markets.push_back(std::move(market));
  }
  state->options = std::move(options);
  return std::unique_ptr<Recorder>(new Recorder(std::move(state)));
}

std::size_t Recorder::poll(std::int64_t now) {
  State& state = *state_;
  std::size_t taken = 0;
  for (const auto& owned : state.markets) {
    State::Market& market = *owned;
    // From an engine that bundles what it puts out, or from one of a release before.
    const auto reported = [&](const wire::ExecutionReport& report) {
      state.arrive(market.report_stream, report.report_seq(), report);
    };
    const auto updated = [&](const wire::MarketDataUpdate& update) {
      state.arrive(market.data_stream, update.stream_seq(), update);
    };
    taken += market.report_bundles.take(reported) + market.reports.take(reported);
    taken += market.market_data_bundles.take(updated) + market.market_data.take(updated);
    taken += market.replies.take([&](const wire::RetransmitReply& reply) {
      if (reply.requester_id() != state.options.requester_id ||
          reply.protocol_version() != wire::PROTOCOL_VERSION) {
        return;
      }
      // An answer, be it a late one to a request that has been made again: the engine is there.
      market.report_stream.unanswered_since = 0;
      market.data_stream.unanswered_since = 0;
      switch (reply.body()._d()) {
        case wire::RetransmitKind::EXECUTION_REPORT_MESSAGE:
          state.arrive(market.report_stream, reply.body().report().report_seq(),
                       reply.body().report());
          break;
        case wire::RetransmitKind::MARKET_DATA_MESSAGE:
          state.arrive(market.data_stream, reply.body().update().stream_seq(),
                       reply.body().update());
          break;
        case wire::RetransmitKind::RANGE_DONE:
        case wire::RetransmitKind::OUT_OF_WINDOW:
          state.answered(market.report_stream, reply, state.counters.lost_reports);
          if (state.answered(market.data_stream, reply, state.counters.lost_market_data)) {
            state.print_what_was_reported(market.market_id);
          }
          break;
      }
    });
    state.follow_up(market, market.report_stream, wire::StreamKind::ALL_EXECUTION_REPORTS, now);
    state.follow_up(market, market.data_stream, wire::StreamKind::MARKET_DATA, now);
  }
  return taken;
}

Recorder::Counters Recorder::counters() const noexcept { return state_->counters; }

std::uint64_t Recorder::next_report(std::uint16_t market_id) const noexcept {
  for (const auto& market : state_->markets) {
    if (market->market_id == market_id) {
      return market->report_stream.tracker.next();
    }
  }
  return 0;
}

std::uint64_t Recorder::next_market_data(std::uint16_t market_id) const noexcept {
  for (const auto& market : state_->markets) {
    if (market->market_id == market_id) {
      return market->data_stream.tracker.next();
    }
  }
  return 0;
}

bool Recorder::unheard(std::int64_t now, std::chrono::nanoseconds within) const {
  return std::ranges::any_of(state_->markets, [&](const auto& market) {
    const auto silent = [&](std::int64_t since) {
      return since != 0 && std::chrono::nanoseconds(now - since) >= within;
    };
    return (silent(market->report_stream.unanswered_since) ||
            silent(market->data_stream.unanswered_since)) &&
           market->reports.matched() > 0 && market->replies.matched() > 0 &&
           market->requests.matched() > 0;
  });
}

std::size_t Recorder::held() const noexcept {
  std::size_t kept = 0;
  for (const auto& market : state_->markets) {
    kept += market->report_stream.held.size() + market->data_stream.held.size();
  }
  return kept;
}

bool Recorder::connected() const {
  for (const auto& market : state_->markets) {
    if (market->reports.matched() < 1 || market->market_data.matched() < 1 ||
        market->replies.matched() < 1 || market->requests.matched() < 1) {
      return false;
    }
  }
  return true;
}

}  // namespace dse::data

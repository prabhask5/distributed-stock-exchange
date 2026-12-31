#include "dse/engine/publisher.hpp"

#include <format>

#include "dse/dds/bundle.hpp"
#include "dse/dds/topics.hpp"
#include "dse/engine/wire.hpp"
#include "dse/wire/retransmit.hpp"
#include "dse/wire/snapshot.hpp"

namespace dse::engine {

namespace {

struct MarketOut {
  explicit MarketOut(const Publisher::Market& market)
      : outbox(market.market_id, market.retransmit_window),
        view(market.market_id, market.symbols),
        interval(market.snapshot_interval) {}

  Outbox outbox;
  MarketView view;
  /// The round of snapshots: when it began, which symbol is next, the request it answers.
  std::int64_t interval;
  std::int64_t round_began = 0;
  std::size_t next_symbol = 0;
  std::uint64_t round_request = 0;
  bool round_running = false;
  /// A request that the next round answers, starting at once.
  bool asked = false;
  std::uint64_t asked_by = 0;
  /// The retransmissions being answered, oldest first: each a slice at a time,
  /// so that live output is never behind a long answer.
  struct Answering {
    wire::RetransmitRequest request;
    /// The next number to send, and how many have been sent.
    std::uint64_t next = 0;
    std::size_t sent = 0;
  };
  std::array<Answering, Publisher::kMaxAnswering> answering;
  std::size_t answering_first = 0;
  std::size_t answering_count = 0;
  std::uint64_t last_snapshot_id = 0;
  dds::Writer<wire::BookSnapshot> snapshots;
  dds::Writer<wire::ExecutionReport> reports;
  dds::Writer<wire::MarketDataUpdate> market_data;
  dds::Bundler<wire::ExecutionReportPubSubType> report_bundles;
  dds::Bundler<wire::MarketDataUpdatePubSubType> market_data_bundles;
  /// Whether somebody reads the messages one by one: a release before the bundles. Whoever reads
  /// bundles reads those too, for the engine of such a release.
  bool one_by_one = false;
  dds::Writer<wire::RetransmitReply> replies;
  dds::Reader<wire::RetransmitRequest> requests;
};

}  // namespace

struct Publisher::State {
  std::vector<std::unique_ptr<MarketOut>> markets;
  std::vector<SpscRing<OutputRecord>*> outputs;
  // Reused for every write, so that publishing allocates nothing.
  wire::ExecutionReport report;
  wire::MarketDataUpdate update;
  wire::RetransmitReply reply;
  wire::BookSnapshot snapshot;
  std::uint64_t refused_writes = 0;
  std::uint64_t ignored_requests = 0;

  [[nodiscard]] MarketOut* market(std::uint16_t market_id) noexcept {
    for (const auto& candidate : markets) {
      if (candidate->outbox.market_id() == market_id) {
        return candidate.get();
      }
    }
    return nullptr;
  }

  void publish(MarketOut& out, const Numbered& numbered) {
    if (numbered.stream() == Stream::execution_reports) {
      to_wire(numbered, report);
      put(out, report);
    } else {
      to_wire(numbered, update);
      refused_writes += out.market_data_bundles.add(update);
      if (out.one_by_one) {
        refused_writes += out.market_data.write(update) ? 0 : 1;
      }
    }
  }

  void put(MarketOut& out, const wire::ExecutionReport& told) {
    refused_writes += out.report_bundles.add(told);
    if (out.one_by_one) {
      refused_writes += out.reports.write(told) ? 0 : 1;
    }
  }

  /// Everything that was put out in this turn is on its way when this returns.
  void flush(MarketOut& out) {
    refused_writes += out.report_bundles.flush() + out.market_data_bundles.flush();
  }

  /// Takes a request in, to be answered a slice at a time. One there is no
  /// room for is passed over: its sender asks again when no answer comes.
  void accept(MarketOut& out, const wire::RetransmitRequest& request) {
    if (request.protocol_version() != wire::PROTOCOL_VERSION ||
        request.market_id() != out.outbox.market_id() ||
        out.answering_count == out.answering.size()) {
      ++ignored_requests;
      return;
    }
    MarketOut::Answering& slot =
        out.answering.at((out.answering_first + out.answering_count++) % out.answering.size());
    slot.request = request;
    slot.next = request.first_seq();
    slot.sent = 0;
  }

  /// Sends the next slice of the oldest answer under way, and its end when
  /// that is reached. Returns whether there was one.
  bool answer_some(MarketOut& out) {
    if (out.answering_count == 0) {
      return false;
    }
    MarketOut::Answering& answering = out.answering.at(out.answering_first);
    const wire::RetransmitRequest& request = answering.request;
    reply.protocol_version(wire::PROTOCOL_VERSION);
    reply.market_id(request.market_id());
    reply.requester_id(request.requester_id());
    reply.request_id(request.request_id());
    const Stream stream = request.stream() == wire::StreamKind::MARKET_DATA
                              ? Stream::market_data
                              : Stream::execution_reports;
    std::size_t sent = 0;
    const auto send = [&](const Numbered& numbered) {
      if (stream == Stream::execution_reports) {
        to_wire(numbered, report);
        reply.body().report(report);
      } else {
        to_wire(numbered, update);
        reply.body().update(update);
      }
      refused_writes += out.replies.write(reply) ? 0 : 1;
      ++sent;
    };
    const std::size_t limit =
        std::min(Publisher::kAnswerSlice, Publisher::kMaxRetransmitted - answering.sent);
    // Every gateway's reports by `report_seq`, or one stream by its `stream_seq`.
    const Outbox::Range range =
        request.stream() == wire::StreamKind::ALL_EXECUTION_REPORTS
            ? out.outbox.all_reports(answering.next, request.last_seq(), limit, send)
            : out.outbox.range(stream, request.gateway_id(), answering.next, request.last_seq(),
                               limit, send);
    answering.sent += sent;
    answering.next = range.last_sent + 1;
    const bool out_of_window = range.first_available != 0;
    if (!out_of_window && sent == limit && answering.sent < Publisher::kMaxRetransmitted) {
      return true;  // more of it next time
    }
    if (out_of_window) {
      reply.body().first_available_seq(range.first_available);
      if (stream == Stream::market_data) {
        // What it missed is gone: the books themselves, as soon as they can be written.
        out.asked = true;
        out.asked_by = request.request_id();
      }
    } else {
      reply.body().last_seq(range.last_sent);
    }
    refused_writes += out.replies.write(reply) ? 0 : 1;
    out.answering_first = (out.answering_first + 1) % out.answering.size();
    --out.answering_count;
    return true;
  }
};

std::size_t Publisher::snapshots(std::int64_t now) {
  std::size_t written = 0;
  for (const auto& out : state_->markets) {
    const std::span<const BookView> books = out->view.books();
    if (out->interval <= 0 || books.empty()) {
      continue;
    }
    const auto symbols = static_cast<std::int64_t>(books.size());
    while (true) {
      const bool round_over = out->next_symbol == books.size();
      if (!out->round_running || out->asked ||
          (round_over && now >= out->round_began + out->interval)) {
        // A new round: on time after the last, or now if that is long past or someone asked.
        const std::int64_t on_time = out->round_began + out->interval;
        out->round_began =
            out->round_running && !out->asked && now < on_time + out->interval ? on_time : now;
        out->round_request = out->asked ? out->asked_by : 0;
        out->round_running = true;
        out->asked = false;
        out->next_symbol = 0;
      }
      const auto next = static_cast<std::int64_t>(out->next_symbol);
      if (next == symbols || now < out->round_began + (next * out->interval / symbols)) {
        break;
      }
      const BookView& book = books[out->next_symbol++];
      const SnapshotStamp stamp{.market_seq = out->outbox.market_seq(),
                                .md_stream_seq = out->outbox.market_data_seq(),
                                .snapshot_id = ++out->last_snapshot_id,
                                .request_id = out->round_request};
      for (std::uint32_t chunk = 0; chunk < snapshot_chunks(book); ++chunk) {
        to_wire(out->view, book, stamp, chunk, state_->snapshot);
        state_->refused_writes += out->snapshots.write(state_->snapshot) ? 0 : 1;
        ++written;
      }
    }
  }
  return written;
}

void Publisher::publish_unnumbered(const OutputRecord& report) {
  MarketOut* const out = state_->market(report.market_id);
  if (out == nullptr || !std::holds_alternative<Report>(report.body)) {
    return;
  }
  to_wire(Numbered{.output = report}, state_->report);
  out->one_by_one = out->reports.matched() > out->report_bundles.matched();
  state_->put(*out, state_->report);
  state_->flush(*out);
}

MarketView* Publisher::view(std::uint16_t market_id) noexcept {
  MarketOut* const out = state_->market(market_id);
  return out != nullptr ? &out->view : nullptr;
}

Publisher::Publisher(std::unique_ptr<State> state) : state_(std::move(state)) {}
Publisher::~Publisher() = default;

std::expected<std::unique_ptr<Publisher>, std::string> Publisher::create(
    dds::Participant& participant, std::span<const Market> markets,
    std::vector<SpscRing<OutputRecord>*> outputs) {
  auto state = std::make_unique<State>();
  state->outputs = std::move(outputs);
  for (const Market& market : markets) {
    auto out = std::make_unique<MarketOut>(market);
    const std::vector<std::string> partition{dds::market_partition(market.market_id)};
    auto reports = participant.writer(dds::kExecutionReports, partition.front());
    auto market_data = participant.writer(dds::kMarketData, partition.front());
    auto report_bundles = participant.writer(dds::kExecutionBundles, partition.front());
    auto market_data_bundles = participant.writer(dds::kMarketDataBundles, partition.front());
    auto replies = participant.writer(dds::kRetransmitReplies, partition.front());
    auto requests = participant.reader(dds::kRetransmitRequests, partition);
    auto snapshots = participant.writer(dds::kSnapshots, partition.front());
    for (const std::string* error :
         {reports ? nullptr : &reports.error(), market_data ? nullptr : &market_data.error(),
          report_bundles ? nullptr : &report_bundles.error(),
          market_data_bundles ? nullptr : &market_data_bundles.error(),
          replies ? nullptr : &replies.error(), requests ? nullptr : &requests.error(),
          snapshots ? nullptr : &snapshots.error()}) {
      if (error != nullptr) {
        return std::unexpected(std::format("market {}: {}", market.market_id, *error));
      }
    }
    out->reports = *reports;
    out->market_data = *market_data;
    out->report_bundles.writes_to(*report_bundles);
    out->market_data_bundles.writes_to(*market_data_bundles);
    out->replies = *replies;
    out->snapshots = *snapshots;
    out->requests = std::move(*requests);
    state->markets.push_back(std::move(out));
  }
  return std::unique_ptr<Publisher>(new Publisher(std::move(state)));
}

std::size_t Publisher::poll() {
  std::size_t work = 0;
  OutputRecord output;
  for (const auto& out : state_->markets) {
    out->one_by_one = out->reports.matched() > out->report_bundles.matched() ||
                      out->market_data.matched() > out->market_data_bundles.matched();
  }
  for (SpscRing<OutputRecord>* const ring : state_->outputs) {
    for (std::size_t taken = 0; taken < kMostAtOnce && ring->try_pop(output); ++taken) {
      ++work;
      if (MarketOut* const out = state_->market(output.market_id)) {
        const Numbered& numbered = out->outbox.add(output);
        if (numbered.stream() == Stream::market_data) {
          out->view.apply(output);
        }
        state_->publish(*out, numbered);
      }
    }
  }
  for (const auto& out : state_->markets) {
    state_->flush(*out);
    work += out->requests.take(
        [&](const wire::RetransmitRequest& request) { state_->accept(*out, request); });
    // One slice for the market, then back to what the markets put out.
    work += state_->answer_some(*out) ? 1 : 0;
  }
  return work;
}

Outbox* Publisher::outbox(std::uint16_t market_id) noexcept {
  MarketOut* const out = state_->market(market_id);
  return out != nullptr ? &out->outbox : nullptr;
}

void Publisher::replayed(const OutputRecord& output) noexcept {
  if (MarketOut* const out = state_->market(output.market_id)) {
    out->outbox.add(output);
  }
}

Publisher::Readers Publisher::readers(std::uint16_t market_id) const {
  const MarketOut* const out = state_->market(market_id);
  if (out == nullptr) {
    return {};
  }
  return {.reports = out->reports.matched(),
          .market_data = out->market_data.matched(),
          .report_bundles = out->report_bundles.matched(),
          .market_data_bundles = out->market_data_bundles.matched(),
          .replies = out->replies.matched(),
          .snapshots = out->snapshots.matched()};
}

std::uint64_t Publisher::refused_writes() const noexcept { return state_->refused_writes; }
std::uint64_t Publisher::ignored_requests() const noexcept { return state_->ignored_requests; }

}  // namespace dse::engine

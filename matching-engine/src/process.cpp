#include "dse/engine/process.hpp"
#include "dse/dds/report_rows.hpp"

#include <pthread.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <random>
#include <thread>
#include <utility>

#include "dse/common/log.hpp"
#include "dse/dds/bundle.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/schedule.hpp"
#include "dse/dds/sequence.hpp"
#include "dse/dds/topics.hpp"
#include "dse/engine/idle.hpp"
#include "dse/engine/publisher.hpp"
#include "dse/engine/recovery.hpp"
#include "dse/engine/wire.hpp"
#include "dse/wire/engine.hpp"
#include "dse/wire/rpc.hpp"

namespace dse::engine {

namespace {

constexpr std::string_view kJournalDirectory = "journal";
constexpr std::string_view kSnapshotDirectory = "snapshots";
/// What the journal is of, and where one of markets that have changed since is put.
constexpr std::string_view kMarketsFile = "markets";
constexpr std::string_view kAsideDirectory = "before";
constexpr std::string_view kRevisionsFile = "revisions";
constexpr std::size_t kRingSize = 1 << 16;
constexpr std::size_t kTimerRingSize = 1 << 12;
constexpr std::size_t kTimers = 1 << 16;
/// How long the engine listens for other engines before it takes its markets: twenty of the
/// discovery client's rounds (§ Messaging), and more than discovery has been seen to take.
constexpr std::chrono::milliseconds kOwnershipWatch{1000};
/// With `DSE_MARKETS=all`, or a data service that does not count a market's instruments: how long
/// nothing new must have come for the list to count as whole.
constexpr std::chrono::milliseconds kMarketsSettle{500};
constexpr std::chrono::milliseconds kRpcTimeout{2000};
constexpr std::chrono::milliseconds kStatusInterval{1000};
/// How long an engine whose markets have changed lets what it has put out be recorded.
constexpr std::chrono::milliseconds kChangeSettles{3000};
/// How long an engine that began again for a change waits for a data service that knows of it.
constexpr std::chrono::milliseconds kNewerComes{10'000};
/// How often the listener looks for requests before it sleeps until one arrives, and how long
/// it sleeps at most.
constexpr std::uint32_t kListenerLooks = 10;
constexpr std::chrono::milliseconds kListenerWait{100};
/// The longest a thread that is woken for its work sleeps: how late it notices that the engine
/// stops. The publisher also has work it is not woken for.
constexpr std::chrono::milliseconds kLongestSleep{100};
constexpr std::chrono::milliseconds kPublisherSleep{25};
/// How long an engine that has its journal waits to hear what is recorded of its markets.
constexpr std::chrono::milliseconds kRecordPatience{4000};
/// The data service shard an engine asks for its starting prices: every shard has the reference
/// data, so the first will do.
constexpr std::uint32_t kPriceShard = 0;

std::int64_t wall_clock() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::int64_t steady_clock() noexcept {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

/// The sequencer's clock: the system's, except that it never goes back.
struct SessionClock {
  std::int64_t last = 0;
  std::int64_t operator()() noexcept {
    last = std::max(last, wall_clock());
    return last;
  }
};

IdleMode idle_mode(std::string_view name) noexcept {
  return name == "spin" ? IdleMode::spin : name == "park" ? IdleMode::park : IdleMode::adaptive;
}

/// A market's sink in the process: outputs to the publisher's ring and timer
/// requests to the sequencer's, or, while the journal is replayed at start,
/// outputs straight to the publisher (which numbers and keeps them without
/// sending them again) and timer requests straight into the queue.
class EngineSink {
 public:
  EngineSink(SpscRing<OutputRecord>& outputs, SpscRing<TimerRequest>& timer_requests) noexcept
      : outputs_(&outputs), timer_requests_(&timer_requests) {}

  void replay_into(Publisher* publisher, TimerQueue* timers) noexcept {
    publisher_ = publisher;
    timers_ = timers;
  }

  /// Before each input: what its outputs are stamped with.
  void begin(std::uint16_t market_id, std::int64_t timestamp) noexcept {
    market_id_ = market_id;
    timestamp_ = timestamp;
  }

  void report(const Report& report) noexcept { push(report); }
  void trade(const Trade& trade) noexcept { push(trade); }
  void level(const LevelUpdate& level) noexcept { push(level); }
  void statistics(const Statistics& statistics) noexcept { push(statistics); }
  void phase(const PhaseUpdate& phase) noexcept { push(phase); }
  void indicative(const Indicative& indicative) noexcept { push(indicative); }
  void halt(const HaltUpdate& halt) noexcept { push(halt); }

  void timer(const TimerRequest& request) noexcept {
    if (timers_ != nullptr) {
      // The queue has room for every timer the markets can have waiting.
      [[maybe_unused]] const bool added = timers_->add(request);
      return;
    }
    while (!timer_requests_->try_push(request)) {
      std::this_thread::yield();
    }
  }

 private:
  template <class Body>
  void push(const Body& body) noexcept {
    const OutputRecord record{.timestamp = timestamp_, .market_id = market_id_, .body = body};
    if (publisher_ != nullptr) {
      publisher_->replayed(record);
      return;
    }
    // Never dropped: a full ring is the publisher's to empty, and the wait
    // reaches the gateways as `exchange busy` through the rings behind this one.
    while (!outputs_->try_push(record)) {
      std::this_thread::yield();
    }
  }

  SpscRing<OutputRecord>* outputs_;
  SpscRing<TimerRequest>* timer_requests_;
  Publisher* publisher_ = nullptr;
  TimerQueue* timers_ = nullptr;
  std::uint16_t market_id_ = 0;
  std::int64_t timestamp_ = 0;
};

/// One market with the sink of its thread: what recovery replays into and
/// what a matching thread gives inputs to. Every input is announced to the
/// sink first, so that its outputs carry its time.
class OwnedMarket {
 public:
  OwnedMarket(const MarketSetup& setup, EngineSink& sink, Outbox& outbox)
      : sink_(&sink), outbox_(&outbox), market_(setup.config, setup.instruments, sink) {}

  [[nodiscard]] std::uint16_t market_id() const noexcept { return market_.market_id(); }
  /// For a market that had another journal: see `Market` and `Outbox`.
  void start_after(std::uint64_t number, std::vector<Leftover> leftovers) {
    market_.start_after(number, std::move(leftovers));
    outbox_->start_after(number);
  }
  void process(const Input& input) {
    sink_->begin(market_.market_id(), input.timestamp);
    market_.process(input);
  }
  /// The market and the numbers its outputs have got to: a snapshot is taken
  /// when the publisher has numbered everything the market has put out.
  void save(std::vector<std::byte>& out) const {
    market_.save(out);
    outbox_->save(out);
  }
  [[nodiscard]] bool load(std::span<const std::byte>& in) {
    return market_.load(in) && outbox_->load(in);
  }
  [[nodiscard]] const Market<EngineSink>& market() const noexcept { return market_; }

  /// Whether the market's trading day has ended since this was last asked.
  [[nodiscard]] bool has_just_closed() noexcept {
    const Phase before = std::exchange(last_phase_, market_.phase());
    return before != Phase::closed && last_phase_ == Phase::closed;
  }

 private:
  EngineSink* sink_;
  Outbox* outbox_;
  Phase last_phase_ = Phase::closed;
  Market<EngineSink> market_;
};

/// The rings and the sink of one matching thread, and the markets it has.
struct MatchingThread {
  explicit MatchingThread(IdleMode mode) : idler(mode) {}

  SpscRing<Routed> inputs{kRingSize};
  SpscRing<OutputRecord> outputs{kRingSize};
  SpscRing<TimerRequest> timer_requests{kTimerRingSize};
  EngineSink sink{outputs, timer_requests};
  Idler idler;
  std::vector<OwnedMarket*> markets;
  /// Asked by the sequencer's thread before a snapshot; answered when every input is matched.
  std::atomic<bool> pause{false};
  std::atomic<bool> paused{false};
  std::thread thread;
};

/// Names a thread for `top`, `perf` and a debugger: which of the engine's threads is which.
void name(std::thread& thread, const char* text) {
  ::pthread_setname_np(thread.native_handle(), text);
}

void pin(std::thread& thread, const std::vector<std::uint32_t>& processors, std::size_t& next) {
  if (processors.empty()) {
    return;
  }
  cpu_set_t set;
  CPU_ZERO(&set);
  CPU_SET(processors[next++ % processors.size()], &set);
  // A processor that is not there leaves the thread where it was: not worth failing a start for.
  pthread_setaffinity_np(thread.native_handle(), sizeof set, &set);
}

class Engine final : public RunningService {
 public:
  explicit Engine(const ServiceContext& context)
      : config_(context.config),
        health_(&context.health),
        metrics_(&context.metrics),
        stop_(&context.stop),
        sequencer_idler_(idle_mode(context.config.idle)),
        publisher_idler_(idle_mode(context.config.idle)) {
    std::random_device random;
    engine_id_ = (std::uint64_t{random()} << 32U) | random();
  }

  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;
  Engine(Engine&&) = delete;
  Engine& operator=(Engine&&) = delete;

  ~Engine() override {
    stopping_ = true;
    for (Idler* idler : {&sequencer_idler_, &publisher_idler_}) {
      idler->notify();
    }
    if (starter_.joinable()) {
      starter_.join();
    }
    // In the order of the flow, so that what is under way gets through.
    for (std::thread* thread : {&listener_, &sequencer_thread_}) {
      if (thread->joinable()) {
        thread->join();
      }
    }
    for (const auto& matching : matching_) {
      matching->idler.notify();
      if (matching->thread.joinable()) {
        matching->thread.join();
      }
    }
    if (publisher_thread_.joinable()) {
      publisher_thread_.join();
    }
    publisher_.reset();
    participant_.reset();
  }

  /// Joins DDS, and leaves the rest of the start to a thread: it waits for
  /// other services, and the process must answer signals meanwhile.
  [[nodiscard]] std::expected<void, std::string> start() {
    health_->set_starting("messaging");
    dds::ParticipantOptions options = dds::ParticipantOptions::from(config_);
    options.metrics = metrics_;
    auto participant = dds::Participant::create(std::move(options));
    if (!participant) {
      return std::unexpected(std::move(participant.error()));
    }
    participant_ = std::move(*participant);
    starter_ = std::thread([this] {
      if (auto started = bring_up(); !started && !stopping_) {
        stop_->fail(std::move(started.error()));
      }
    });
    return {};
  }

 private:
  using Failure = std::unexpected<ServiceFailure>;

  /// Waits `time`, less if the engine is stopping. False when it is.
  [[nodiscard]] bool pause(std::chrono::milliseconds time) const {
    const auto until = std::chrono::steady_clock::now() + time;
    while (!stopping_ && std::chrono::steady_clock::now() < until) {
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return !stopping_;
  }

  [[nodiscard]] std::expected<void, ServiceFailure> bring_up() {
    quill::Logger* const logger = log::logger();
    health_->set_starting("reference data");
    if (auto read = read_reference_data(); !read) {
      return read;
    }
    if (stopping_) {
      return {};
    }
    LOG_INFO(logger, "{} markets to own", setups_.size());

    if (auto opened = open_questions(); !opened) {
      return opened;
    }
    health_->set_starting("market ownership");
    if (auto free = check_ownership(); !free) {
      return free;
    }

    const std::filesystem::path journal_directory = config_.data_dir / kJournalDirectory;
    const std::filesystem::path snapshot_directory = config_.data_dir / kSnapshotDirectory;
    if (auto fits = keep_what_fits(journal_directory, snapshot_directory); !fits) {
      return fits;
    }
    std::error_code failed;
    std::filesystem::create_directories(snapshot_directory, failed);
    if (failed) {
      return Failure(
          std::format("cannot create {}: {}", snapshot_directory.string(), failed.message()));
    }
    const bool first_start =
        list_snapshots(snapshot_directory).empty() && !std::filesystem::exists(journal_directory);
    if (first_start) {
      // Nothing on disk: the markets start from what the data service has of them.
      health_->set_starting("prices");
      if (auto read = read_starting_state(); !read) {
        return read;
      }
    } else {
      read_recorded();
    }
    close_questions();
    if (stopping_) {
      return {};
    }

    health_->set_starting("recovery");
    const IdleMode mode = idle_mode(config_.idle);
    for (std::uint32_t i = 0; i < std::min<std::size_t>(config_.engine_threads, setups_.size());
         ++i) {
      matching_.push_back(std::make_unique<MatchingThread>(mode));
    }
    std::vector<Publisher::Market> published;
    std::vector<SpscRing<OutputRecord>*> output_rings;
    for (const MarketSetup& setup : setups_) {
      Publisher::Market market{
          .market_id = setup.config.market_id,
          .retransmit_window = config_.retransmit_window,
          .symbols = {},
          .snapshot_interval = std::int64_t{config_.snapshot_interval_ms} * 1'000'000};
      for (const Instrument& instrument : setup.instruments) {
        market.symbols.push_back(instrument.symbol);
      }
      published.push_back(std::move(market));
    }
    output_rings.reserve(matching_.size());
    for (const auto& thread : matching_) {
      output_rings.push_back(&thread->outputs);
    }
    auto publisher = Publisher::create(*participant_, published, std::move(output_rings));
    if (!publisher) {
      return Failure(std::move(publisher.error()));
    }
    publisher_ = std::move(*publisher);
    for (std::size_t i = 0; i < setups_.size(); ++i) {
      MatchingThread& thread = *matching_[i % matching_.size()];
      markets_.push_back(std::make_unique<OwnedMarket>(
          setups_[i], thread.sink, *publisher_->outbox(setups_[i].config.market_id)));
      if (const std::uint64_t after = dds::new_journal_after(setups_[i].recorded);
          first_start && after != 0) {
        // It had a journal before, which is lost or another engine's (§ Matching engine).
        LOG_WARNING(logger,
                    "market {} has a record and no journal here: a new one begins, numbered from "
                    "{}, and the {} orders that were open are cancelled",
                    setups_[i].name, after + 1, setups_[i].leftovers.size());
        markets_.back()->start_after(after, std::exchange(setups_[i].leftovers, {}));
      }
      thread.markets.push_back(markets_.back().get());
      owned_.push_back(markets_.back().get());
    }

    if (first_start) {
      // What the markets are before their first input, kept: a later start
      // begins from the same markets, whatever the prices are by then.
      std::vector<std::byte> state;
      const std::vector<std::uint64_t> next(owned_.size(), 1);
      save_state<OwnedMarket>(owned_, next, timers_, state);
      if (auto written = write_snapshot(snapshot_directory, 0, state); !written) {
        return Failure(std::move(written.error()));
      }
    }

    for (const auto& thread : matching_) {
      thread->sink.replay_into(publisher_.get(), &timers_);
    }
    const JournalConfig journal_config{
        .directory = journal_directory,
        .sync = config_.journal_sync ? JournalSync::batch : JournalSync::none,
        .segment_records = config_.journal_segment_records};
    // Segment files are found by their size: one of another size was made with another setting.
    if (!first_start && std::filesystem::exists(journal_directory)) {
      for (const auto& entry : std::filesystem::directory_iterator(journal_directory)) {
        if (entry.path().extension() == ".seg" &&
            entry.file_size() != config_.journal_segment_records * sizeof(JournalRecord)) {
          return Failure(ServiceFailure(
              std::format("{} is not of {} records: DSE_JOURNAL_SEGMENT_RECORDS must stay what "
                          "the data directory was made with",
                          entry.path().string(), config_.journal_segment_records),
              2));
        }
      }
    }
    auto recovered = recover<OwnedMarket>(journal_config, snapshot_directory, owned_, timers_);
    if (!recovered) {
      return Failure(std::move(recovered.error()));
    }
    for (const auto& thread : matching_) {
      thread->sink.replay_into(nullptr, nullptr);
    }
    if (auto newest = check_journal_is_the_newest(); !newest) {
      return newest;
    }
    journal_ = std::move(recovered->journal);
    snapshot_directory_ = snapshot_directory;
    last_snapshot_ = recovered->snapshot_seq;
    LOG_INFO(logger, "recovered from the snapshot at record {} and {} journal records after it",
             recovered->snapshot_seq, recovered->replayed);
    if (!config_.journal_sync) {
      LOG_WARNING(logger, "DSE_JOURNAL_SYNC=none: a crash can lose orders that were acknowledged");
    }
    // The publisher's books are the markets' from here; it changes them by what it publishes.
    for (const OwnedMarket* owned : owned_) {
      publisher_->view(owned->market_id())->seed(owned->market());
    }

    std::vector<MarketRoute> routes;
    for (std::size_t i = 0; i < owned_.size(); ++i) {
      MatchingThread& thread = *matching_[i % matching_.size()];
      routes.push_back({.market_id = owned_[i]->market_id(),
                        .next_input_seq = recovered->next_input_seq[i],
                        .to_engine = &thread.inputs,
                        .engine = &thread.idler});
    }
    std::vector<SpscRing<TimerRequest>*> timer_rings;
    timer_rings.reserve(matching_.size());
    for (const auto& thread : matching_) {
      timer_rings.push_back(&thread->timer_requests);
    }
    sequencer_ = std::make_unique<Sequencer<SessionClock>>(
        *journal_, std::move(routes), std::vector<SpscRing<Routed>*>{&from_listener_},
        std::move(timer_rings), timers_, SessionClock{});
    // A market that has never had an input is woken once, so that its day begins.
    for (std::size_t i = 0; i < owned_.size(); ++i) {
      if (recovered->next_input_seq[i] == 1) {
        Routed wake;
        wake.market_id = owned_[i]->market_id();
        wake.input.kind = InputKind::timer;
        wake.input.client_order_id = timer_id(TimerKind::wake, 0, 0);
        [[maybe_unused]] const bool pushed = from_listener_.try_push(wake);
      }
    }

    if (auto listening = open_order_reader(); !listening) {
      return listening;
    }

    snapshots_written_ =
        &metrics_->counter("dse_engine_snapshots_total", "Snapshots of the markets written");
    std::size_t processor = 0;
    sequencer_thread_ = std::thread([this] { run_sequencer(); });
    name(sequencer_thread_, "dse-sequencer");
    pin(sequencer_thread_, config_.cpu_affinity, processor);
    for (const auto& thread : matching_) {
      thread->thread = std::thread([this, matching = thread.get()] { run_matching(*matching); });
      name(thread->thread, "dse-matching");
      pin(thread->thread, config_.cpu_affinity, processor);
    }
    publisher_thread_ = std::thread([this] { run_publisher(); });
    name(publisher_thread_, "dse-publisher");
    pin(publisher_thread_, config_.cpu_affinity, processor);
    listener_ = std::thread([this] { run_listener(); });
    name(listener_, "dse-listener");
    pin(listener_, config_.cpu_affinity, processor);

    ready_ = true;
    health_->set_ready();
    LOG_INFO(logger, "ready");
    return {};
  }

  // --- the start ----------------------------------------------------------------

  /// Keeps a reference record, unless a newer one of the same market or instrument is there: a copy
  /// of the data service may still tell of how it was. Whether it is the first of its own.
  // NOLINTNEXTLINE(modernize-use-nodiscard): most who keep one do not ask
  bool keep(const wire::ReferenceRecord& record) {
    if (is_older(record)) {
      return false;
    }
    revisions_[reference_name(record)] = record.revision();
    if (record.kind() == wire::ReferenceKind::MARKET_RECORD) {
      const wire::Market& market = record.body().market();
      return reference_markets_.insert_or_assign(market.market_id(), market).second;
    }
    const wire::Instrument& instrument = record.body().instrument();
    return reference_instruments_[instrument.market_id()]
        .insert_or_assign(instrument.symbol().c_str(), instrument)
        .second;
  }
  [[nodiscard]] bool is_older(const wire::ReferenceRecord& record) const {
    const auto newest = revisions_.find(reference_name(record));
    return newest != revisions_.end() && record.revision() < newest->second;
  }
  [[nodiscard]] static std::string reference_name(const wire::ReferenceRecord& record) {
    return record.kind() == wire::ReferenceKind::MARKET_RECORD
               ? std::to_string(record.body().market().market_id())
               : std::string(record.body().instrument().symbol().c_str());
  }

  /// What the engine begins again for, told to the one that begins: a data service may still tell
  /// it of how it was, and it would begin again and again.
  void remember_revisions() const {
    std::ofstream file(config_.data_dir / kRevisionsFile, std::ios::trunc);
    for (const auto& [name, revision] : revisions_) {
      file << name << ' ' << revision << '\n';
    }
  }
  void recall_revisions() {
    const std::filesystem::path path = config_.data_dir / kRevisionsFile;
    std::ifstream file(path);
    std::string name;
    std::uint32_t revision = 0;
    while (file >> name >> revision) {
      revisions_[name] = revision;
    }
    file.close();
    std::error_code gone;
    std::filesystem::remove(path, gone);
  }

  /// Waits for the reference records of the markets to own: each with as
  /// many instruments as it says it has.
  [[nodiscard]] std::expected<void, ServiceFailure> read_reference_data() {
    auto opened = participant_->reader(dds::kReference);
    if (!opened) {
      return Failure(std::move(opened.error()));
    }
    // Kept open: a market that changes while the engine runs is heard of by it.
    reference_ = std::move(*opened);
    auto* const reader = &reference_;
    auto& markets = reference_markets_;
    auto& instruments = reference_instruments_;
    // When a market or an instrument was last heard of for the first time.
    auto last_new = std::chrono::steady_clock::now();
    // What is older than what the engine began again for: a data service that has been told of it
    // tells it soon. One that never does (an older database was put back) is believed after all.
    recall_revisions();
    std::vector<wire::ReferenceRecord> older;
    const auto believed_at = last_new + kNewerComes;
    while (!stopping_) {
      reader->take([&](const wire::ReferenceRecord& record) {
        if (record.kind() == wire::ReferenceKind::MARKET_RECORD) {
          revised_ = revised_ || record.revision() > 1;
        }
        if (is_older(record)) {
          older.push_back(record);
        } else if (keep(record)) {
          last_new = std::chrono::steady_clock::now();
        }
      });
      if (!older.empty() && std::chrono::steady_clock::now() >= believed_at) {
        revisions_.clear();
        for (const wire::ReferenceRecord& record : std::exchange(older, {})) {
          keep(record);
        }
      }
      // Which of the markets that have come are this engine's, and whether they are all there.
      std::vector<const wire::Market*> mine;
      for (const auto& [id, market] : markets) {
        const bool named = std::ranges::find(config_.markets, std::string(market.name().c_str())) !=
                           config_.markets.end();
        if (config_.markets.empty() || named) {
          mine.push_back(&market);
        }
      }
      const bool settled = std::chrono::steady_clock::now() - last_new >= kMarketsSettle;
      const bool all_named = config_.markets.empty() ? !mine.empty() && settled
                                                     : mine.size() == config_.markets.size();
      const bool whole = all_named && std::ranges::all_of(mine, [&](const wire::Market* market) {
                           const std::size_t have = instruments[market->market_id()].size();
                           return have != 0 && have >= market->instruments();
                         });
      if (!whole) {
        [[maybe_unused]] const bool arrived = reader->wait(std::chrono::milliseconds(50));
        continue;
      }
      for (const wire::Market* market : mine) {
        MarketSetup setup{.config = market_from(*market, config_.max_orders),
                          .name = market->name().c_str(),
                          .instruments = {}};
        // A map: in symbol order.
        for (const auto& [symbol, instrument] : instruments[market->market_id()]) {
          if (instrument.gone()) {
            continue;  // it has left the exchange
          }
          auto made = instrument_from(instrument);
          if (!made) {
            return Failure(std::format("instrument {}: {}", symbol, made.error()));
          }
          setup.instruments.push_back(*made);
        }
        setups_.push_back(std::move(setup));
      }
      return {};
    }
    return {};
  }

  /// The engine's markets as their journal depends on them: replayed by other hours or into other
  /// instruments, it would come to another end. The reference prices are the snapshots'.
  [[nodiscard]] std::string described() const {
    std::string text;
    for (const MarketSetup& setup : setups_) {
      const wire::Market& market = reference_markets_.at(setup.config.market_id);
      const wire::Schedule& day = market.schedule();
      text +=
          std::format("market {} {} {} {} {} {} {} {}", market.market_id(),
                      static_cast<std::uint32_t>(day.kind()), day.closed_seconds(),
                      day.pre_open_seconds(), day.continuous_seconds(), day.closing_call_seconds(),
                      day.closing_cutoff_seconds(), market.max_gtc_days());
      for (const std::uint32_t holiday : day.holidays()) {
        text += std::format(" {}", holiday);
      }
      text += '\n';
      for (const auto& [symbol, instrument] : reference_instruments_.at(market.market_id())) {
        if (instrument.gone()) {
          continue;  // it has left the exchange
        }
        text += std::format("{} {}", symbol, instrument.tier());
        for (const wire::TickRule& rule : instrument.tick_table()) {
          text += std::format(" {}:{}", rule.from_price(), rule.tick());
        }
        if (instrument.splits() != 0) {
          text += std::format(" split {}", instrument.splits());
        }
        text += '\n';
      }
    }
    return text;
  }

  /// A journal is of the markets it was written for (§ Matching engine, "When a market changes").
  /// One of markets that have changed since is put aside, and the engine starts as one without a
  /// journal does: from what the data service has recorded.
  [[nodiscard]] std::expected<void, ServiceFailure> keep_what_fits(
      const std::filesystem::path& journal, const std::filesystem::path& snapshots) {
    const std::filesystem::path said = config_.data_dir / kMarketsFile;
    std::string before;
    if (std::ifstream file(said); file) {
      before.assign(std::istreambuf_iterator<char>(file), {});
    }
    described_ = described();
    // A directory that does not say is one of an engine that did not: its markets are as they
    // were seeded, unless the data service has changed one.
    const bool changed = before.empty() ? revised_ : before != described_;
    std::error_code failed;
    if (changed && std::filesystem::exists(journal)) {
      const std::filesystem::path aside = config_.data_dir / kAsideDirectory;
      std::filesystem::remove_all(aside, failed);
      std::filesystem::create_directories(aside, failed);
      std::filesystem::rename(journal, aside / kJournalDirectory, failed);
      if (!failed && std::filesystem::exists(snapshots)) {
        std::filesystem::rename(snapshots, aside / kSnapshotDirectory, failed);
      }
      if (failed) {
        return Failure(std::format("cannot put the journal of the markets as they were aside: {}",
                                   failed.message()));
      }
      LOG_INFO(log::logger(),
               "a market's hours or instruments have changed: the journal of before is in {}, "
               "and the markets go on from what the data service has recorded",
               aside.string());
    }
    if (before != described_) {
      std::filesystem::create_directories(config_.data_dir, failed);
      const std::filesystem::path fresh = said.string() + ".new";
      std::ofstream file(fresh, std::ios::trunc);
      file << described_;
      file.close();
      std::filesystem::rename(fresh, said, failed);
      if (!file || failed) {
        return Failure(std::format("cannot write {}", said.string()));
      }
    }
    return {};
  }

  /// Hears of the engine's own markets changing while it runs. It takes no more orders then, gives
  /// what it has put out the time to be recorded, and starts again with the markets as they are
  /// now. From the publisher's thread.
  void mind_changes(std::int64_t now) {
    if (changed_at_ != 0) {
      if (now - changed_at_ >= std::chrono::nanoseconds(kChangeSettles).count()) {
        remember_revisions();
        stop_->again("a market's hours or instruments have changed");
      }
      return;
    }
    const std::size_t told =
        reference_.take([&](const wire::ReferenceRecord& record) { keep(record); });
    reference_new_ = told != 0 || reference_new_;
    // A record at a time: what is told of a market is whole when nothing more comes.
    if (told != 0 || !reference_new_) {
      return;
    }
    reference_new_ = false;
    if (described() != described_) {
      LOG_INFO(log::logger(), "a market's hours or instruments have changed");
      health_->set_degraded("starting again for a market that has changed");
      leaving_ = true;
      changed_at_ = now;
    }
  }

  /// A market has one engine (§ Topology). This one says which markets it means
  /// to own, listens, and does not start if an engine that is running has one
  /// of them; of two that start together, the one with the greater id gives way.
  [[nodiscard]] std::expected<void, ServiceFailure> check_ownership() {
    auto reader = participant_->reader(dds::kEngineStatus);
    auto writer = participant_->writer(dds::kEngineStatus);
    if (!reader || !writer) {
      return Failure(!reader ? reader.error() : writer.error());
    }
    status_reader_ = std::move(*reader);
    status_ = *writer;
    wire::EngineStatus claim = status_of(wire::EngineHealth::ENGINE_STARTING);
    [[maybe_unused]] const bool written = status_.write(claim);
    if (!pause(kOwnershipWatch)) {
      return {};
    }
    if (const auto taken = other_owner(true)) {
      return Failure(ServiceFailure(*taken, 2));
    }
    return {};
  }

  /// This engine's status with its markets, their numbers filled in once it publishes.
  [[nodiscard]] wire::EngineStatus status_of(wire::EngineHealth health) const {
    wire::EngineStatus status;
    status.engine_id(engine_id_);
    status.protocol_version(wire::PROTOCOL_VERSION);
    status.node_name(config_.node_name);
    status.health(health);
    for (const MarketSetup& setup : setups_) {
      wire::MarketStatus market;
      market.market_id(setup.config.market_id);
      market.phase(wire::Phase::CLOSED);
      status.markets().push_back(market);
    }
    return status;
  }

  /// Another engine's claim to one of this engine's markets, as a sentence,
  /// if there is one that counts: of an engine that runs, or, while this one
  /// starts, of one that starts too and has the smaller id.
  [[nodiscard]] std::optional<std::string> other_owner(bool starting) {
    std::optional<std::string> found;
    status_reader_.take([&](const wire::EngineStatus& status) {
      const bool runs = status.health() != wire::EngineHealth::ENGINE_STARTING;
      const bool counts = runs || (starting && status.engine_id() < engine_id_);
      if (status.engine_id() == engine_id_ || !counts) {
        return;
      }
      for (const wire::MarketStatus& market : status.markets()) {
        for (const MarketSetup& setup : setups_) {
          if (setup.config.market_id == market.market_id() && !found) {
            found = std::format("market {} ({}) is owned by the engine on node {}", setup.name,
                                market.market_id(), status.node_name().c_str());
          }
        }
      }
    });
    return found;
  }

  /// Opens the way to the data service, before the engine listens for others: by the time it
  /// has a question the two have found each other.
  [[nodiscard]] std::expected<void, ServiceFailure> open_questions() {
    const std::vector<std::string> partition{dds::shard_partition(kPriceShard)};
    auto requests = participant_->writer(dds::kRpcRequests, partition.front());
    auto replies = participant_->reader(dds::kRpcReplies, partition);
    if (!requests || !replies) {
      return Failure(!requests ? requests.error() : replies.error());
    }
    questions_ = *requests;
    answers_ = std::move(*replies);
    return {};
  }

  /// Every answer to a gateway comes to this reader too. Left open and never read, it filled:
  /// the data service then kept a history of answers for it, and each cost more (§ Messaging).
  void close_questions() {
    participant_->close(answers_);
    participant_->close(questions_);
  }

  /// The data service's answer to a request whose body `fill` writes, asked again until it comes;
  /// nothing when the engine is stopping, or after `patience` if that is not 0.
  template <class Fill>
  [[nodiscard]] std::optional<wire::ServiceReply> ask(
      const Fill& fill, std::chrono::milliseconds patience = std::chrono::milliseconds(0)) {
    wire::ServiceRequest request;
    request.protocol_version(wire::PROTOCOL_VERSION);
    request.requester_id(engine_id_);
    request.correlation_id(++questions_asked_);
    fill(request.body());
    const auto began = std::chrono::steady_clock::now();
    std::optional<wire::ServiceReply> answer;
    // Asked again with the same id until it is answered: the data service may not be up yet, or
    // may not have been able to read just then.
    while (!answer && !stopping_ &&
           (patience.count() == 0 || std::chrono::steady_clock::now() - began < patience)) {
      [[maybe_unused]] const bool written = questions_.write(request);
      const auto until = std::chrono::steady_clock::now() + kRpcTimeout;
      while (!answer && !stopping_ && std::chrono::steady_clock::now() < until) {
        if (answers_.wait(std::chrono::milliseconds(20))) {
          answers_.take([&](const wire::ServiceReply& reply) {
            if (reply.requester_id() == engine_id_ && reply.correlation_id() == questions_asked_ &&
                reply.status() != wire::RpcStatus::RPC_BUSY) {
              answer = reply;
            }
          });
        }
      }
    }
    return answer;
  }

  /// What the markets of a new journal start from, by what the data service has recorded of them:
  /// a symbol's previous close, the numbers that are taken, and the orders that were open.
  [[nodiscard]] std::expected<void, ServiceFailure> read_starting_state() {
    for (MarketSetup& setup : setups_) {
      std::string after;
      bool last_page = false;
      while (!last_page) {
        const auto answer = ask([&](wire::RpcRequestBody& body) {
          wire::LastPricesRequest prices;
          prices.market_id(setup.config.market_id);
          prices.after_symbol(after);
          body.last_prices(prices);
        });
        if (!answer) {
          return {};
        }
        if (answer->status() != wire::RpcStatus::RPC_OK) {
          return Failure(std::format("the data service has no prices for market {}", setup.name));
        }
        const wire::LastPricesPage& page = answer->body().last_prices();
        for (const wire::LastPrice& price : page.prices()) {
          const Symbol symbol(price.symbol().c_str());
          for (Instrument& instrument : setup.instruments) {
            // Where it last traded, today or on the day before: the price goes on from there.
            const Price stands = price.last() > 0 ? price.last() : price.previous_close();
            if (instrument.symbol == symbol && stands > 0) {
              instrument.reference_price = stands;
            }
          }
          after = price.symbol().c_str();
        }
        setup.recorded = page.recorded();
        last_page = page.last_page() || page.prices().empty();
      }
      std::uint64_t cursor = 0;
      while (setup.recorded != 0) {
        const auto answer = ask([&](wire::RpcRequestBody& body) {
          wire::OrderStatusRequest orders;
          orders.market_id(setup.config.market_id);
          orders.open_only(true);
          orders.cursor(cursor);
          body.order_status(orders);
        });
        if (!answer) {
          return {};
        }
        if (answer->status() != wire::RpcStatus::RPC_OK) {
          return Failure(
              std::format("the data service does not say what is open in market {}", setup.name));
        }
        const wire::OrderStatusPage& page = answer->body().order_status();
        for (const wire::ExecutionReport& order : dds::reports_of(page)) {
          setup.leftovers.push_back(leftover_from(order));
        }
        cursor = page.next_cursor();
        if (cursor == 0) {
          break;
        }
      }
    }
    return {};
  }

  /// How far each market is recorded, for an engine that has its journal. It does not wait long
  /// for it: the journal is all it needs, and this only finds one that is not the newest.
  void read_recorded() {
    for (MarketSetup& setup : setups_) {
      const auto answer = ask(
          [&](wire::RpcRequestBody& body) {
            wire::LastPricesRequest prices;
            prices.market_id(setup.config.market_id);
            body.last_prices(prices);
          },
          kRecordPatience);
      if (answer && answer->status() == wire::RpcStatus::RPC_OK) {
        setup.recorded = answer->body().last_prices().recorded();
      } else if (!stopping_) {
        LOG_WARNING(log::logger(),
                    "the data service did not say what it has recorded of market {}: starting "
                    "from the journal as it is",
                    setup.name);
      }
    }
  }

  /// A journal that ends before what the data service has recorded is an old one: its market
  /// would give numbers again that are taken, and what it does then would count as seen.
  [[nodiscard]] std::expected<void, ServiceFailure> check_journal_is_the_newest() const {
    for (const MarketSetup& setup : setups_) {
      const std::uint64_t have = publisher_->outbox(setup.config.market_id)->market_seq();
      if (have < setup.recorded) {
        return Failure(ServiceFailure(
            std::format("the journal in {} is not the newest of market {}: it ends at output {} "
                        "and the data service has recorded {}. Put the newest back, or start "
                        "with an empty data directory: the market goes on from what is recorded, "
                        "and its open orders are cancelled",
                        config_.data_dir.string(), setup.name, have, setup.recorded),
            2));
      }
    }
    return {};
  }

  /// One reader for every market's partition.
  [[nodiscard]] std::expected<void, ServiceFailure> open_order_reader() {
    std::vector<std::string> partitions;
    partitions.reserve(setups_.size());
    for (const MarketSetup& setup : setups_) {
      partitions.push_back(dds::market_partition(setup.config.market_id));
    }
    auto reader = participant_->reader(dds::kOrders, partitions);
    auto bundles = participant_->reader(dds::kOrderBundles, partitions);
    if (!reader || !bundles) {
      return Failure(std::move(!reader ? reader.error() : bundles.error()));
    }
    orders_ = std::move(*reader);
    order_bundles_ = dds::BundleReader<wire::OrderRequestPubSubType>(std::move(*bundles));
    participant_->wake_on_data(orders_, listener_bell_);
    participant_->wake_on_data(order_bundles_.reader(), listener_bell_);
    return {};
  }

  // --- the threads --------------------------------------------------------------

  /// A gateway's requests to one market, which it numbers.
  struct RequestStream {
    std::uint16_t market_id = 0;
    std::uint64_t gateway_id = 0;
    dds::SequenceTracker tracker;
  };

  /// Takes order requests off DDS. Each gateway's requests to a market are a
  /// stream by `gateway_seq`: one seen before is dropped, a gap is counted
  /// and passed over (§ Messaging). A request there is no room for is answered
  /// `exchange busy` and goes no further.
  void run_listener() {
    // Gateways are few: a list, looked through, grown only when a new one appears.
    std::vector<RequestStream> streams;
    streams.reserve(64);
    Counter& repeats = metrics_->counter("dse_engine_requests_repeated_total",
                                         "Order requests delivered a second time, dropped");
    Counter& gaps = metrics_->counter("dse_engine_requests_missing_total",
                                      "Order requests that never arrived, by their numbers");
    Counter& busy = metrics_->counter("dse_engine_requests_refused_busy_total",
                                      "Order requests answered exchange busy");
    const IdleMode mode = idle_mode(config_.idle);
    std::uint32_t misses = 0;
    const auto take_in = [&](const wire::OrderRequest& request) {
      Routed routed;
      if (request.protocol_version() != wire::PROTOCOL_VERSION || !from_wire(request, routed)) {
        return;
      }
      auto stream = std::ranges::find_if(streams, [&](const RequestStream& known) {
        return known.market_id == request.market_id() && known.gateway_id == request.gateway_id();
      });
      if (stream == streams.end()) {
        // The first this engine hears of the gateway: its stream is joined where it is.
        streams.push_back(
            {.market_id = request.market_id(), .gateway_id = request.gateway_id(), .tracker = {}});
        stream = std::prev(streams.end());
        stream->tracker.resume_at(request.gateway_seq());
      }
      const auto seen = stream->tracker.observe(request.gateway_seq());
      if (seen.kind == dds::SequenceTracker::Kind::duplicate) {
        repeats.increment();
        return;
      }
      if (seen.kind == dds::SequenceTracker::Kind::gap) {
        gaps.increment(seen.last_missing - seen.first_missing + 1);
        stream->tracker.resume_at(request.gateway_seq() + 1);
      }
      if (leaving_ || !from_listener_.try_push(routed)) {
        busy.increment();
        refuse_as_busy(routed);
      }
    };
    const auto is_ahead = [&](const wire::OrderRequest& request) {
      return std::ranges::any_of(streams, [&](const RequestStream& known) {
        return known.market_id == request.market_id() && known.gateway_id == request.gateway_id() &&
               request.gateway_seq() > known.tracker.next();
      });
    };
    while (!stopping_) {
      const std::size_t taken =
          orders_.take(take_in) + order_bundles_.take([&](const wire::OrderRequest& request) {
            // A gateway goes over from single requests to bundles when it has found this engine's
            // reader of those: its last single ones may be here and not looked at yet.
            if (is_ahead(request)) {
              orders_.take(take_in);
            }
            take_in(request);
          });
      if (taken != 0) {
        sequencer_idler_.notify();
        misses = 0;
      } else if (mode != IdleMode::spin && (mode == IdleMode::park || ++misses > kListenerLooks)) {
        // Asleep until a request arrives; the limit is for stopping.
        listener_bell_.wait(kListenerWait);
      }
    }
  }

  /// The answer to a request that could not be taken: it never reached a
  /// market, so it is in no stream.
  void refuse_as_busy(const Routed& routed) {
    const Input& input = routed.input;
    if (input.kind == InputKind::admin) {
      return;
    }
    Report report;
    report.gateway_id = input.gateway_id;
    report.account_id = input.account_id;
    report.client_order_id = input.client_order_id;
    report.original_client_order_id = input.original_client_order_id;
    report.order_id = input.order_id;
    report.symbol = input.symbol;
    report.reject_reason = RejectReason::exchange_busy;
    report.order_status = OrderStatus::closed_rejected;
    if (input.kind == InputKind::new_order) {
      report.exec_type = ExecType::rejected;
      report.side = input.side;
      report.type = input.type;
      report.time_in_force = input.time_in_force;
      report.price = input.price;
      report.stop_price = input.stop_price;
      report.quantity = input.quantity;
    } else {
      report.exec_type = ExecType::cancel_rejected;
    }
    const OutputRecord record{
        .timestamp = wall_clock(), .market_id = routed.market_id, .body = report};
    // If even this ring is full the request goes unanswered, and its gateway answers its client.
    [[maybe_unused]] const bool pushed = unnumbered_.try_push(record);
    publisher_idler_.notify();
  }

  void run_sequencer() {
    while (!stopping_) {
      if (sequencer_->poll() != 0) {
        sequencer_idler_.worked();
      } else {
        // Until the next timer is due, unless something arrives first.
        const std::chrono::nanoseconds until_timer{timers_.next_due() - wall_clock()};
        sequencer_idler_.idle(std::min<std::chrono::nanoseconds>(until_timer, kLongestSleep),
                              [this] { return sequencer_has_work(); });
      }
      if (!sequencer_->error().empty()) {
        // The journal cannot be written: nothing more can be acknowledged.
        stop_->fail(std::format("the journal failed: {}", sequencer_->error()));
        return;
      }
      const bool due = journal_->last_durable() - last_snapshot_ >= config_.snapshot_records ||
                       day_closed_.load(std::memory_order_relaxed);
      if (due && sequencer_->settled() && journal_->last_durable() != last_snapshot_) {
        day_closed_ = false;
        take_snapshot();
      }
    }
  }

  /// Asked when the sequencer is about to sleep.
  [[nodiscard]] bool sequencer_has_work() const noexcept {
    if (stopping_ || day_closed_ || !sequencer_->settled() || from_listener_.size() != 0) {
      return true;
    }
    return std::ranges::any_of(
        matching_, [](const auto& thread) { return thread->timer_requests.size() != 0; });
  }

  /// Writes a snapshot between two inputs (§ Matching engine). The sequencer has handed
  /// on everything it stamped and takes nothing while this runs; the matching
  /// threads finish what they were given, the publisher numbers everything
  /// they put out, and what the markets and the numbering are then is what
  /// the journal up to its last record leads to.
  void take_snapshot() {
    const auto settle = [this](std::atomic<bool>& paused) {
      while (!paused && !stopping_) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
      }
    };
    for (const auto& thread : matching_) {
      thread->pause = true;
      thread->idler.notify();
    }
    for (const auto& thread : matching_) {
      settle(thread->paused);
    }
    publisher_pause_ = true;
    publisher_idler_.notify();
    settle(publisher_paused_);
    if (!stopping_) {
      sequencer_->absorb_timer_requests();
      const std::uint64_t at = journal_->last_durable();
      std::vector<std::uint64_t> next;
      next.reserve(owned_.size());
      for (const OwnedMarket* owned : owned_) {
        next.push_back(sequencer_->next_input_seq(owned->market_id()));
      }
      snapshot_state_.clear();
      save_state<OwnedMarket>(owned_, next, timers_, snapshot_state_);
      if (auto written = write_snapshot(snapshot_directory_, at, snapshot_state_); written) {
        last_snapshot_ = at;
        snapshots_written_->increment();
        // Two snapshots are kept; the journal before the older of them is not needed again.
        const std::vector<std::uint64_t> kept = list_snapshots(snapshot_directory_);
        if (kept.size() >= 2) {
          journal_->discard_before(kept[kept.size() - 2] + 1);
        }
        LOG_INFO(log::logger(), "snapshot at journal record {}", at);
      } else {
        // The journal is whole without it; the next one is tried when it is due.
        last_snapshot_ = at;
        LOG_ERROR(log::logger(), "{}", written.error());
      }
    }
    publisher_pause_ = false;
    for (const auto& thread : matching_) {
      thread->pause = false;
    }
  }

  void run_matching(MatchingThread& thread) {
    for (OwnedMarket* owned : thread.markets) {
      [[maybe_unused]] const bool closed = owned->has_just_closed();
    }
    Routed routed;
    const auto match_all = [&] {
      std::size_t matched = 0;
      while (thread.inputs.try_pop(routed)) {
        for (OwnedMarket* owned : thread.markets) {
          if (owned->market_id() == routed.market_id) {
            owned->process(routed.input);
            if (owned->has_just_closed()) {
              day_closed_.store(true, std::memory_order_relaxed);
            }
            break;
          }
        }
        ++matched;
      }
      if (matched != 0) {
        publisher_idler_.notify();
        // The markets may have asked for timers, or a day may have closed.
        sequencer_idler_.notify();
      }
      return matched;
    };
    while (!stopping_) {
      if (match_all() != 0) {
        thread.idler.worked();
      } else {
        thread.idler.idle(kLongestSleep,
                          [&] { return stopping_ || thread.pause || thread.inputs.size() != 0; });
      }
      if (thread.pause) {
        // Nothing is handed on after the pause was asked for: what is there now is all.
        match_all();
        thread.paused = true;
        while (thread.pause && !stopping_) {
          std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        thread.paused = false;
      }
    }
  }

  void run_publisher() {
    std::int64_t status_due = 0;
    OutputRecord unnumbered;
    while (!stopping_) {
      std::size_t work = publisher_->poll();
      while (unnumbered_.try_pop(unnumbered)) {
        publisher_->publish_unnumbered(unnumbered);
        ++work;
      }
      const std::int64_t now = steady_clock();
      work += publisher_->snapshots(now);
      if (now >= status_due) {
        status_due = now + std::chrono::nanoseconds(kStatusInterval).count();
        publish_status();
        mind_changes(now);
      }
      if (work != 0) {
        publisher_idler_.worked();
      } else {
        // Not for long: requests for retransmission and the book snapshots
        // that come due are found by looking.
        publisher_idler_.idle(kPublisherSleep, [this] {
          return stopping_ || publisher_pause_ || unnumbered_.size() != 0 ||
                 std::ranges::any_of(
                     matching_, [](const auto& thread) { return thread->outputs.size() != 0; });
        });
      }
      if (publisher_pause_) {
        // The matching threads are still: when nothing is left to number, all is numbered.
        while (publisher_->poll() != 0) {
        }
        publisher_paused_ = true;
        while (publisher_pause_ && !stopping_) {
          std::this_thread::sleep_for(std::chrono::microseconds(50));
        }
        publisher_paused_ = false;
      }
    }
  }

  /// Says which markets this engine owns and how far each has got, and
  /// watches for another running engine saying the same of one of them.
  void publish_status() {
    wire::EngineStatus status = status_of(wire::EngineHealth::ENGINE_READY);
    for (wire::MarketStatus& market : status.markets()) {
      const Outbox* const outbox = publisher_->outbox(market.market_id());
      // The two enumerations have the same values (`wire.cpp` checks).
      market.phase(static_cast<wire::Phase>(
          static_cast<std::uint32_t>(publisher_->view(market.market_id())->phase())));
      market.market_seq(outbox->market_seq());
      market.md_stream_seq(outbox->market_data_seq());
    }
    [[maybe_unused]] const bool written = status_.write(status);
    if (const auto taken = other_owner(false); taken && !conflict_reported_) {
      conflict_reported_ = true;
      LOG_ERROR(log::logger(), "{}: two engines own it", *taken);
      health_->set_degraded(*taken);
    }
  }

  const Config& config_;
  HealthState* health_;
  MetricsRegistry* metrics_;
  ServiceStop* stop_;
  std::uint64_t engine_id_ = 0;
  std::atomic<bool> stopping_{false};
  std::atomic<bool> ready_{false};
  bool conflict_reported_ = false;

  dds::Bell listener_bell_;  // before the participant, whose threads ring it to its end
  std::unique_ptr<dds::Participant> participant_;
  std::vector<MarketSetup> setups_;
  /// What the data service has said of the markets, all of them; the publisher's thread's once the
  /// engine runs.
  dds::Reader<wire::ReferenceRecord> reference_;
  std::map<std::uint16_t, wire::Market> reference_markets_;
  std::map<std::string, std::uint32_t> revisions_;
  std::map<std::uint16_t, std::map<std::string, wire::Instrument>> reference_instruments_;
  /// A market's record has been changed since it was seeded.
  bool revised_ = false;
  bool reference_new_ = false;
  std::string described_;
  std::int64_t changed_at_ = 0;
  /// No more orders are taken.
  std::atomic<bool> leaving_{false};
  std::vector<std::unique_ptr<MatchingThread>> matching_;
  std::vector<std::unique_ptr<OwnedMarket>> markets_;
  std::vector<OwnedMarket*> owned_;
  TimerQueue timers_{kTimers};
  std::unique_ptr<Journal> journal_;
  SpscRing<Routed> from_listener_{kRingSize};
  SpscRing<OutputRecord> unnumbered_{kTimerRingSize};
  std::unique_ptr<Sequencer<SessionClock>> sequencer_;
  std::filesystem::path snapshot_directory_;
  /// The journal record the newest snapshot is of, or the one the engine started from. The
  /// sequencer's thread's, like the two below.
  std::uint64_t last_snapshot_ = 0;
  std::vector<std::byte> snapshot_state_;
  Counter* snapshots_written_ = nullptr;
  /// Set by a matching thread when a market's trading day ends: a snapshot is due.
  std::atomic<bool> day_closed_{false};
  std::atomic<bool> publisher_pause_{false};
  std::atomic<bool> publisher_paused_{false};
  std::unique_ptr<Publisher> publisher_;
  dds::Reader<wire::OrderRequest> orders_;
  dds::BundleReader<wire::OrderRequestPubSubType> order_bundles_;
  /// To the data service and back, only while the engine starts.
  dds::Writer<wire::ServiceRequest> questions_;
  dds::Reader<wire::ServiceReply> answers_;
  std::uint64_t questions_asked_ = 0;
  dds::Reader<wire::EngineStatus> status_reader_;
  dds::Writer<wire::EngineStatus> status_;

  Idler sequencer_idler_;
  Idler publisher_idler_;
  std::thread starter_;
  std::thread listener_;
  std::thread sequencer_thread_;
  std::thread publisher_thread_;
};

}  // namespace

MarketConfig market_from(const wire::Market& market, std::uint32_t max_orders) {
  MarketConfig config;
  config.market_id = market.market_id();
  config.max_orders = max_orders;
  config.max_gtc_days = market.max_gtc_days();
  config.schedule = dds::schedule_of(market.schedule());
  return config;
}

std::expected<Instrument, std::string> instrument_from(const wire::Instrument& instrument) {
  Instrument made;
  made.symbol = Symbol(instrument.symbol().c_str());
  made.reference_price = instrument.reference_price();
  made.tier = instrument.tier() == 2 ? 2 : 1;
  if (instrument.tick_table().empty() || instrument.tick_table().size() > kMaxTickRules) {
    return std::unexpected(std::format("a tick table has 1 to {} rules", kMaxTickRules));
  }
  for (const wire::TickRule& rule : instrument.tick_table()) {
    if (rule.tick() <= 0 || rule.from_price() < 0 ||
        (made.tick_rules == 0 && rule.from_price() != 0) ||
        (made.tick_rules != 0 &&
         rule.from_price() <= made.tick_table.at(made.tick_rules - 1).from_price)) {
      return std::unexpected("its tick table does not start at 0 and rise");
    }
    made.tick_table.at(made.tick_rules++) = {.from_price = rule.from_price(), .tick = rule.tick()};
  }
  if (made.reference_price <= 0 || made.reference_price > kMaxPrice) {
    return std::unexpected("its reference price is not a price");
  }
  return made;
}

std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_engine(
    const ServiceContext& context) {
  auto engine = std::make_unique<Engine>(context);
  if (auto started = engine->start(); !started) {
    return std::unexpected(ServiceFailure(std::move(started.error())));
  }
  return engine;
}

}  // namespace dse::engine

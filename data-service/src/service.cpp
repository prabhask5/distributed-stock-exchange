#include "dse/data/service.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <thread>
#include <utility>

#include "dse/common/log.hpp"
#include "dse/data/copies.hpp"
#include "dse/data/firms.hpp"
#include "dse/data/firms_told.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/pulse.hpp"
#include "dse/data/recorder.hpp"
#include "dse/data/reference.hpp"
#include "dse/data/retention.hpp"
#include "dse/data/rpc.hpp"
#include "dse/data/seed.hpp"
#include "dse/data/standstill.hpp"
#include "dse/data/store.hpp"
#include "dse/data/world_told.hpp"
#include "dse/dds/node.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"

namespace dse::data {

namespace {

constexpr std::string_view kDatabaseFile = "dse.db";
constexpr std::string_view kNumberFile = "copy-number";
/// An engine that is matched and has not answered for this long does not know this service.
constexpr std::chrono::nanoseconds kUnheardFor = std::chrono::seconds(15);
/// Joining anew interrupts the gateways for a moment: not more often than this.
constexpr std::int64_t kRejoinEvery = 60'000'000'000;
/// What the engines put out is committed this often. Each commit writes the whole of every page it
/// touches, the same few hundred time after time: twenty a second kept a disk busy with terabytes
/// a day. Whoever asks for more recent data has it committed first (`RpcServer`).
/// A little more than a second, for leases are renewed every second and take the rest along.
constexpr std::chrono::milliseconds kRecordedEvery{1'100};
/// A process that stood still for this long may have been let go of by the others: its lease is 5
/// s, and it says a fifth of that before the next that it is there (§ Messaging).
constexpr std::chrono::milliseconds kStoodStillFor{3'500};
/// How the writes went is looked at this often; a batch that took this long is said.
constexpr std::int64_t kWritesSaidEvery = 10'000'000'000;
constexpr std::chrono::milliseconds kSlowBatch{2'000};

std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

std::int64_t steady_now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

std::uint64_t any_number() {
  std::random_device device;
  // What SQLite can hold: 63 bits. And not 0.
  return ((((std::uint64_t{device()} << 32U) | device()) >> 1U)) | 1U;
}

/// The service's thread sleeps on it; Fast DDS rings it when something arrives.
class Bell final : public dds::Waker {
 public:
  void wake() noexcept override {
    {
      const std::scoped_lock lock(mutex_);
      rung_ = true;
    }
    rang_.notify_one();
  }
  void wait(std::chrono::microseconds longest) {
    std::unique_lock lock(mutex_);
    rang_.wait_for(lock, longest, [this] { return rung_; });
    rung_ = false;
  }

 private:
  std::mutex mutex_;
  std::condition_variable rang_;
  bool rung_ = false;
};

/// The data service, by itself or as one of several copies (§ Data service, "Copies"). Whoever
/// leads, or is by itself, records, answers everything and writes; a copy makes the same changes
/// and answers what is only read. One thread does all of it, and the store's writer writes.
class DataService final : public RunningService {
 public:
  explicit DataService(const ServiceContext& context)
      : config_(&context.config),
        health_(&context.health),
        metrics_(&context.metrics),
        stop_(&context.stop),
        held_(&context.metrics.gauge(
            "dse_data_held_messages",
            "Messages of the engines kept aside behind one that is missing")),
        rejoined_(&context.metrics.counter(
            "dse_data_rejoined_total",
            "Times the service joined the exchange anew, the others there and not heard")),
        refused_(&context.metrics.gauge(
            "dse_data_refused_answers",
            "Answers that were not sent because a reader of them has stopped taking any")),
        answered_(&context.metrics.gauge(
            "dse_data_answered",
            "Questions answered since this copy of the data service leads or follows")),
        failed_writes_(&context.metrics.gauge(
            "dse_data_failed_writes", "Writes that the database refused and that are not in it")),
        longest_batch_(
            &context.metrics.gauge("dse_data_longest_batch_ms",
                                   "The longest a batch of writes has taken, in milliseconds")),
        leads_(&context.metrics.gauge("dse_data_leads",
                                      "1 when this copy of the data service leads, or is the "
                                      "only one")),
        in_step_(&context.metrics.gauge("dse_data_copies_in_step",
                                        "Copies that have everything this one has, which leads")) {}
  DataService(const DataService&) = delete;
  DataService& operator=(const DataService&) = delete;
  DataService(DataService&&) = delete;
  DataService& operator=(DataService&&) = delete;

  ~DataService() override {
    stopping_ = true;
    bell_.wake();
    if (thread_.joinable()) {
      thread_.join();
    }
    // DDS first, so that nothing asks for the database while it closes.
    leave_the_others();
    store_.reset();
  }

  [[nodiscard]] std::expected<void, std::string> start() {
    health_->set_starting("database");
    std::error_code failed;
    std::filesystem::create_directories(config_->data_dir, failed);
    if (failed) {
      return std::unexpected(std::format("cannot create the data directory {}: {}",
                                         config_->data_dir.string(), failed.message()));
    }
    file_ = config_->data_dir / kDatabaseFile;
    if (config_->seed_reset) {
      if (auto removed = remove_database(); !removed) {
        return removed;
      }
      LOG_INFO(log::logger(), "DSE_SEED=reset: starting from an empty database");
    }
    // Several addresses to find the others at are several copies: each hosts one of them.
    copied_ = config_->discovery.size() > 1 && config_->discovery_server.has_value();
    if (auto numbered = who_it_is(); !numbered) {
      return numbered;
    }
    if (auto opened = open_store(); !opened) {
      return opened;
    }
    retention_.guest_idle = config_->guest_idle_days * kDay;
    retention_.history = config_->retention_days * kDay;
    retention_.prints = config_->print_days * kDay;
    retention_.bots = config_->bot_history_hours * kHour;
    retention_.reports = config_->account_history;

    if (!copied_) {
      if (store_->point().term != 0) {
        // It was one of several and is by itself now: what it writes from here on no copy has.
        if (auto begun = store_->begin_term(static_cast<std::int64_t>(number_), unix_now());
            !begun) {
          return begun;
        }
      }
      if (auto joined = join(); !joined) {
        return joined;
      }
      if (auto led = lead(); !led) {
        return led;
      }
    } else {
      health_->set_starting("messaging");
      if (auto joined = join(); !joined) {
        return joined;
      }
      health_->set_starting("looking for the other copies");
    }
    thread_ = std::thread([this] { run(); });
    return {};
  }

 private:
  // --- the database ----------------------------------------------------------------

  [[nodiscard]] std::expected<void, std::string> remove_database() const {
    // The database and what SQLite keeps beside it in WAL mode.
    for (const char* const suffix : {"-wal", "-shm", ""}) {
      std::error_code failed;
      std::filesystem::remove(file_.string() + suffix, failed);
      if (failed) {
        return std::unexpected(
            std::format("cannot remove {}{}: {}", file_.string(), suffix, failed.message()));
      }
    }
    return {};
  }

  [[nodiscard]] std::expected<void, std::string> open_store() {
    // What a copy that was away for a while is sent again, rather than the whole database.
    constexpr std::size_t kKeptCommits = std::size_t{128} << 20U;
    auto store = Store::open(file_, {.batch_interval = kRecordedEvery,
                                     .now = unix_now() / 1'000'000'000,
                                     .kept_commits = copied_ ? kKeptCommits : 0});
    if (!store) {
      return std::unexpected(std::move(store.error()));
    }
    store_ = std::move(*store);
    store_->when_written([this](std::int64_t seq) { return wait_for_a_copy(seq); });
    said_ = {};
    return {};
  }

  /// This copy's number, for as long as its volume lives.
  [[nodiscard]] std::expected<void, std::string> who_it_is() {
    const std::filesystem::path kept = config_->data_dir / kNumberFile;
    std::ifstream(kept) >> number_;
    if (number_ == 0) {
      number_ = any_number();
      std::ofstream made(kept);
      made << number_ << '\n';
      made.close();
      if (!made) {
        return std::unexpected(std::format("cannot write {}", kept.string()));
      }
    }
    return {};
  }

  /// The database's reference data, after loading the seed into a database that had none.
  [[nodiscard]] std::expected<Seed, std::string> seeded() {
    auto reference = store_->read([](Database& database) { return read_reference_data(database); });
    if (!reference) {
      return reference;
    }
    const auto seed = read_seed(config_->seed_dir);
    if (!reference->markets.empty()) {
      // What the seed has since: another instrument, or what is to be known of one.
      if (seed) {
        const auto added = store_->write_for_good([&seed](Database& database) {
          return add_from_seed(database, *seed).transform([](std::int64_t) {});
        });
        if (!added) {
          return std::unexpected(
              std::format("cannot add to the reference data: {}", added.error()));
        }
      }
      return store_->read([](Database& database) { return read_reference_data(database); });
    }
    if (!seed) {
      std::string all = "the database has no reference data and the seed cannot be used:";
      for (const std::string& error : seed.error()) {
        all += "\n  " + error;
      }
      return std::unexpected(std::move(all));
    }
    const auto loaded = store_->write_for_good(
        [&seed](Database& database) { return load_seed(database, *seed).transform([](bool) {}); });
    if (!loaded) {
      return std::unexpected(std::format("cannot load the seed: {}", loaded.error()));
    }
    return store_->read([](Database& database) { return read_reference_data(database); });
  }

  // --- its place among the others --------------------------------------------------

  /// Takes this service's place: its participant, with the discovery server if it hosts one, and
  /// what copies say to each other. Again when it has lost that place.
  [[nodiscard]] std::expected<void, std::string> join() {
    leave_the_others();
    dds::ParticipantOptions options = dds::ParticipantOptions::from(*config_);
    // The discovery server it hosts is this participant and not one beside it: the others
    // watch the lease of a server, so they notice when this process is gone (§ Messaging).
    options.serve = config_->discovery_server;
    options.metrics = metrics_;
    auto participant = dds::Participant::create(std::move(options));
    if (!participant) {
      return std::unexpected(std::move(participant.error()));
    }
    participant_ = std::move(*participant);
    // A copy is asked by its number; one by itself is another node at every start.
    auto announcer = dds::NodeAnnouncer::create(*participant_, wire::NodeKind::NODE_DATA_SERVICE,
                                                config_->node_name, copied_ ? number_ : 0);
    if (!announcer) {
      return std::unexpected(std::move(announcer.error()));
    }
    announcer_ = std::make_unique<dds::NodeAnnouncer>(std::move(*announcer));
    auto nodes = participant_->reader(dds::kNodeStatus);
    if (!nodes) {
      return std::unexpected(std::move(nodes.error()));
    }
    nodes_ = std::move(*nodes);
    if (!copied_) {
      return {};
    }
    const std::vector<std::string> shard{dds::shard_partition(config_->shard)};
    auto to_copies = participant_->writer(dds::kCopies, shard.front());
    if (!to_copies) {
      return std::unexpected(std::move(to_copies.error()));
    }
    auto from_copies = participant_->reader(dds::kCopies, shard);
    if (!from_copies) {
      return std::unexpected(std::move(from_copies.error()));
    }
    to_copies_ = *to_copies;
    from_copies_ = std::move(*from_copies);
    participant_->wake_on_data(from_copies_, bell_);
    const auto recorded = store_->read([](Database& database) -> std::uint64_t {
      auto row = database.prepare(
          "SELECT (SELECT COUNT(*) FROM markets) + (SELECT COUNT(*) FROM accounts) + (SELECT"
          " COALESCE(SUM(report_seq), 0) FROM applied)");
      return row && row->step().value_or(false) ? static_cast<std::uint64_t>(row->integer(0)) : 0;
    });
    pulse_ =
        std::make_unique<LeaderPulse>([to = to_copies_](const wire::CopyMessage& message) mutable {
          // One that does not get there is said again.
          [[maybe_unused]] const bool written = to.write(message);
        });
    copies_ = std::make_unique<Copies>(
        CopiesOptions{.id = number_,
                      .life = life_ = any_number(),
                      .of = config_->discovery.size(),
                      .directory = config_->data_dir,
                      .recorded = recorded},
        *store_, [this](const wire::CopyMessage& message) { pulse_->say(message); }, steady_now());
    return {};
  }

  void leave_the_others() {
    leads_now_ = false;
    announcer_.reset();
    rpc_.reset();
    recorder_.reset();
    firms_told_.reset();
    world_told_.reset();
    copies_.reset();
    pulse_.reset();
    publisher_.reset();
    participant_.reset();
  }

  /// From here on this one writes: the reference data, the answers, and the recording from where
  /// the database is.
  [[nodiscard]] std::expected<void, std::string> lead() {
    rpc_.reset();
    // What was recorded is in the database before it is asked how far that is.
    store_->flush();
    const auto reference = seeded();
    if (!reference) {
      return std::unexpected(reference.error());
    }
    LOG_INFO(log::logger(), "database {}: {} markets, {} instruments", file_.string(),
             reference->markets.size(), reference->instruments.size());
    if (!publisher_) {
      auto writer = participant_->writer(dds::kReference);
      if (!writer) {
        return std::unexpected(std::move(writer.error()));
      }
      publisher_ = *writer;
    }
    const auto published = publish_reference_data(*publisher_, *reference);
    if (!published) {
      return std::unexpected(std::format("reference data: {}", published.error()));
    }
    LOG_INFO(log::logger(), "published {} reference records", *published);

    auto rpc = RpcServer::create(*participant_, *store_, config_->shard);
    if (!rpc) {
      return std::unexpected(std::move(rpc.error()));
    }
    rpc_ = std::move(*rpc);
    rpc_->wake(bell_);

    RecorderOptions recording;
    for (const SeedMarket& market : reference->markets) {
      recording.markets.push_back(market.market_id);
    }
    // Different at every start, so that the answers to an earlier life's requests are not taken.
    recording.requester_id = static_cast<std::uint64_t>(steady_now());
    auto told = FirmsTold::create(*participant_);
    if (!told) {
      return std::unexpected(std::move(told.error()));
    }
    recorder_.reset();
    firms_told_ = std::move(*told);
    auto world = WorldTold::create(*participant_, *store_, *reference);
    if (!world) {
      return std::unexpected(std::move(world.error()));
    }
    world_told_ = std::move(*world);
    recording.heard = [this](const wire::ExecutionReport& report) {
      const std::int64_t now = unix_now();
      firms_told_->heard(report, now);
      world_told_->heard(report, now);
    };
    auto recorder = Recorder::create(*participant_, *store_, std::move(recording));
    if (!recorder) {
      return std::unexpected(std::move(recorder.error()));
    }
    recorder_ = std::move(*recorder);
    leads_now_ = true;
    lost_ = 0;
    changes_ = 0;
    board_due_ = 0;
    prune_due_ = 0;
    firms_due_ = 0;
    // The events a crash kept back, then those of each change as it is made.
    rpc_->publish_events();
    health_->set_ready();
    LOG_INFO(log::logger(), "ready");
    return {};
  }

  /// This one leads no more, or is not in step: it answers nobody.
  void stand_down() {
    leads_now_ = false;
    rpc_.reset();
    recorder_.reset();
    firms_told_.reset();
    world_told_.reset();
    if (publisher_) {
      participant_->close(*publisher_);
      publisher_.reset();
    }
  }

  // --- the copies ------------------------------------------------------------------

  void hear_copies() {
    const std::int64_t now = steady_now();
    from_copies_.take([&](const wire::CopyMessage& message) {
      if (message.from_life() != life_) {
        silent_since_ = 0;
        heard_another_ = true;
      }
      copies_->hear(message, now);
    });
    nodes_.take([&](const wire::NodeStatus& node) {
      if (node.kind() == wire::NodeKind::NODE_GATEWAY) {
        copies_->witnessed(node.hears(), now);
      } else if (node.leads() && node.node_id() != number_) {
        copies_->witnessed(node.node_id(), now);
        other_leads_at_ = now;
      }
    });
  }

  /// One that is by itself hears of another data service that leads: one of the two is not to be
  /// there, or has not been told of the other, and both answer and record.
  void mind_another() {
    constexpr std::int64_t kSeenFor = 5'000'000'000;
    constexpr std::int64_t kForgotten = 5'000'000'000;
    const std::int64_t now = steady_now();
    nodes_.take([&](const wire::NodeStatus& node) {
      if (node.kind() == wire::NodeKind::NODE_DATA_SERVICE && node.leads() &&
          node.node_id() != announcer_->node_id()) {
        other_leads_since_ = now - other_leads_at_ < kForgotten ? other_leads_since_ : now;
        other_leads_at_ = now;
      }
    });
    const bool two = other_leads_at_ != 0 && now - other_leads_at_ < kForgotten &&
                     now - other_leads_since_ >= kSeenFor;
    if (two == two_lead_) {
      return;
    }
    two_lead_ = two;
    if (two) {
      LOG_ERROR(log::logger(),
                "another data service leads this exchange too: stop one of them, or give every "
                "component both addresses in DSE_DISCOVERY");
      health_->set_degraded("another data service leads this exchange too");
    } else {
      health_->set_ready();
    }
  }

  /// A commit that someone waits to be told of: it is passed on, and told when a copy has it.
  /// False when this one does not lead any more. Within a call of the service's own thread.
  [[nodiscard]] bool wait_for_a_copy(std::int64_t seq) {
    if (!copies_) {
      return true;
    }
    if (copies_->role() != Copies::Role::leading) {
      return false;  // it led when the turn began: what it still writes is dropped
    }
    if (copies_->kept_by_another(seq)) {
      return true;
    }
    constexpr std::int64_t kLongest = 1'000'000'000;
    const std::int64_t began = steady_now();
    while (copies_->role() == Copies::Role::leading) {
      copies_->tick(steady_now());
      hear_copies();
      if (copies_->kept_by_another(seq)) {
        return true;
      }
      if (steady_now() - began > kLongest) {
        copies_->go_on_without(seq);
      } else {
        bell_.wait(std::chrono::milliseconds(1));
      }
    }
    return false;
  }

  /// Another copy is connected to this one, and nothing of it arrives: they speak four times a
  /// second. A process that takes the place of one that was killed on the same machine can be
  /// deaf like that (§ Messaging). Once in a life: the other may be the one that says nothing.
  [[nodiscard]] bool deaf() {
    constexpr std::int64_t kDeafFor = 6'000'000'000;  // longer than a dead one stays connected
    // Its own writer is connected to its reader too.
    if (heard_another_ || copies_->role() != Copies::Role::looking || from_copies_.matched() < 2) {
      silent_since_ = 0;
      return false;
    }
    const std::int64_t now = steady_now();
    silent_since_ = silent_since_ == 0 ? now : silent_since_;
    return now - silent_since_ >= kDeafFor;
  }

  /// One turn of being one of several: what the others said, and what this one is now.
  [[nodiscard]] std::expected<void, std::string> mind_copies() {
    hear_copies();
    copies_->tick(steady_now());
    if (deaf()) {
      LOG_WARNING(log::logger(),
                  "another copy is connected and nothing is heard of it: joining anew");
      rejoined_->increment();
      heard_another_ = true;
      return join();
    }
    if (copies_->has_a_twin()) {
      std::error_code ignored;
      std::filesystem::remove(config_->data_dir / kNumberFile, ignored);
      return std::unexpected(
          "another copy of the data service has this one's number, for its volume was made from "
          "this one's or this one's from it: started again, this one has a number of its own");
    }
    if (const auto arrived = copies_->arrived()) {
      stand_down();
      store_.reset();
      if (auto removed = remove_database(); !removed) {
        return removed;
      }
      std::error_code failed;
      std::filesystem::rename(*arrived, file_, failed);
      if (failed) {
        return std::unexpected(
            std::format("cannot put the leader's database in place: {}", failed.message()));
      }
      if (auto opened = open_store(); !opened) {
        return opened;
      }
      copies_->reopened(*store_);
    }
    const Copies::Role role = copies_->role();
    in_step_->set(static_cast<std::int64_t>(copies_->copies_in_step()));
    if (role == Copies::Role::leading) {
      return leads_now_ ? std::expected<void, std::string>{} : lead();
    }
    if (leads_now_ || (rpc_ && !copies_->in_step())) {
      stand_down();
    }
    if (copies_->in_step()) {
      if (!rpc_) {
        auto rpc = RpcServer::create(*participant_, *store_, config_->shard, number_);
        if (!rpc) {
          return std::unexpected(std::move(rpc.error()));
        }
        rpc_ = std::move(*rpc);
        rpc_->wake(bell_);
        health_->set_ready();
        LOG_INFO(log::logger(), "ready: a copy, which answers what is only read");
      }
    } else {
      health_->set_starting(copies_->outdated()
                                ? "the leading copy is a newer version: this one waits for its own"
                            : role == Copies::Role::following ? "copying the database"
                            : other_leads_at_ != 0 && steady_now() - other_leads_at_ < 3'000'000'000
                                ? "another data service leads, which was not told of this one"
                                : "looking for the other copies");
    }
    return {};
  }

  /// Told to stop: the copy that has everything leads from here on, and need not find out by this
  /// one's silence.
  void hand_over() {
    if (!copies_ || copies_->has_a_twin()) {
      return;
    }
    rpc_.reset();
    recorder_.reset();
    store_->flush();
    constexpr std::int64_t kLongest = 4'000'000'000;
    const std::int64_t began = steady_now();
    while (!copies_->leave(steady_now()) && steady_now() - began < kLongest) {
      hear_copies();
      bell_.wait(std::chrono::milliseconds(1));
    }
    [[maybe_unused]] const bool heard =
        to_copies_.wait_for_acknowledgments(std::chrono::milliseconds(500));
  }

  // --- the thread ------------------------------------------------------------------

  void run() {
    while (!stopping_) {
      health_->beat();
      if (standstill_.happened()) {
        // The others have let go of it meanwhile, and it does not hear them (§ Messaging). Before
        // it thinks anything of their silence.
        LOG_WARNING(log::logger(), "this process stood still for seconds: joining anew");
        if (!join_anew()) {
          return;
        }
      }
      if (copies_) {
        if (const auto minded = mind_copies(); !minded) {
          stop_->fail(minded.error());
          return;
        }
      } else {
        mind_another();
      }
      if (leads_now_) {
        keep_house();
      }
      bell_.wait(std::chrono::milliseconds(5));
      // After a while without anyone to answer there are many who ask, each perhaps for a commit:
      // the others must hear meanwhile that this one is there.
      constexpr std::chrono::milliseconds kAnswering{100};
      const auto began = std::chrono::steady_clock::now();
      if (rpc_ && rpc_->poll(kAnswering) != 0 &&
          std::chrono::steady_clock::now() - began >= kAnswering) {
        bell_.wake();
      }
      const std::int64_t turn = steady_now();
      if (leads_now_ && copies_ && copies_->role() != Copies::Role::leading) {
        continue;  // another leads since, as it was found while someone waited for a commit
      }
      if (leads_now_) {
        if (const std::uint64_t now_changes = rpc_->account_changes(); now_changes != changes_) {
          changes_ = now_changes;
          rpc_->publish_events();
        }
        recorder_->poll(turn);
        held_->set(static_cast<std::int64_t>(recorder_->held()));
      }
      refused_->set(rpc_ ? static_cast<std::int64_t>(rpc_->refused_replies()) : 0);
      leads_->set(leads_now_ ? 1 : 0);
      if (store_->broken()) {
        // The disk is full, or the file is not to be written: what the engines published since
        // is not in it, and nothing later may be recorded over that. Started again, the
        // service asks for all of it (§ Data service).
        stop_->fail(
            std::format("the database cannot be written: {}", store_->counters().last_error));
        return;
      }
      mind_writes(turn);
      if (leads_now_ && turn >= rejoin_after_ && recorder_->unheard(turn, kUnheardFor)) {
        // This process stood still for longer than its lease, or the network did: the others
        // have let go of it, and it does not know (§ Messaging).
        LOG_WARNING(log::logger(),
                    "the engines are connected and have not answered for {} s: joining anew",
                    std::chrono::duration_cast<std::chrono::seconds>(kUnheardFor).count());
        if (!join_anew()) {
          return;
        }
        continue;
      }
      say_how_it_is(turn);
    }
    hand_over();
  }

  /// False when it cannot, and the service stops.
  [[nodiscard]] bool join_anew() {
    rejoined_->increment();
    rejoin_after_ = steady_now() + kRejoinEvery;
    auto joined = join();
    if (joined && !copied_) {
      joined = lead();
    }
    if (!joined) {
      stop_->fail(std::format("could not join the exchange anew: {}", joined.error()));
    }
    return joined.has_value();
  }

  /// The leaderboard, and letting go of what is not kept: the leader's, with its writes.
  void keep_house() {
    const std::int64_t now = unix_now();
    // The leaderboard, with the next batch of writes: at the start and every 10 s.
    if (now >= board_due_) {
      board_due_ = now + kLeaderboardEvery;
      store_->write([now](Database& database) { return refresh_leaderboard(database, now); });
      // What is let go of (§ Data service, retention): a minute after the start, then hourly.
      if (prune_due_ == 0) {
        prune_due_ = now + kFirstPruneAfter;
      } else if (now >= prune_due_ || prune_on_.exchange(false)) {
        prune_due_ = now + kPruneEvery;
        store_->write([this, now, options = retention_](
                          Database& database) -> std::expected<void, std::string> {
          const auto pruned = prune(database, now, options);
          if (!pruned) {
            return std::unexpected(pruned.error());
          }
          prune_on_ = pruned->guests == options.guests_at_once;
          if (*pruned != Pruned{}) {
            LOG_INFO(log::logger(), "let go of {} idle guests and {} sessions", pruned->guests,
                     pruned->sessions);
          }
          return {};
        });
      }
    }
    // What the simulated traders do: counted with the next batch of writes, told when it is there.
    if (now >= firms_due_ || firms_on_.exchange(false)) {
      firms_due_ = now + kFirmsEvery;
      store_->write([this, now](Database& database) -> std::expected<void, std::string> {
        const auto more = count_firms(database, now);
        if (!more) {
          return std::unexpected(more.error());
        }
        firms_on_ = *more;
        firms_new_ = true;
        return {};
      });
    }
    if (firms_new_.exchange(false)) {
      firms_told_->say(*store_, now);
    }
    firms_told_->floor(now);
    world_told_->turn(now);
    if (world_told_->listing_changed()) {
      // While the market is closed: everybody has the companies as they are now, and the engines
      // take them up.
      if (const auto again = lead(); !again) {
        LOG_ERROR(log::logger(), "the new listing was not told: {}", again.error());
      }
      return;
    }
    // What comes in all day long goes a little at a time, and sooner while there is more.
    if (now >= trim_due_) {
      trim_due_ = now + (trim_on_.exchange(false) ? kTrimOnAfter : kTrimEvery);
      store_->write([this, now](Database& database) -> std::expected<void, std::string> {
        const auto trimmed = trim(database, now, retention_, trimmed_to_);
        if (!trimmed) {
          return std::unexpected(trimmed.error());
        }
        trim_on_ = trimmed->more;
        trimmed_to_ = trimmed->after;
        return {};
      });
    }
  }

  void mind_writes(std::int64_t turn) {
    if (turn < say_after_) {
      return;
    }
    const Store::Counters writes = store_->counters();
    failed_writes_->set(static_cast<std::int64_t>(writes.failed_writes));
    longest_batch_->set(writes.longest.count());
    if (writes.failed_writes != said_.failed_writes) {
      LOG_ERROR(log::logger(), "{} writes failed and are lost, the last with: {}",
                writes.failed_writes - said_.failed_writes, writes.last_error);
    }
    if (writes.longest > said_.longest && writes.longest >= kSlowBatch) {
      LOG_WARNING(log::logger(), "a batch of writes took {} ms: nobody was answered meanwhile",
                  writes.longest.count());
    }
    say_after_ = turn + kWritesSaidEvery;
    said_ = writes;
  }

  /// Its place among the nodes (§ Messaging): what it has recorded and answered.
  void say_how_it_is(std::int64_t turn) {
    std::uint64_t messages = rpc_ ? rpc_->answered() : 0;
    answered_->set(static_cast<std::int64_t>(messages));
    if (leads_now_) {
      const Recorder::Counters counted = recorder_->counters();
      messages += counted.reports + counted.market_data;
      if (counted.lost_reports != lost_) {
        lost_ = counted.lost_reports;
        LOG_ERROR(log::logger(), "{} execution reports are lost: the engine no longer keeps them",
                  lost_);
        health_->set_degraded(std::format("{} execution reports lost", lost_));
      }
    } else if (copies_) {
      messages += static_cast<std::uint64_t>(store_->point().seq);
    }
    announcer_->tick(turn, health_->phase(), {.messages = messages, .leads = leads_now_});
  }

  const Config* config_;
  HealthState* health_;
  MetricsRegistry* metrics_;
  ServiceStop* stop_;
  Gauge* held_;
  Counter* rejoined_;
  Gauge* refused_;
  Gauge* answered_;
  Gauge* failed_writes_;
  Gauge* longest_batch_;
  Gauge* leads_;
  Gauge* in_step_;

  std::filesystem::path file_;
  /// It is one of several, by the addresses it is given.
  bool copied_ = false;
  std::uint64_t number_ = 0;
  /// Which run of it this is, by what copies say to each other.
  std::uint64_t life_ = 0;
  /// Since when another copy has been connected without a word; 0 when none is.
  std::int64_t silent_since_ = 0;
  bool heard_another_ = false;
  /// Another data service that leads, by what it says of itself as a node.
  std::int64_t other_leads_since_ = 0;
  std::int64_t other_leads_at_ = 0;
  bool two_lead_ = false;
  /// Longer-lived than the participant, whose threads ring it.
  Bell bell_;
  std::unique_ptr<Store> store_;
  std::unique_ptr<dds::Participant> participant_;
  std::optional<dds::Writer<wire::ReferenceRecord>> publisher_;
  dds::Writer<wire::CopyMessage> to_copies_;
  dds::Reader<wire::CopyMessage> from_copies_;
  dds::Reader<wire::NodeStatus> nodes_;
  std::unique_ptr<LeaderPulse> pulse_;
  std::unique_ptr<Copies> copies_;
  std::unique_ptr<RpcServer> rpc_;
  /// Longer-lived than the recorder, which tells it what it hears.
  std::unique_ptr<FirmsTold> firms_told_;
  std::unique_ptr<WorldTold> world_told_;
  std::unique_ptr<Recorder> recorder_;
  std::unique_ptr<dds::NodeAnnouncer> announcer_;
  bool leads_now_ = false;

  RetentionOptions retention_;
  std::int64_t board_due_ = 0;
  std::int64_t prune_due_ = 0;
  std::int64_t trim_due_ = 0;
  std::int64_t firms_due_ = 0;
  /// The last count left executions for another at once; and one is done and has not been told.
  std::atomic<bool> firms_on_{false};
  std::atomic<bool> firms_new_{false};
  /// The last trim left something to let go of.
  std::atomic<bool> trim_on_{false};
  /// The last pass over the idle guests left some: the next one is with the next leaderboard.
  std::atomic<bool> prune_on_{false};
  /// Where it left the people's accounts. The store's writer's own.
  std::int64_t trimmed_to_ = 0;

  std::uint64_t lost_ = 0;
  std::uint64_t changes_ = 0;
  std::int64_t rejoin_after_ = 0;
  Standstill standstill_{kStoodStillFor};
  Store::Counters said_;
  std::int64_t say_after_ = 0;
  std::thread thread_;
  std::atomic<bool> stopping_{false};
};

}  // namespace

int rebuild_command(const Config& config, std::string& output, std::string& error) {
  const std::filesystem::path file = config.data_dir / kDatabaseFile;
  if (!std::filesystem::exists(file)) {
    error = std::format("there is no database at {}", file.string());
    return 1;
  }
  auto database = Database::open(file);
  if (!database) {
    error = database.error();
    return 1;
  }
  const auto consistent = ledger_is_consistent(*database);
  if (consistent && *consistent) {
    output = "balances and positions match the executions\n";
    return 0;
  }
  const auto rebuilt = consistent
                           ? database->transaction([&]() -> std::expected<void, std::string> {
                               if (auto done = rebuild(*database); !done) {
                                 return done;
                               }
                               return changed_beside_copies(*database, unix_now());
                             })
                           : std::unexpected(consistent.error());
  if (!rebuilt) {
    error = rebuilt.error();
    return 1;
  }
  output = "balances and positions did not match the executions and were rebuilt\n";
  return 0;
}

std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_data_service(
    const ServiceContext& context) {
  auto service = std::make_unique<DataService>(context);
  if (auto started = service->start(); !started) {
    return std::unexpected(ServiceFailure(std::move(started.error())));
  }
  return service;
}

}  // namespace dse::data

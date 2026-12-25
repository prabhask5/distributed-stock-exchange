#include "dse/data/service.hpp"

#include <atomic>
#include <chrono>
#include <format>
#include <memory>
#include <thread>

#include "dse/common/log.hpp"
#include "dse/data/leaderboard.hpp"
#include "dse/data/ledger.hpp"
#include "dse/data/recorder.hpp"
#include "dse/data/reference.hpp"
#include "dse/data/retention.hpp"
#include "dse/data/rpc.hpp"
#include "dse/data/seed.hpp"
#include "dse/data/store.hpp"
#include "dse/dds/node.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"

namespace dse::data {

namespace {

constexpr std::string_view kDatabaseFile = "dse.db";
/// An engine that is matched and has not answered for this long does not know this service.
constexpr std::chrono::nanoseconds kUnheardFor = std::chrono::seconds(15);
/// Joining anew interrupts the gateways for a moment: not more often than this.
constexpr std::int64_t kRejoinEvery = 60'000'000'000;
/// How the writes went is looked at this often; a batch that took this long is said.
constexpr std::int64_t kWritesSaidEvery = 10'000'000'000;
constexpr std::chrono::milliseconds kSlowBatch{2'000};

class DataService final : public RunningService {
 public:
  DataService() = default;
  DataService(const DataService&) = delete;
  DataService& operator=(const DataService&) = delete;
  DataService(DataService&&) = delete;
  DataService& operator=(DataService&&) = delete;

  ~DataService() override {
    stopping_ = true;
    if (rpc_thread_.joinable()) {
      rpc_thread_.join();
    }
    // DDS first, so that nothing asks for the database while it closes.
    rpc_.reset();
    recorder_.reset();
    participant_.reset();
    store_.reset();
  }

  [[nodiscard]] std::expected<void, std::string> start(const ServiceContext& context) {
    const Config& config = context.config;
    quill::Logger* const logger = log::logger();

    context.health.set_starting("database");
    std::error_code failed;
    std::filesystem::create_directories(config.data_dir, failed);
    if (failed) {
      return std::unexpected(std::format("cannot create the data directory {}: {}",
                                         config.data_dir.string(), failed.message()));
    }
    const std::filesystem::path file = config.data_dir / kDatabaseFile;
    if (config.seed_reset) {
      // The database and what SQLite keeps beside it in WAL mode.
      for (const char* const suffix : {"", "-wal", "-shm"}) {
        std::filesystem::remove(file.string() + suffix, failed);
        if (failed) {
          return std::unexpected(
              std::format("cannot remove {}{}: {}", file.string(), suffix, failed.message()));
        }
      }
      LOG_INFO(logger, "DSE_SEED=reset: starting from an empty database");
    }
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    auto store = Store::open(file, {.now = now});
    if (!store) {
      return std::unexpected(std::move(store.error()));
    }
    store_ = std::move(*store);

    auto reference = seeded(config);
    if (!reference) {
      return std::unexpected(std::move(reference.error()));
    }
    LOG_INFO(logger, "database {}: {} markets, {} instruments", file.string(),
             reference->markets.size(), reference->instruments.size());

    retention_.guest_idle = context.config.guest_idle_days * kDay;
    retention_.history = context.config.retention_days * kDay;
    retention_.prints = context.config.print_days * kDay;
    retention_.bots = context.config.bot_history_hours * kHour;
    retention_.reports = context.config.account_history;

    context.health.set_starting("messaging");
    if (auto joined = join(config, context.metrics); !joined) {
      return joined;
    }
    Gauge& held = context.metrics.gauge(
        "dse_data_held_messages", "Messages of the engines kept aside behind one that is missing");
    Counter& rejoined =
        context.metrics.counter("dse_data_rejoined_total",
                                "Times the service joined the exchange anew, its engines there "
                                "but not answering");

    Gauge& refused = context.metrics.gauge(
        "dse_data_refused_answers",
        "Answers that were not sent because a reader of them has stopped taking any");

    Gauge& failed_writes = context.metrics.gauge(
        "dse_data_failed_writes", "Writes that the database refused and that are not in it");
    Gauge& longest_batch = context.metrics.gauge(
        "dse_data_longest_batch_ms", "The longest a batch of writes has taken, in milliseconds");

    rpc_thread_ = std::thread([this, failed_writes = &failed_writes, longest_batch = &longest_batch,
                               health = &context.health, held = &held, rejoined = &rejoined,
                               refused = &refused, config = &context.config,
                               metrics = &context.metrics, stop = &context.stop] {
      std::uint64_t lost = 0;
      std::int64_t rejoin_after = 0;
      // The events a crash kept back, then those of each change as it is made.
      rpc_->publish_events();
      std::uint64_t changes = 0;
      std::int64_t board_due = 0;
      std::int64_t prune_due = 0;
      std::int64_t trim_due = 0;
      Store::Counters said;
      std::int64_t say_after = 0;
      while (!stopping_) {
        health->beat();
        // The leaderboard, with the next batch of writes: at the start and every 10 s.
        if (const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::system_clock::now().time_since_epoch())
                                         .count();
            now >= board_due) {
          board_due = now + kLeaderboardEvery;
          store_->write([now](Database& database) { return refresh_leaderboard(database, now); });
          // What is let go of (spec 06, retention): a minute after the start, then hourly.
          if (prune_due == 0) {
            prune_due = now + kFirstPruneAfter;
          } else if (now >= prune_due || prune_on_.exchange(false)) {
            prune_due = now + kPruneEvery;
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
        // What comes in all day long goes a little at a time, and sooner while there is more.
        if (const std::int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::system_clock::now().time_since_epoch())
                                         .count();
            now >= trim_due) {
          trim_due = now + (trim_on_.exchange(false) ? kTrimOnAfter : kTrimEvery);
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
        if (rpc_->wait(std::chrono::milliseconds(5))) {
          rpc_->poll();
        }
        if (const std::uint64_t now_changes = rpc_->account_changes(); now_changes != changes) {
          changes = now_changes;
          rpc_->publish_events();
        }
        const std::int64_t turn = std::chrono::steady_clock::now().time_since_epoch().count();
        recorder_->poll(turn);
        held->set(static_cast<std::int64_t>(recorder_->held()));
        refused->set(static_cast<std::int64_t>(rpc_->refused_replies()));
        if (store_->broken()) {
          // The disk is full, or the file is not to be written: what the engines published since
          // is not in it, and nothing later may be recorded over that. Started again, the
          // service asks for all of it (spec 06).
          stop->fail(
              std::format("the database cannot be written: {}", store_->counters().last_error));
          return;
        }
        if (turn >= say_after) {
          const Store::Counters writes = store_->counters();
          failed_writes->set(static_cast<std::int64_t>(writes.failed_writes));
          longest_batch->set(writes.longest.count());
          if (writes.failed_writes != said.failed_writes) {
            LOG_ERROR(log::logger(), "{} writes failed and are lost, the last with: {}",
                      writes.failed_writes - said.failed_writes, writes.last_error);
          }
          if (writes.longest > said.longest && writes.longest >= kSlowBatch) {
            LOG_WARNING(log::logger(),
                        "a batch of writes took {} ms: nobody was answered meanwhile",
                        writes.longest.count());
          }
          say_after = turn + kWritesSaidEvery;
          said = writes;
        }
        if (turn >= rejoin_after && recorder_->unheard(turn, kUnheardFor)) {
          // This process stood still for longer than its lease, or the network did: the others
          // have let go of it, and it does not know (spec 03).
          LOG_WARNING(log::logger(),
                      "the engines are connected and have not answered for {} s: joining anew",
                      std::chrono::duration_cast<std::chrono::seconds>(kUnheardFor).count());
          rejoined->increment();
          if (const auto joined = join(*config, *metrics); !joined) {
            stop->fail(std::format("could not join the exchange anew: {}", joined.error()));
            return;
          }
          rejoin_after = std::chrono::steady_clock::now().time_since_epoch().count() + kRejoinEvery;
          lost = 0;
          changes = 0;
          rpc_->publish_events();
          continue;
        }
        // Its place among the nodes (spec 03): what it has recorded and answered.
        const Recorder::Counters counted = recorder_->counters();
        announcer_->tick(std::chrono::steady_clock::now().time_since_epoch().count(),
                         health->phase(),
                         {.messages = counted.reports + counted.market_data + rpc_->answered()});
        if (const std::uint64_t now_lost = recorder_->counters().lost_reports; now_lost != lost) {
          lost = now_lost;
          LOG_ERROR(log::logger(), "{} execution reports are lost: the engine no longer keeps them",
                    lost);
          health->set_degraded(std::format("{} execution reports lost", lost));
        }
      }
    });

    context.health.set_ready();
    LOG_INFO(logger, "ready");
    return {};
  }

 private:
  /// Takes this service's place among the others: its participant, with the discovery server if
  /// it hosts one, the reference data, the answers and the recording from where the database is.
  /// Again when it has lost that place.
  [[nodiscard]] std::expected<void, std::string> join(const Config& config,
                                                      MetricsRegistry& metrics) {
    // What there was goes first: the discovery server's address is to be had once.
    announcer_.reset();
    rpc_.reset();
    recorder_.reset();
    participant_.reset();
    // What was recorded is in the database before it is asked how far that is.
    store_->flush();
    const auto reference =
        store_->read([](Database& database) { return read_reference_data(database); });
    if (!reference) {
      return std::unexpected(reference.error());
    }
    dds::ParticipantOptions options = dds::ParticipantOptions::from(config);
    // The discovery server it hosts is this participant and not one beside it: the others
    // watch the lease of a server, so they notice when this process is gone (spec 03).
    options.serve = config.discovery_server;
    options.metrics = &metrics;
    auto participant = dds::Participant::create(std::move(options));
    if (!participant) {
      return std::unexpected(std::move(participant.error()));
    }
    participant_ = std::move(*participant);

    auto writer = participant_->writer(dds::kReference);
    if (!writer) {
      return std::unexpected(std::move(writer.error()));
    }
    const auto published = publish_reference_data(*writer, *reference);
    if (!published) {
      return std::unexpected(std::format("reference data: {}", published.error()));
    }
    LOG_INFO(log::logger(), "published {} reference records", *published);

    auto rpc = RpcServer::create(*participant_, *store_, config.shard);
    if (!rpc) {
      return std::unexpected(std::move(rpc.error()));
    }
    rpc_ = std::move(*rpc);

    RecorderOptions recording;
    for (const SeedMarket& market : reference->markets) {
      recording.markets.push_back(market.market_id);
    }
    // Different at every start, so that the answers to an earlier life's requests are not taken.
    recording.requester_id =
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    auto recorder = Recorder::create(*participant_, *store_, std::move(recording));
    if (!recorder) {
      return std::unexpected(std::move(recorder.error()));
    }
    recorder_ = std::move(*recorder);

    auto announcer = dds::NodeAnnouncer::create(*participant_, wire::NodeKind::NODE_DATA_SERVICE,
                                                config.node_name);
    if (!announcer) {
      return std::unexpected(std::move(announcer.error()));
    }
    announcer_ = std::make_unique<dds::NodeAnnouncer>(std::move(*announcer));
    return {};
  }

  /// The database's reference data, after loading the seed into a database that had none.
  [[nodiscard]] std::expected<Seed, std::string> seeded(const Config& config) {
    auto reference = store_->read([](Database& database) { return read_reference_data(database); });
    if (!reference || !reference->markets.empty()) {
      return reference;
    }
    const auto seed = read_seed(config.seed_dir);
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

  std::unique_ptr<Store> store_;
  std::unique_ptr<dds::Participant> participant_;
  std::unique_ptr<RpcServer> rpc_;
  std::unique_ptr<Recorder> recorder_;
  std::unique_ptr<dds::NodeAnnouncer> announcer_;
  RetentionOptions retention_;
  /// The last trim left something to let go of.
  std::atomic<bool> trim_on_{false};
  /// The last pass over the idle guests left some: the next one is with the next leaderboard.
  std::atomic<bool> prune_on_{false};
  /// Where it left the people's accounts. The store's writer's own.
  std::int64_t trimmed_to_ = 0;
  std::thread rpc_thread_;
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
  if (const auto rebuilt = consistent ? rebuild(*database) : std::unexpected(consistent.error());
      !rebuilt) {
    error = rebuilt.error();
    return 1;
  }
  output = "balances and positions did not match the executions and were rebuilt\n";
  return 0;
}

std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_data_service(
    const ServiceContext& context) {
  auto service = std::make_unique<DataService>();
  if (auto started = service->start(context); !started) {
    return std::unexpected(ServiceFailure(std::move(started.error())));
  }
  return service;
}

}  // namespace dse::data

#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fastdds/dds/core/ReturnCode.hpp>
#include <fastdds/dds/core/status/PublicationMatchedStatus.hpp>
#include <fastdds/dds/core/status/SubscriptionMatchedStatus.hpp>
#include <fastdds/dds/publisher/DataWriter.hpp>
#include <fastdds/dds/subscriber/DataReader.hpp>
#include <fastdds/dds/subscriber/SampleInfo.hpp>
#include <fastdds/dds/topic/TypeSupport.hpp>

#include "dse/common/config.hpp"
#include "dse/common/metrics.hpp"
#include "dse/common/net.hpp"
#include "dse/dds/topics.hpp"
#include "dse/dds/wire.hpp"

/// The exchange's use of Fast DDS (§ Messaging): one participant per process that
/// finds its peers through a Discovery Server, and typed writers and readers
/// whose quality of service comes from the topic table.
namespace dse::dds {

/// Turns a host name into IPv4 addresses, as text; empty when it has none now.
using Resolver = std::function<std::vector<std::string>(const std::string& host)>;

/// The system's resolver; a numeric address resolves to itself.
[[nodiscard]] std::vector<std::string> resolve_host(const std::string& host);

/// The addresses of a discovery server named `host`, looked up with `lookup`.
/// In a Swarm, `tasks.<service>` names the service's containers themselves,
/// and those are preferred to the service's virtual address: a datagram flow
/// to a virtual address stays bound to the container it first reached, even
/// after that container is gone (§ Messaging).
[[nodiscard]] std::vector<std::string> resolve_discovery_host(const std::string& host,
                                                              const Resolver& lookup);

/// `resolve_discovery_host` with the system's resolver.
[[nodiscard]] std::vector<std::string> resolve_discovery_host(const std::string& host);

/// The address of the local interface that traffic to `address` leaves by,
/// or nothing when there is no route to it.
[[nodiscard]] std::optional<std::string> local_address_towards(const std::string& address);

/// A type whose messages may be longer than this build knows. Fast DDS gives the messages of a
/// type that says it is bounded exactly the bytes its longest can have, and drops what a later
/// release has made longer with a field at its end (§ Messaging). Room for the longest this build
/// knows is set aside all the same: only a longer one takes memory when it comes.
template <class Support>
class MayGrow final : public Support {
 public:
  [[nodiscard]] bool is_bounded() const override { return false; }
};

struct ParticipantOptions {
  std::uint32_t domain_id = 0;
  /// The discovery servers; names are resolved now and again whenever fewer
  /// servers answer than are listed.
  std::vector<SocketAddress> discovery;
  /// This participant is itself a discovery server, at this address (one of
  /// `discovery` may be the same address: it is then not a server to reach).
  /// The others watch a server's lease themselves and one another's only
  /// through a server (§ Messaging), so a process that hosts the server has to
  /// be the server, or its end would go unnoticed when both end together.
  std::optional<SocketAddress> serve;
  /// Shown to peers; the node name.
  std::string name;
  /// Interface names or addresses to announce and use; empty chooses the
  /// interfaces that reach the discovery servers (all when those are local).
  std::vector<std::string> interfaces;
  std::uint32_t max_message = 1400;
  DdsTransport transport = DdsTransport::udp;
  /// How long a silent peer, or discovery server, is still taken to be there.
  std::chrono::milliseconds lease{5000};
  Resolver resolver = [](const std::string& host) { return resolve_discovery_host(host); };
  /// Where `dse_dds_discovery_servers` and `dse_dds_participants` are registered, if anywhere.
  MetricsRegistry* metrics = nullptr;
  /// Whether shared memory carries traffic between participants on one host. A
  /// process that is killed can leave it locked, and then holds up the others.
  bool shared_memory = false;
  /// For tests of the reliability settings: the share of the UDP datagrams
  /// this participant sends that are dropped instead, whatever they carry.
  std::uint8_t drop_percent = 0;

  [[nodiscard]] static ParticipantOptions from(const Config& config);
};

/// Selects the samples a reader wants; applied by the writer when it can be
/// (Fast DDS filters at the writer for up to 32 filtered readers per writer).
struct ContentFilter {
  /// A DDS SQL condition over the type's fields, parameters as `%0`, `%1`, …
  std::string expression;
  std::vector<std::string> parameters;
  /// The filter class that evaluates it; empty for Fast DDS's own SQL filter,
  /// which costs a writer some hundred microseconds a sample for each such
  /// reader (§ Messaging).
  std::string filter_class;
};

/// The name of the filter class every participant of ours has for
/// `gateway_filter`: it reads `gateway_id` out of the encoded report.
inline constexpr const char* kGatewayFilterClass = "DSE_GATEWAY";

/// The filter of a gateway's execution-report reader: its own reports only.
[[nodiscard]] ContentFilter gateway_filter(std::uint64_t gateway_id);

/// Writes one topic in one partition. A handle: it stays valid as long as the
/// participant that made it.
template <class T>
class Writer {
 public:
  Writer() = default;
  explicit Writer(eprosima::fastdds::dds::DataWriter* writer) noexcept : writer_(writer) {}

  /// False when the sample was not taken. No reader can bring that about:
  /// a history that is full lets go of its oldest sample.
  [[nodiscard]] bool write(const T& sample) noexcept {
    return writer_->write(&sample) == eprosima::fastdds::dds::RETCODE_OK;
  }

  /// How many readers this writer is matched with now.
  [[nodiscard]] std::int32_t matched() const {
    eprosima::fastdds::dds::PublicationMatchedStatus status;
    writer_->get_publication_matched_status(status);
    return status.current_count;
  }

  /// Waits until every matched reliable reader has acknowledged everything written.
  [[nodiscard]] bool wait_for_acknowledgments(std::chrono::milliseconds timeout) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(timeout);
    const auto nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(timeout - seconds);
    return writer_->wait_for_acknowledgments({static_cast<std::int32_t>(seconds.count()),
                                              static_cast<std::uint32_t>(nanoseconds.count())}) ==
           eprosima::fastdds::dds::RETCODE_OK;
  }

  /// Fast DDS's own writer, for `Participant::close`.
  [[nodiscard]] eprosima::fastdds::dds::DataWriter* native() const noexcept { return writer_; }

 private:
  eprosima::fastdds::dds::DataWriter* writer_ = nullptr;
};

/// Something that waits for readers to have samples (a thread asleep in its
/// sockets). `wake` is called from a thread of Fast DDS: it does nothing
/// there but wake the waiter.
class Waker {
 public:
  Waker() = default;
  Waker(const Waker&) = delete;
  Waker& operator=(const Waker&) = delete;
  Waker(Waker&&) = delete;
  Waker& operator=(Waker&&) = delete;
  virtual ~Waker() = default;

  virtual void wake() noexcept = 0;
};

/// What a thread sleeps on until something arrives at one of its readers. What rings while it is
/// awake ends its next sleep at once.
class Bell final : public Waker {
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

/// Reads one topic. A handle: it stays valid as long as the participant that
/// made it. One thread uses a reader at a time.
template <class T>
class Reader {
 public:
  Reader() = default;
  explicit Reader(eprosima::fastdds::dds::DataReader* reader) noexcept : reader_(reader) {}

  /// Hands every sample that has arrived to `handler(const T&)`, in the order
  /// its writer wrote it, and returns how many there were. Does not wait. A
  /// sample that is not `well_formed` is counted in `malformed()` instead.
  /// Never more than `most`: the rest is there for the next time.
  template <class Handler>
  std::size_t take(Handler handler, std::size_t most = std::numeric_limits<std::size_t>::max()) {
    std::size_t count = 0;
    eprosima::fastdds::dds::SampleInfo info;
    while (count < most &&
           reader_->take_next_sample(&sample_, &info) == eprosima::fastdds::dds::RETCODE_OK) {
      if (!info.valid_data) {
        continue;
      }
      if (!well_formed(sample_)) {
        ++malformed_;
        continue;
      }
      handler(std::as_const(sample_));
      ++count;
    }
    return count;
  }

  /// How many samples `take` has dropped because a union in them held no branch.
  [[nodiscard]] std::uint64_t malformed() const noexcept { return malformed_; }

  /// Waits until a sample is there to take; false after `timeout` without one.
  [[nodiscard]] bool wait(std::chrono::milliseconds timeout) {
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(timeout);
    const auto nanoseconds =
        std::chrono::duration_cast<std::chrono::nanoseconds>(timeout - seconds);
    return reader_->wait_for_unread_message({static_cast<std::int32_t>(seconds.count()),
                                             static_cast<std::uint32_t>(nanoseconds.count())});
  }

  /// How many writers this reader is matched with now.
  [[nodiscard]] std::int32_t matched() const {
    eprosima::fastdds::dds::SubscriptionMatchedStatus status;
    reader_->get_subscription_matched_status(status);
    return status.current_count;
  }

  /// Fast DDS's own reader, for `Participant::wake_on_data` and `close`.
  [[nodiscard]] eprosima::fastdds::dds::DataReader* native() const noexcept { return reader_; }

 private:
  eprosima::fastdds::dds::DataReader* reader_ = nullptr;
  T sample_;
  std::uint64_t malformed_ = 0;
};

/// This process on the DDS domain: a Discovery Server client.
class Participant {
 public:
  /// Joins the domain. Does not wait for a discovery server: one that is not
  /// there yet, or whose name does not resolve yet, is looked for until found.
  [[nodiscard]] static std::expected<std::unique_ptr<Participant>, std::string> create(
      ParticipantOptions options);

  Participant(const Participant&) = delete;
  Participant& operator=(const Participant&) = delete;
  Participant(Participant&&) = delete;
  Participant& operator=(Participant&&) = delete;
  /// Leaves the domain; every writer and reader made from it ends here.
  ~Participant();

  /// A writer of `topic` in `partition`, which a partitioned topic must name
  /// (`market_partition`, `shard_partition`) and another topic must not.
  template <class Support>
  [[nodiscard]] std::expected<Writer<typename Support::type>, std::string> writer(
      const Topic<Support>& topic, std::string_view partition = {}) {
    return make_writer(topic.description,
                       eprosima::fastdds::dds::TypeSupport(new MayGrow<Support>()), partition)
        .transform([](auto* made) { return Writer<typename Support::type>(made); });
  }

  /// A reader of `topic` in every one of `partitions`, of the samples `filter` selects.
  template <class Support>
  [[nodiscard]] std::expected<Reader<typename Support::type>, std::string> reader(
      const Topic<Support>& topic, std::span<const std::string> partitions = {},
      const ContentFilter* filter = nullptr) {
    return make_reader(topic.description,
                       eprosima::fastdds::dds::TypeSupport(new MayGrow<Support>()), partitions,
                       filter)
        .transform([](auto* made) { return Reader<typename Support::type>(made); });
  }

  /// Ends a writer or a reader before the participant does. A reader that
  /// nobody takes from any more has to be closed: once it is full its writers
  /// keep a whole history for it, which makes each write dearer (§ Messaging).
  template <class T>
  void close(Writer<T>& writer) {
    end(writer.native());
    writer = {};
  }
  template <class T>
  void close(Reader<T>& reader) {
    end(reader.native());
    reader = {};
  }

  /// `waker` is woken whenever a sample arrives at `reader`, from then on
  /// and for as long as the participant lives: it must outlive the
  /// participant. A sample that came before is not announced: the waiter
  /// looks once after asking for this.
  template <class T>
  void wake_on_data(const Reader<T>& reader, Waker& waker) {
    watch(reader.native(), waker);
  }

  /// How many discovery servers answer now.
  [[nodiscard]] std::uint32_t discovery_servers() const noexcept;

  /// How many other participants are known now, discovery servers not counted.
  [[nodiscard]] std::uint32_t peers() const noexcept;

 private:
  struct State;
  explicit Participant(std::unique_ptr<State> state);

  [[nodiscard]] std::expected<eprosima::fastdds::dds::DataWriter*, std::string> make_writer(
      const TopicDescription& topic, eprosima::fastdds::dds::TypeSupport type,
      std::string_view partition);
  void watch(eprosima::fastdds::dds::DataReader* reader, Waker& waker);
  void end(eprosima::fastdds::dds::DataWriter* writer);
  void end(eprosima::fastdds::dds::DataReader* reader);
  [[nodiscard]] std::expected<eprosima::fastdds::dds::DataReader*, std::string> make_reader(
      const TopicDescription& topic, eprosima::fastdds::dds::TypeSupport type,
      std::span<const std::string> partitions, const ContentFilter* filter);

  std::unique_ptr<State> state_;
};

struct DiscoveryServerOptions {
  std::uint32_t domain_id = 0;
  /// Where it listens; `0.0.0.0` is every interface in `interfaces`.
  SocketAddress listen;
  std::string name;
  std::vector<std::string> interfaces;
  std::uint32_t max_message = 1400;
  DdsTransport transport = DdsTransport::udp;
  std::chrono::milliseconds lease{5000};

  /// The server `DSE_DISCOVERY_SERVER` asks for; nothing when it is `off`.
  [[nodiscard]] static std::optional<DiscoveryServerOptions> from(const Config& config);
};

/// A Discovery Server inside this process (§ Messaging): what the participants of
/// a deployment point `DSE_DISCOVERY` at. It carries no exchange traffic.
class DiscoveryServer {
 public:
  [[nodiscard]] static std::expected<std::unique_ptr<DiscoveryServer>, std::string> start(
      const DiscoveryServerOptions& options);

  DiscoveryServer(const DiscoveryServer&) = delete;
  DiscoveryServer& operator=(const DiscoveryServer&) = delete;
  DiscoveryServer(DiscoveryServer&&) = delete;
  DiscoveryServer& operator=(DiscoveryServer&&) = delete;
  ~DiscoveryServer();

 private:
  struct State;
  explicit DiscoveryServer(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace dse::dds

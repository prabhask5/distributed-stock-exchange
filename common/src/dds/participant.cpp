#include "dse/dds/participant.hpp"

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstring>
#include <format>
#include <map>
#include <mutex>
#include <stop_token>
#include <thread>

#include <fastcdr/Cdr.h>
#include <fastcdr/FastBuffer.h>
#include <fastcdr/exceptions/Exception.h>
#include <fastdds/dds/core/policy/ParameterTypes.hpp>
#include <fastdds/dds/domain/DomainParticipant.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>
#include <fastdds/dds/domain/DomainParticipantListener.hpp>
#include <fastdds/dds/domain/qos/DomainParticipantQos.hpp>
#include <fastdds/dds/publisher/Publisher.hpp>
#include <fastdds/dds/publisher/qos/DataWriterQos.hpp>
#include <fastdds/dds/publisher/qos/PublisherQos.hpp>
#include <fastdds/dds/subscriber/Subscriber.hpp>
#include <fastdds/dds/subscriber/qos/DataReaderQos.hpp>
#include <fastdds/dds/subscriber/qos/SubscriberQos.hpp>
#include <fastdds/dds/topic/ContentFilteredTopic.hpp>
#include <fastdds/dds/topic/IContentFilter.hpp>
#include <fastdds/dds/topic/IContentFilterFactory.hpp>
#include <fastdds/dds/topic/Topic.hpp>
#include <fastdds/rtps/attributes/RTPSParticipantAttributes.hpp>
#include <fastdds/rtps/common/Locator.hpp>
#include <fastdds/rtps/participant/ParticipantDiscoveryInfo.hpp>
#include <fastdds/rtps/transport/TCPv4TransportDescriptor.hpp>
#include <fastdds/rtps/transport/UDPv4TransportDescriptor.hpp>
#include <fastdds/rtps/transport/shared_mem/SharedMemTransportDescriptor.hpp>
#include <fastdds/rtps/transport/test_UDPv4TransportDescriptor.hpp>
#include <fastdds/utils/IPLocator.hpp>

#include "dse/common/log.hpp"

namespace dse::dds {

namespace fdds = eprosima::fastdds::dds;
namespace rtps = eprosima::fastdds::rtps;

namespace {

// How many key values (engines, reference records) a keyed topic holds.
constexpr std::int32_t kKeyedInstances = 16384;
// A lost datagram is repaired at the writer's next heartbeat.
constexpr std::chrono::milliseconds kHeartbeatPeriod{100};
constexpr std::chrono::seconds kResolveInterval{1};
constexpr std::string_view kLoopbackPrefix = "127.";

fdds::Duration_t to_duration(std::chrono::milliseconds time) {
  const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(time);
  const auto nanoseconds = std::chrono::duration_cast<std::chrono::nanoseconds>(time - seconds);
  return {static_cast<std::int32_t>(seconds.count()),
          static_cast<std::uint32_t>(nanoseconds.count())};
}

struct Network {
  std::vector<std::string> interfaces;
  std::uint32_t max_message = 0;
  DdsTransport transport = DdsTransport::udp;
  bool shared_memory = true;
  std::uint8_t drop_percent = 0;
  /// The port a TCP transport listens on; 0 lets the system choose.
  std::uint16_t tcp_port = 0;
};

/// Replaces Fast DDS's built-in transports (which include multicast discovery
/// and every interface) with exactly those of § Messaging.
/// Two sides that both say what their types look like are matched only if the types are the very
/// same, so a field added at the end would part a new service from an old one (§ Messaging).
/// Without that a reader and a writer go by the type's name.
void leave_types_out(fdds::DomainParticipantQos& qos) {
  qos.properties().properties().emplace_back(fdds::parameter_policy_type_propagation, "disabled");
}

void set_transports(fdds::DomainParticipantQos& qos, const Network& network) {
  qos.transport().use_builtin_transports = false;
  if (network.shared_memory) {
    qos.transport().user_transports.push_back(
        std::make_shared<rtps::SharedMemTransportDescriptor>());
  }
  std::shared_ptr<rtps::SocketTransportDescriptor> socket;
  if (network.transport == DdsTransport::tcp) {
    auto tcp = std::make_shared<rtps::TCPv4TransportDescriptor>();
    tcp->add_listener_port(network.tcp_port);
    socket = std::move(tcp);
  } else {
    if (network.drop_percent > 0) {
      auto lossy = std::make_shared<rtps::test_UDPv4TransportDescriptor>();
      lossy->percentageOfMessagesToDrop = network.drop_percent;
      socket = std::move(lossy);
    } else {
      socket = std::make_shared<rtps::UDPv4TransportDescriptor>();
    }
    socket->maxMessageSize = network.max_message;
  }
  for (const std::string& interface : network.interfaces) {
    socket->interface_allowlist.emplace_back(interface);
  }
  qos.transport().user_transports.push_back(std::move(socket));
}

rtps::Locator_t locator_for(DdsTransport transport, const std::string& address,
                            std::uint16_t port) {
  rtps::Locator_t locator;
  rtps::IPLocator::setIPv4(locator, address);
  rtps::IPLocator::setPhysicalPort(locator, port);
  if (transport == DdsTransport::tcp) {
    locator.kind = LOCATOR_KIND_TCPv4;
    rtps::IPLocator::setLogicalPort(locator, port);
  } else {
    locator.kind = LOCATOR_KIND_UDPv4;
  }
  return locator;
}

constexpr std::chrono::milliseconds kClientSyncPeriod{50};

void set_discovery_times(rtps::DiscoverySettings& discovery, std::chrono::milliseconds lease) {
  discovery.leaseDuration = to_duration(lease);
  discovery.leaseDuration_announcementperiod = to_duration(lease / 5);
  // How often a client asks its servers for what it has yet to hear (450 ms by default): what a
  // starting service waits for its peers is a few of these.
  discovery.discoveryServer_client_syncperiod = to_duration(kClientSyncPeriod);
}

/// A new sample gets its memory before the oldest gives up its own, and one that is on its way to a
/// reader that asked for it again keeps it until it is sent. Fast DDS has one to spare, and refuses
/// the new sample when that is gone: so many datagrams' worth never are on their way at once.
constexpr std::int32_t kSpareSamples = 256;

/// Memory for this many samples of a keyed topic is taken at the start, and more as there are more:
/// each is as large as the largest sample of the type. Its history has room for far more key values
/// than there are, so a new sample never waits for an old one's and none are kept to spare.
constexpr std::int32_t kKeyedSamplesAtFirst = 16;

void set_history(fdds::HistoryQosPolicy& history, fdds::ResourceLimitsQosPolicy& limits,
                 const TopicDescription& topic, bool keep_all) {
  const std::int32_t per_instance = topic.history_depth;
  const std::int32_t instances = topic.keyed ? kKeyedInstances : 1;
  history.kind = keep_all ? fdds::KEEP_ALL_HISTORY_QOS : fdds::KEEP_LAST_HISTORY_QOS;
  history.depth = topic.history_depth;
  limits.max_instances = instances;
  limits.max_samples_per_instance = per_instance;
  limits.max_samples = instances * per_instance;
  limits.allocated_samples =
      std::min(topic.keyed ? kKeyedSamplesAtFirst : limits.allocated_samples, limits.max_samples);
}

fdds::DataWriterQos writer_qos(const TopicDescription& topic) {
  fdds::DataWriterQos qos;
  qos.reliability().kind = topic.reliability == Reliability::reliable
                               ? fdds::RELIABLE_RELIABILITY_QOS
                               : fdds::BEST_EFFORT_RELIABILITY_QOS;
  qos.durability().kind = topic.durability == Durability::transient_local
                              ? fdds::TRANSIENT_LOCAL_DURABILITY_QOS
                              : fdds::VOLATILE_DURABILITY_QOS;
  set_history(qos.history(), qos.resource_limits(), topic, false);
  qos.resource_limits().extra_samples = topic.keyed ? 1 : kSpareSamples;
  // Written in the caller's thread; a sample larger than a datagram is fragmented all the same.
  qos.publish_mode().kind = fdds::SYNCHRONOUS_PUBLISH_MODE;
  // Said although it is the default: 1.0.0 and 1.0.1 are matched with nothing else (§ Messaging).
  qos.representation().m_value = {fdds::XCDR_DATA_REPRESENTATION};
  // The wire types are @appendable, which data sharing cannot carry (§ Messaging).
  qos.data_sharing().off();
  qos.reliable_writer_qos().times.heartbeat_period = to_duration(kHeartbeatPeriod);
  qos.reliable_writer_qos().times.nack_response_delay = {0, 0};
  return qos;
}

fdds::DataReaderQos reader_qos(const TopicDescription& topic) {
  fdds::DataReaderQos qos;
  qos.reliability().kind = topic.reader_reliability == Reliability::reliable
                               ? fdds::RELIABLE_RELIABILITY_QOS
                               : fdds::BEST_EFFORT_RELIABILITY_QOS;
  qos.durability().kind = topic.durability == Durability::transient_local
                              ? fdds::TRANSIENT_LOCAL_DURABILITY_QOS
                              : fdds::VOLATILE_DURABILITY_QOS;
  set_history(qos.history(), qos.resource_limits(), topic, topic.reader_keeps_all);
  // Both, so that a later release may write the second (§ Messaging).
  qos.representation().m_value = {fdds::XCDR_DATA_REPRESENTATION, fdds::XCDR2_DATA_REPRESENTATION};
  qos.data_sharing().off();
  qos.reliable_reader_qos().times.heartbeat_response_delay = {0, 0};
  return qos;
}

bool is_discovery_server(const rtps::ParticipantBuiltinTopicData& info) {
  for (const auto& property : info.properties) {
    if (property.first() == fdds::parameter_property_participant_type) {
      const std::string type = property.second();
      return type == rtps::ParticipantType::SERVER || type == rtps::ParticipantType::BACKUP;
    }
  }
  return false;
}

std::string partition_error(const TopicDescription& topic, bool has_partition) {
  if (topic.partitioning == Partitioning::none && has_partition) {
    return std::format("{} is not partitioned", topic.name);
  }
  if (topic.partitioning != Partitioning::none && !has_partition) {
    return std::format("{} needs the partition of a {}", topic.name,
                       topic.partitioning == Partitioning::market ? "market" : "shard");
  }
  return {};
}

}  // namespace

std::string market_partition(std::uint16_t market_id) { return std::format("m{}", market_id); }

std::string shard_partition(std::uint32_t shard) { return std::format("s{}", shard); }
std::string copy_partition(std::uint32_t shard, std::uint64_t copy) {
  return std::format("s{}.{}", shard, copy);
}
std::string gateway_partition(std::uint64_t gateway_id) { return std::format("g{}", gateway_id); }

ContentFilter gateway_filter(std::uint64_t gateway_id) {
  return {.expression = "gateway_id = %0",
          .parameters = {std::to_string(gateway_id)},
          .filter_class = kGatewayFilterClass};
}

namespace {

/// `gateway_id = <id>` over an encoded `ExecutionReport`, read where it is:
/// the fifth of the fields the report begins with, all of fixed size. Fast
/// DDS's own filter for the same condition goes through the type's run-time
/// description for every sample and takes a hundred microseconds over it.
class GatewayFilter final : public fdds::IContentFilter {
 public:
  explicit GatewayFilter(std::uint64_t gateway_id) : gateway_id_(gateway_id) {}
  void set(std::uint64_t gateway_id) noexcept { gateway_id_ = gateway_id; }

  [[nodiscard]] bool evaluate(const SerializedPayload& payload,
                              const FilterSampleInfo& /*sample_info*/,
                              const GUID_t& /*reader_guid*/) const override {
    try {
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): Fast CDR reads chars
      eprosima::fastcdr::FastBuffer buffer(reinterpret_cast<char*>(payload.data), payload.length);
      eprosima::fastcdr::Cdr decoder(buffer, eprosima::fastcdr::Cdr::DEFAULT_ENDIAN);
      decoder.read_encapsulation();
      // market_id, market_seq, stream_seq, timestamp, gateway_id (idl/exec.idl), and before them in
      // XCDR2 the report's length. In XCDR1 market_id is where that is, and the gap after it is as
      // long as both: market_seq is at the same place in either.
      std::uint32_t length = 0;
      std::uint16_t market_id = 0;
      std::uint64_t market_seq = 0;
      std::uint64_t stream_seq = 0;
      std::int64_t timestamp = 0;
      std::uint64_t gateway_id = 0;
      decoder >> length >> market_id >> market_seq >> stream_seq >> timestamp >> gateway_id;
      return gateway_id == gateway_id_;
    } catch (const eprosima::fastcdr::exception::Exception&) {
      // What cannot be read is the reader's to refuse, not the filter's to hide.
      return true;
    }
  }

 private:
  std::uint64_t gateway_id_;
};

class GatewayFilterFactory final : public fdds::IContentFilterFactory {
 public:
  fdds::ReturnCode_t create_content_filter(const char* /*filter_class_name*/, const char* type_name,
                                           const fdds::TopicDataType* /*data_type*/,
                                           const char* /*filter_expression*/,
                                           const ParameterSeq& filter_parameters,
                                           fdds::IContentFilter*& filter_instance) override {
    std::uint64_t gateway_id = 0;
    const std::string_view type = type_name == nullptr ? "" : type_name;
    if (type != "dse::wire::ExecutionReport" || filter_parameters.length() != 1) {
      return fdds::RETCODE_BAD_PARAMETER;
    }
    const std::string_view text = filter_parameters[0];
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), gateway_id);
    if (error != std::errc{} || end != text.data() + text.size()) {
      return fdds::RETCODE_BAD_PARAMETER;
    }
    if (filter_instance != nullptr) {
      // The parameters of a filter that exists are being changed.
      auto* const existing = dynamic_cast<GatewayFilter*>(filter_instance);
      if (existing == nullptr) {
        return fdds::RETCODE_BAD_PARAMETER;
      }
      existing->set(gateway_id);
    } else {
      filter_instance = new GatewayFilter(gateway_id);  // NOLINT(cppcoreguidelines-owning-memory)
    }
    return fdds::RETCODE_OK;
  }

  fdds::ReturnCode_t delete_content_filter(const char* /*filter_class_name*/,
                                           fdds::IContentFilter* filter_instance) override {
    // NOLINTNEXTLINE(cppcoreguidelines-owning-memory): made in `create_content_filter`
    delete dynamic_cast<GatewayFilter*>(filter_instance);
    return fdds::RETCODE_OK;
  }
};

/// One for the process: it has no state, and every participant registers it.
GatewayFilterFactory& gateway_filter_factory() {
  static GatewayFilterFactory factory;
  return factory;
}

}  // namespace

std::vector<std::string> resolve_host(const std::string& host) {
  addrinfo hints{};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_DGRAM;
  addrinfo* results = nullptr;
  if (getaddrinfo(host.c_str(), nullptr, &hints, &results) != 0) {
    return {};
  }
  std::vector<std::string> addresses;
  for (const addrinfo* entry = results; entry != nullptr; entry = entry->ai_next) {
    std::array<char, INET_ADDRSTRLEN> text{};
    sockaddr_in address{};
    std::memcpy(&address, entry->ai_addr, std::min<std::size_t>(entry->ai_addrlen, sizeof address));
    if (inet_ntop(AF_INET, &address.sin_addr, text.data(), text.size()) != nullptr) {
      addresses.emplace_back(text.data());
    }
  }
  freeaddrinfo(results);
  std::ranges::sort(addresses);
  const auto duplicates = std::ranges::unique(addresses);
  addresses.erase(duplicates.begin(), duplicates.end());
  return addresses;
}

std::vector<std::string> resolve_discovery_host(const std::string& host, const Resolver& lookup) {
  in_addr numeric{};
  if (inet_pton(AF_INET, host.c_str(), &numeric) != 1) {
    if (std::vector<std::string> tasks = lookup("tasks." + host); !tasks.empty()) {
      return tasks;
    }
  }
  return lookup(host);
}

std::vector<std::string> resolve_discovery_host(const std::string& host) {
  return resolve_discovery_host(host, resolve_host);
}

std::optional<std::string> local_address_towards(const std::string& address) {
  sockaddr_in remote{};
  remote.sin_family = AF_INET;
  remote.sin_port = htons(9);
  if (inet_pton(AF_INET, address.c_str(), &remote.sin_addr) != 1) {
    return std::nullopt;
  }
  // Connecting a datagram socket sends nothing; it only makes the kernel choose the route.
  const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    return std::nullopt;
  }
  std::optional<std::string> local;
  sockaddr_in chosen{};
  socklen_t length = sizeof chosen;
  std::array<char, INET_ADDRSTRLEN> text{};
  if (connect(fd, reinterpret_cast<const sockaddr*>(&remote), sizeof remote) == 0 &&
      getsockname(fd, reinterpret_cast<sockaddr*>(&chosen), &length) == 0 &&
      inet_ntop(AF_INET, &chosen.sin_addr, text.data(), text.size()) != nullptr) {
    local = text.data();
  }
  close(fd);
  return local;
}

ParticipantOptions ParticipantOptions::from(const Config& config) {
  ParticipantOptions options;
  options.domain_id = config.domain_id;
  options.discovery = config.discovery;
  options.name = config.node_name;
  options.interfaces = config.dds_interfaces;
  options.max_message = config.dds_max_message;
  options.transport = config.dds_transport;
  options.shared_memory = config.dds_shared_memory;
  return options;
}

std::optional<DiscoveryServerOptions> DiscoveryServerOptions::from(const Config& config) {
  if (!config.discovery_server) {
    return std::nullopt;
  }
  DiscoveryServerOptions options;
  options.domain_id = config.domain_id;
  options.listen = *config.discovery_server;
  options.name = config.node_name + ".discovery";
  options.interfaces = config.dds_interfaces;
  options.max_message = config.dds_max_message;
  options.transport = config.dds_transport;
  return options;
}

// --- Participant ---------------------------------------------------------------

namespace {

/// Wakes a waiter when a reader has a sample.
class DataListener final : public fdds::DataReaderListener {
 public:
  explicit DataListener(Waker& waker) : waker_(&waker) {}
  void on_data_available(fdds::DataReader* /*reader*/) override { waker_->wake(); }

 private:
  Waker* waker_;
};

}  // namespace

struct Participant::State : fdds::DomainParticipantListener {
  ParticipantOptions options;
  /// The listeners of the readers that wake someone: as long-lived as the readers.
  std::vector<std::unique_ptr<DataListener>> data_listeners;
  fdds::DomainParticipant* participant = nullptr;
  Gauge* servers_gauge = nullptr;
  Gauge* peers_gauge = nullptr;

  std::mutex mutex;
  /// Every participant known now, and whether it is a discovery server.
  std::map<rtps::GUID_t, bool> known;
  std::map<std::string, fdds::Topic*, std::less<>> topics;
  std::uint64_t filters = 0;
  std::atomic<std::uint32_t> servers{0};
  /// How many of the listed servers are not this participant itself.
  std::atomic<std::size_t> other_servers{0};
  /// With `serve`: the address it resolved to.
  std::string served_address;
  std::atomic<std::uint32_t> peers{0};

  /// The addresses each entry of `options.discovery` last resolved to.
  std::vector<std::vector<std::string>> resolved;
  std::jthread resolver;

  void on_participant_discovery(fdds::DomainParticipant* /*participant*/,
                                rtps::ParticipantDiscoveryStatus status,
                                const rtps::ParticipantBuiltinTopicData& info,
                                bool& should_be_ignored) override {
    should_be_ignored = false;
    const std::scoped_lock lock(mutex);
    switch (status) {
      case rtps::ParticipantDiscoveryStatus::DISCOVERED_PARTICIPANT:
        known.insert_or_assign(info.guid, is_discovery_server(info));
        break;
      case rtps::ParticipantDiscoveryStatus::REMOVED_PARTICIPANT:
      case rtps::ParticipantDiscoveryStatus::DROPPED_PARTICIPANT:
        known.erase(info.guid);
        break;
      case rtps::ParticipantDiscoveryStatus::CHANGED_QOS_PARTICIPANT:
      case rtps::ParticipantDiscoveryStatus::IGNORED_PARTICIPANT:
        return;
    }
    const auto server_count = static_cast<std::uint32_t>(
        std::ranges::count_if(known, [](const auto& entry) { return entry.second; }));
    const auto peer_count = static_cast<std::uint32_t>(known.size()) - server_count;
    servers.store(server_count, std::memory_order_relaxed);
    peers.store(peer_count, std::memory_order_relaxed);
    if (servers_gauge != nullptr) {
      servers_gauge->set(server_count);
      peers_gauge->set(peer_count);
    }
  }

  /// Resolves every discovery address again; an entry that does not resolve
  /// now keeps the addresses it had.
  rtps::LocatorList_t resolve_servers() {
    rtps::LocatorList_t locators;
    resolved.resize(options.discovery.size());
    std::size_t others = 0;
    for (std::size_t i = 0; i < options.discovery.size(); ++i) {
      if (auto addresses = options.resolver(options.discovery[i].host); !addresses.empty()) {
        resolved[i] = std::move(addresses);
      }
      bool other = resolved[i].empty();
      for (const std::string& address : resolved[i]) {
        if (is_self(address, options.discovery[i].port)) {
          continue;
        }
        other = true;
        locators.push_back(locator_for(options.transport, address, options.discovery[i].port));
      }
      others += other ? 1 : 0;
    }
    other_servers.store(others, std::memory_order_relaxed);
    return locators;
  }

  /// Whether `address` and `port` are where this participant serves discovery
  /// itself: its own address, or any address of this host when it serves on all.
  [[nodiscard]] bool is_self(const std::string& address, std::uint16_t port) const {
    if (!options.serve || options.serve->port != port) {
      return false;
    }
    if (address == served_address) {
      return true;
    }
    const auto local = local_address_towards(address);
    return local && *local == address;
  }

  /// § Messaging: addresses are resolved again whenever a server is unreachable,
  /// which the lease (5 s) is what notices.
  void follow_servers(const std::stop_token& stop) {
    std::mutex wait_mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(wait_mutex);
    while (!wake.wait_for(lock, stop, kResolveInterval, [] { return false; }) &&
           !stop.stop_requested()) {
      if (servers.load(std::memory_order_relaxed) >=
          other_servers.load(std::memory_order_relaxed)) {
        continue;
      }
      fdds::DomainParticipantQos qos;
      participant->get_qos(qos);
      rtps::LocatorList_t locators = resolve_servers();
      auto& current = qos.wire_protocol().builtin.discovery_config.m_DiscoveryServers;
      if (locators == current) {
        continue;
      }
      current = std::move(locators);
      const bool updated = participant->set_qos(qos) == fdds::RETCODE_OK;
      if (quill::Logger* const logger = log::logger(); logger != nullptr) {
        if (updated) {
          LOG_INFO(logger, "dds: discovery server addresses changed, now {} of them",
                   current.size());
        } else {
          LOG_ERROR(logger, "dds: could not change the discovery server addresses");
        }
      }
    }
  }
};

Participant::Participant(std::unique_ptr<State> state) : state_(std::move(state)) {}

std::expected<std::unique_ptr<Participant>, std::string> Participant::create(
    ParticipantOptions options) {
  if (options.discovery.empty() && !options.serve) {
    return std::unexpected("dds: no discovery server address");
  }
  for (const SocketAddress& address : options.discovery) {
    if (address.host.contains(':')) {
      return std::unexpected(
          std::format("dds: discovery server {} is not IPv4", to_string(address)));
    }
  }

  auto state = std::make_unique<State>();
  state->options = std::move(options);
  const ParticipantOptions& settings = state->options;

  fdds::DomainParticipantQos qos;
  qos.name(settings.name);
  leave_types_out(qos);
  auto& discovery = qos.wire_protocol().builtin.discovery_config;
  discovery.discoveryProtocol = rtps::DiscoveryProtocol::CLIENT;
  if (settings.serve) {
    const std::vector<std::string> addresses = resolve_host(settings.serve->host);
    if (addresses.empty()) {
      return std::unexpected(std::format("dds: discovery server address {} is not an IPv4 address",
                                         to_string(*settings.serve)));
    }
    state->served_address = addresses.front();
    discovery.discoveryProtocol = rtps::DiscoveryProtocol::SERVER;
    qos.wire_protocol().builtin.metatrafficUnicastLocatorList.push_back(
        locator_for(settings.transport, state->served_address, settings.serve->port));
  }
  discovery.m_DiscoveryServers = state->resolve_servers();
  set_discovery_times(discovery, settings.lease);

  Network network{.interfaces = settings.interfaces,
                  .max_message = settings.max_message,
                  .transport = settings.transport,
                  .shared_memory = settings.shared_memory,
                  .drop_percent = settings.drop_percent,
                  .tcp_port = settings.serve ? settings.serve->port : std::uint16_t{0}};
  if (network.interfaces.empty()) {
    // The interfaces that reach the discovery servers; all of them when a
    // server is on this host or its name does not resolve yet.
    bool restrict = !state->resolved.empty();
    for (const auto& addresses : state->resolved) {
      restrict = restrict && !addresses.empty();
      for (const std::string& address : addresses) {
        if (state->is_self(address, settings.serve ? settings.serve->port : std::uint16_t{0})) {
          // Its own address says nothing of where the others are.
          restrict = false;
          continue;
        }
        const auto local = local_address_towards(address);
        if (!local || local->starts_with(kLoopbackPrefix)) {
          restrict = false;
        } else if (!std::ranges::contains(network.interfaces, *local)) {
          network.interfaces.push_back(*local);
        }
      }
    }
    if (!restrict) {
      network.interfaces.clear();
    }
  }
  set_transports(qos, network);

  if (settings.metrics != nullptr) {
    state->servers_gauge = &settings.metrics->gauge(
        "dse_dds_discovery_servers", "Discovery servers this process is connected to");
    state->peers_gauge = &settings.metrics->gauge(
        "dse_dds_participants", "Other DDS participants this process has discovered");
  }

  state->participant = fdds::DomainParticipantFactory::get_instance()->create_participant(
      settings.domain_id, qos, state.get(), fdds::StatusMask::none());
  if (state->participant == nullptr) {
    return std::unexpected(std::format("dds: could not join domain {}", settings.domain_id));
  }
  // A writer of this participant applies a gateway's filter itself; a reader makes one.
  state->participant->register_content_filter_factory(kGatewayFilterClass,
                                                      &gateway_filter_factory());
  State* const raw = state.get();
  state->resolver = std::jthread([raw](const std::stop_token& stop) { raw->follow_servers(stop); });
  return std::unique_ptr<Participant>(new Participant(std::move(state)));
}

Participant::~Participant() {
  state_->resolver.request_stop();
  state_->resolver.join();
  state_->participant->set_listener(nullptr);
  state_->participant->delete_contained_entities();
  fdds::DomainParticipantFactory::get_instance()->delete_participant(state_->participant);
}

void Participant::watch(fdds::DataReader* reader, Waker& waker) {
  state_->data_listeners.push_back(std::make_unique<DataListener>(waker));
  reader->set_listener(state_->data_listeners.back().get(), fdds::StatusMask::data_available());
}

std::uint32_t Participant::discovery_servers() const noexcept {
  return state_->servers.load(std::memory_order_relaxed);
}

std::uint32_t Participant::peers() const noexcept {
  return state_->peers.load(std::memory_order_relaxed);
}

namespace {

/// The participant's topic of that name, created on first use.
std::expected<fdds::Topic*, std::string> find_topic(
    fdds::DomainParticipant& participant, std::map<std::string, fdds::Topic*, std::less<>>& topics,
    const TopicDescription& description, fdds::TypeSupport& type) {
  if (const auto found = topics.find(description.name); found != topics.end()) {
    return found->second;
  }
  if (type.register_type(&participant) != fdds::RETCODE_OK) {
    return std::unexpected(std::format("dds: could not register the type of {}", description.name));
  }
  fdds::Topic* const topic = participant.create_topic(
      std::string(description.name), type.get_type_name(), fdds::TOPIC_QOS_DEFAULT);
  if (topic == nullptr) {
    return std::unexpected(std::format("dds: could not create topic {}", description.name));
  }
  topics.emplace(description.name, topic);
  return topic;
}

}  // namespace

// Each writer and reader has a publisher or a subscriber of its own (`make_writer`, `make_reader`),
// which goes with it. Fast DDS hands it out as const, and takes it back as not.

void Participant::end(fdds::DataWriter* writer) {
  if (writer == nullptr) {
    return;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
  auto* const publisher = const_cast<fdds::Publisher*>(writer->get_publisher());
  publisher->delete_datawriter(writer);
  state_->participant->delete_publisher(publisher);
}

void Participant::end(fdds::DataReader* reader) {
  if (reader == nullptr) {
    return;
  }
  reader->set_listener(nullptr);
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast)
  auto* const subscriber = const_cast<fdds::Subscriber*>(reader->get_subscriber());
  subscriber->delete_datareader(reader);
  state_->participant->delete_subscriber(subscriber);
}

std::expected<fdds::DataWriter*, std::string> Participant::make_writer(
    const TopicDescription& topic, fdds::TypeSupport type, std::string_view partition) {
  if (std::string error = partition_error(topic, !partition.empty()); !error.empty()) {
    return std::unexpected(std::move(error));
  }
  const std::scoped_lock lock(state_->mutex);
  const auto dds_topic = find_topic(*state_->participant, state_->topics, topic, type);
  if (!dds_topic) {
    return std::unexpected(dds_topic.error());
  }
  fdds::PublisherQos publisher_qos = fdds::PUBLISHER_QOS_DEFAULT;
  if (!partition.empty()) {
    publisher_qos.partition().push_back(std::string(partition).c_str());
  }
  fdds::Publisher* const publisher = state_->participant->create_publisher(publisher_qos);
  fdds::DataWriter* const writer =
      publisher == nullptr ? nullptr : publisher->create_datawriter(*dds_topic, writer_qos(topic));
  if (writer == nullptr) {
    return std::unexpected(std::format("dds: could not create a writer of {}", topic.name));
  }
  return writer;
}

std::expected<fdds::DataReader*, std::string> Participant::make_reader(
    const TopicDescription& topic, fdds::TypeSupport type, std::span<const std::string> partitions,
    const ContentFilter* filter) {
  if (std::string error = partition_error(topic, !partitions.empty()); !error.empty()) {
    return std::unexpected(std::move(error));
  }
  const std::scoped_lock lock(state_->mutex);
  const auto dds_topic = find_topic(*state_->participant, state_->topics, topic, type);
  if (!dds_topic) {
    return std::unexpected(dds_topic.error());
  }
  fdds::TopicDescription* source = *dds_topic;
  if (filter != nullptr) {
    // A filtered topic is a local object; its name only has to be unique here.
    const std::string name = std::format("{}.filter{}", topic.name, state_->filters++);
    source = filter->filter_class.empty()
                 ? state_->participant->create_contentfilteredtopic(
                       name, *dds_topic, filter->expression, filter->parameters)
                 : state_->participant->create_contentfilteredtopic(
                       name, *dds_topic, filter->expression, filter->parameters,
                       filter->filter_class.c_str());
    if (source == nullptr) {
      return std::unexpected(
          std::format("dds: {} cannot be filtered by '{}'", topic.name, filter->expression));
    }
  }
  fdds::SubscriberQos subscriber_qos = fdds::SUBSCRIBER_QOS_DEFAULT;
  for (const std::string& partition : partitions) {
    subscriber_qos.partition().push_back(partition.c_str());
  }
  fdds::Subscriber* const subscriber = state_->participant->create_subscriber(subscriber_qos);
  fdds::DataReader* const reader =
      subscriber == nullptr ? nullptr : subscriber->create_datareader(source, reader_qos(topic));
  if (reader == nullptr) {
    return std::unexpected(std::format("dds: could not create a reader of {}", topic.name));
  }
  return reader;
}

// --- DiscoveryServer -------------------------------------------------------------

struct DiscoveryServer::State {
  fdds::DomainParticipant* participant = nullptr;
};

DiscoveryServer::DiscoveryServer(std::unique_ptr<State> state) : state_(std::move(state)) {}

std::expected<std::unique_ptr<DiscoveryServer>, std::string> DiscoveryServer::start(
    const DiscoveryServerOptions& options) {
  const std::vector<std::string> addresses = resolve_host(options.listen.host);
  if (addresses.empty()) {
    return std::unexpected(std::format("dds: discovery server address {} is not an IPv4 address",
                                       to_string(options.listen)));
  }

  fdds::DomainParticipantQos qos;
  qos.name(options.name);
  leave_types_out(qos);
  auto& builtin = qos.wire_protocol().builtin;
  builtin.discovery_config.discoveryProtocol = rtps::DiscoveryProtocol::SERVER;
  builtin.metatrafficUnicastLocatorList.push_back(
      locator_for(options.transport, addresses.front(), options.listen.port));
  set_discovery_times(builtin.discovery_config, options.lease);
  // The server carries discovery only, and its clients find it by address:
  // shared memory would add nothing.
  set_transports(qos, {.interfaces = options.interfaces,
                       .max_message = options.max_message,
                       .transport = options.transport,
                       .shared_memory = false,
                       .tcp_port = options.listen.port});

  auto state = std::make_unique<State>();
  state->participant = fdds::DomainParticipantFactory::get_instance()->create_participant(
      options.domain_id, qos, nullptr, fdds::StatusMask::none());
  if (state->participant == nullptr) {
    return std::unexpected(
        std::format("dds: could not start a discovery server on {}", to_string(options.listen)));
  }
  return std::unique_ptr<DiscoveryServer>(new DiscoveryServer(std::move(state)));
}

DiscoveryServer::~DiscoveryServer() {
  fdds::DomainParticipantFactory::get_instance()->delete_participant(state_->participant);
}

}  // namespace dse::dds

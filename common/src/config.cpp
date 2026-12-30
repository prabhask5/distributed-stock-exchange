#include "dse/common/config.hpp"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>

#include <toml++/toml.hpp>

extern char** environ;  // NOLINT(readability-redundant-declaration): POSIX leaves the declaration
                        // to the program

namespace dse {

namespace {

constexpr std::string_view kPrefix = "DSE_";
constexpr std::string_view kConfigVariable = "DSE_CONFIG";
// What a deployment says to Compose and to the image's supervisor, in the environment that every
// component is given (§ Deployment).
constexpr std::array<std::string_view, 2> kOfTheDeployment = {"DSE_MODE", "DSE_VERSION"};
constexpr std::uint32_t kMaxDomainId = 232;  // the highest DDS domain id whose ports fit in 16 bits
constexpr std::size_t kMaxNodeNameLength = 63;
constexpr std::size_t kMaxInterfaceLength = 15;  // IFNAMSIZ - 1, and the longest IPv4 address
// The smallest datagram every IPv4 host accepts, and the largest UDP carries less headers.
constexpr std::uint32_t kMinDdsMessage = 576;
constexpr std::uint32_t kMaxDdsMessage = 65500;

using Error = std::optional<std::string>;

struct Option {
  std::string_view variable;
  std::string_view meaning;
  /// The default as configuration text; empty means "computed", described by `computed_default`.
  std::string_view (*default_for)(Component);
  std::string_view computed_default;
  Error (*apply)(Config&, std::string_view);
  /// The one component that has this option; every component when not set.
  /// The others pass it over without a warning, since in the all-in-one image
  /// the components share an environment.
  std::optional<Component> only = std::nullopt;

  [[nodiscard]] constexpr bool is_for(Component component) const {
    return !only || *only == component;
  }
};

std::string_view trim(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())) != 0) {
    text.remove_prefix(1);
  }
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())) != 0) {
    text.remove_suffix(1);
  }
  return text;
}

Error apply_domain_id(Config& config, std::string_view text) {
  std::uint32_t value = 0;
  const auto* const end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, value);
  if (text.empty() || error != std::errc{} || parsed_end != end || value > kMaxDomainId) {
    return std::format("'{}' is not a DDS domain id (0 to {})", text, kMaxDomainId);
  }
  config.domain_id = value;
  return std::nullopt;
}

Error apply_discovery(Config& config, std::string_view text) {
  std::vector<SocketAddress> addresses;
  while (true) {
    const auto comma = text.find(',');
    auto address = parse_socket_address(trim(text.substr(0, comma)));
    if (!address) {
      return std::move(address).error();
    }
    addresses.push_back(std::move(*address));
    if (comma == std::string_view::npos) {
      break;
    }
    text.remove_prefix(comma + 1);
  }
  config.discovery = std::move(addresses);
  return std::nullopt;
}

Error apply_discovery_server(Config& config, std::string_view text) {
  if (text == "off") {
    config.discovery_server.reset();
    return std::nullopt;
  }
  auto address = parse_socket_address(text);
  if (!address) {
    return std::format("{}, and is not 'off'", address.error());
  }
  config.discovery_server = std::move(*address);
  return std::nullopt;
}

Error apply_node_name(Config& config, std::string_view text) {
  const auto valid_char = [](char c) {
    return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '.' || c == '-' || c == '_';
  };
  if (text.empty() || text.size() > kMaxNodeNameLength || !std::ranges::all_of(text, valid_char)) {
    return std::format("'{}' is not a node name (1 to {} letters, digits, '.', '-' or '_')", text,
                       kMaxNodeNameLength);
  }
  config.node_name = text;
  return std::nullopt;
}

Error apply_health_addr(Config& config, std::string_view text) {
  auto address = parse_socket_address(text);
  if (!address) {
    return std::move(address).error();
  }
  config.health_addr = std::move(*address);
  return std::nullopt;
}

Error apply_log_level(Config& config, std::string_view text) {
  constexpr std::array<std::pair<std::string_view, LogLevel>, 5> levels{{
      {"trace", LogLevel::trace},
      {"debug", LogLevel::debug},
      {"info", LogLevel::info},
      {"warn", LogLevel::warn},
      {"error", LogLevel::error},
  }};
  for (const auto& [name, level] : levels) {
    if (text == name) {
      config.log_level = level;
      return std::nullopt;
    }
  }
  return std::format("'{}' is not one of trace, debug, info, warn, error", text);
}

Error apply_data_dir(Config& config, std::string_view text) {
  if (!text.starts_with('/')) {
    return std::format("'{}' is not an absolute path", text);
  }
  config.data_dir = text;
  return std::nullopt;
}

Error apply_dds_interfaces(Config& config, std::string_view text) {
  std::vector<std::string> interfaces;
  if (text != "auto") {
    const auto valid_char = [](char c) {
      return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '.' || c == '-' || c == '_';
    };
    while (true) {
      const auto comma = text.find(',');
      const std::string_view name = trim(text.substr(0, comma));
      if (name.empty() || name.size() > kMaxInterfaceLength ||
          !std::ranges::all_of(name, valid_char)) {
        return std::format(
            "'{}' is not an interface name or IPv4 address (a comma-separated list, or 'auto')",
            name);
      }
      interfaces.emplace_back(name);
      if (comma == std::string_view::npos) {
        break;
      }
      text.remove_prefix(comma + 1);
    }
  }
  config.dds_interfaces = std::move(interfaces);
  return std::nullopt;
}

Error apply_dds_max_message(Config& config, std::string_view text) {
  std::uint32_t value = 0;
  const auto* const end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, value);
  if (text.empty() || error != std::errc{} || parsed_end != end || value < kMinDdsMessage ||
      value > kMaxDdsMessage) {
    return std::format("'{}' is not a datagram size ({} to {} bytes)", text, kMinDdsMessage,
                       kMaxDdsMessage);
  }
  config.dds_max_message = value;
  return std::nullopt;
}

Error apply_dds_shared_memory(Config& config, std::string_view text) {
  if (text != "on" && text != "off") {
    return std::format("'{}' is not one of on, off", text);
  }
  config.dds_shared_memory = text == "on";
  return std::nullopt;
}

Error apply_dds_transport(Config& config, std::string_view text) {
  if (text == "udp") {
    config.dds_transport = DdsTransport::udp;
  } else if (text == "tcp") {
    config.dds_transport = DdsTransport::tcp;
  } else {
    return std::format("'{}' is not one of udp, tcp", text);
  }
  return std::nullopt;
}

/// A whole number from `low` to `high`, with `what` to call it when it is not one.
template <class Number>
Error apply_number(Number& field, std::string_view text, Number low, Number high,
                   std::string_view what) {
  Number value = 0;
  const auto* const end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, value);
  if (text.empty() || error != std::errc{} || parsed_end != end || value < low || value > high) {
    return std::format("'{}' is not {} ({} to {})", text, what, low, high);
  }
  field = value;
  return std::nullopt;
}

Error apply_markets(Config& config, std::string_view text) {
  std::vector<std::string> markets;
  if (text != "all") {
    while (true) {
      const auto comma = text.find(',');
      const std::string_view name = trim(text.substr(0, comma));
      if (name.empty() || name.size() > 32 || !std::ranges::all_of(name, [](char c) {
            return std::isalnum(static_cast<unsigned char>(c)) != 0 || c == '-' || c == '_';
          })) {
        return std::format("'{}' is not a market name (a comma-separated list, or 'all')", name);
      }
      markets.emplace_back(name);
      if (comma == std::string_view::npos) {
        break;
      }
      text.remove_prefix(comma + 1);
    }
  }
  config.markets = std::move(markets);
  return std::nullopt;
}

Error apply_engine_threads(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.engine_threads, text, 1, 64, "a number of threads");
}

Error apply_idle(Config& config, std::string_view text) {
  if (text != "spin" && text != "adaptive" && text != "park") {
    return std::format("'{}' is not one of spin, adaptive, park", text);
  }
  config.idle = text;
  return std::nullopt;
}

Error apply_cpu_affinity(Config& config, std::string_view text) {
  std::vector<std::uint32_t> processors;
  if (text != "off") {
    while (true) {
      const auto comma = text.find(',');
      std::uint32_t processor = 0;
      if (auto error = apply_number<std::uint32_t>(processor, trim(text.substr(0, comma)), 0, 1023,
                                                   "a processor number")) {
        return std::format("{} (a comma-separated list, or 'off')", *error);
      }
      processors.push_back(processor);
      if (comma == std::string_view::npos) {
        break;
      }
      text.remove_prefix(comma + 1);
    }
  }
  config.cpu_affinity = std::move(processors);
  return std::nullopt;
}

Error apply_journal_sync(Config& config, std::string_view text) {
  if (text != "batch" && text != "none") {
    return std::format("'{}' is not one of batch, none", text);
  }
  config.journal_sync = text == "batch";
  return std::nullopt;
}

Error apply_journal_segment(Config& config, std::string_view text) {
  return apply_number<std::uint64_t>(config.journal_segment_records, text, 4'096, 16'777'216,
                                     "a number of records");
}

Error apply_max_orders(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.max_orders, text, 1'000, 100'000'000,
                                     "a number of orders");
}

Error apply_gateway_max_orders(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.gateway_max_orders, text, 1'000, 100'000'000,
                                     "a number of orders");
}

Error apply_retransmit_window(Config& config, std::string_view text) {
  return apply_number<std::uint64_t>(config.retransmit_window, text, 1'000, 100'000'000,
                                     "a number of messages");
}

Error apply_snapshot_records(Config& config, std::string_view text) {
  return apply_number<std::uint64_t>(config.snapshot_records, text, 1, 1'000'000'000'000,
                                     "a number of records");
}

Error apply_snapshot_interval(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.snapshot_interval_ms, text, 0, 3'600'000,
                                     "a number of milliseconds");
}

Error apply_seed(Config& config, std::string_view text) {
  if (text != "auto" && text != "reset") {
    return std::format("'{}' is not one of auto, reset", text);
  }
  config.seed_reset = text == "reset";
  return std::nullopt;
}

Error apply_seed_dir(Config& config, std::string_view text) {
  if (!text.starts_with('/')) {
    return std::format("'{}' is not an absolute path", text);
  }
  config.seed_dir = text;
  return std::nullopt;
}

Error apply_shard(Config& config, std::string_view text) {
  constexpr std::uint32_t kMaxShard = 1023;
  std::uint32_t value = 0;
  const auto* const end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, value);
  if (text.empty() || error != std::errc{} || parsed_end != end || value > kMaxShard) {
    return std::format("'{}' is not a shard number (0 to {})", text, kMaxShard);
  }
  config.shard = value;
  return std::nullopt;
}

Error apply_fix_addr(Config& config, std::string_view text) {
  auto address = parse_socket_address(text);
  if (!address) {
    return std::move(address).error();
  }
  config.fix_addr = std::move(*address);
  return std::nullopt;
}

Error apply_fix_comp_id(Config& config, std::string_view text) {
  constexpr std::size_t kLongest = 32;
  const bool printable =
      std::ranges::all_of(text, [](char c) { return c > ' ' && c <= '~' && c != '='; });
  if (text.empty() || text.size() > kLongest || !printable) {
    return std::format("'{}' is not a CompID (1 to {} printable characters without spaces)", text,
                       kLongest);
  }
  config.fix_comp_id = text;
  return std::nullopt;
}

Error apply_http_addr(Config& config, std::string_view text) {
  if (text == "off") {
    config.http_addr.reset();
    return std::nullopt;
  }
  auto address = parse_socket_address(text);
  if (!address) {
    return std::move(address).error();
  }
  config.http_addr = std::move(*address);
  return std::nullopt;
}

Error apply_http_threads(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.http_threads, text, 1, 64, "a number of threads");
}

Error apply_web_dir(Config& config, std::string_view text) {
  if (!text.starts_with('/')) {
    return std::format("'{}' is not an absolute path", text);
  }
  config.web_dir = text;
  return std::nullopt;
}

Error apply_fix_tls_cert(Config& config, std::string_view text) {
  if (!text.empty() && !text.starts_with('/')) {
    return std::format("'{}' is not an absolute path", text);
  }
  config.fix_tls_cert = text;
  return std::nullopt;
}

Error apply_fix_tls_key(Config& config, std::string_view text) {
  if (!text.empty() && !text.starts_with('/')) {
    return std::format("'{}' is not an absolute path", text);
  }
  config.fix_tls_key = text;
  return std::nullopt;
}

/// A comma-separated list of words without spaces; empty is no word.
Error apply_words(std::vector<std::string>& field, std::string_view text, std::string_view what) {
  std::vector<std::string> words;
  while (!text.empty()) {
    const auto comma = text.find(',');
    const std::string_view word = trim(text.substr(0, comma));
    if (word.empty() || word.size() > 255 ||
        !std::ranges::all_of(word, [](char c) { return c > ' ' && c <= '~'; })) {
      return std::format("'{}' is not {} (a comma-separated list)", word, what);
    }
    words.emplace_back(word);
    if (comma == std::string_view::npos) {
      break;
    }
    text.remove_prefix(comma + 1);
  }
  field = std::move(words);
  return std::nullopt;
}

Error apply_session_secret(Config& config, std::string_view text) {
  constexpr std::size_t kShortest = 32;
  if (!text.empty() && text.size() < kShortest) {
    return std::format("a session secret is at least {} characters", kShortest);
  }
  config.session_secret = text;
  return std::nullopt;
}

Error apply_github_client_id(Config& config, std::string_view text) {
  config.github_client_id = text;
  return std::nullopt;
}

Error apply_owner(Config& config, std::string_view text) {
  constexpr std::size_t kLongest = 39;
  if (text.size() > kLongest || !std::ranges::all_of(text, [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
               c == '-';
      })) {
    return std::format("'{}' is not a GitHub login", text);
  }
  config.owner = text;
  return std::nullopt;
}

Error apply_github_client_secret(Config& config, std::string_view text) {
  config.github_client_secret = text;
  return std::nullopt;
}

/// `http://host` or `https://host`, without a path.
Error apply_base_url(std::string& field, std::string_view text) {
  const bool http = text.starts_with("http://") || text.starts_with("https://");
  if (!http || text.ends_with('/') ||
      text.find('/', text.find("//") + 2) != std::string_view::npos) {
    return std::format("'{}' is not a server's address (https://host, without a path)", text);
  }
  field = text;
  return std::nullopt;
}

Error apply_github_url(Config& config, std::string_view text) {
  return apply_base_url(config.github_url, text);
}

Error apply_github_api_url(Config& config, std::string_view text) {
  return apply_base_url(config.github_api_url, text);
}

Error apply_turnstile_secret(Config& config, std::string_view text) {
  config.turnstile_secret = text;
  return std::nullopt;
}

Error apply_turnstile_site_key(Config& config, std::string_view text) {
  config.turnstile_site_key = text;
  return std::nullopt;
}

Error apply_turnstile_url(Config& config, std::string_view text) {
  return apply_base_url(config.turnstile_url, text);
}

Error apply_allowed_origins(Config& config, std::string_view text) {
  return apply_words(config.allowed_origins, text, "an origin");
}

Error apply_trusted_proxies(Config& config, std::string_view text) {
  if (auto refused = apply_words(config.trusted_proxies, text, "an address")) {
    return refused;
  }
  for (const std::string& proxy : config.trusted_proxies) {
    if (!Network::parse(proxy)) {
      return std::format("'{}' is not an address or a network (10.0.0.2, 10.0.0.0/8)", proxy);
    }
  }
  return std::nullopt;
}

Error apply_address_header(Config& config, std::string_view text) {
  const auto valid = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
  };
  if (text.empty() || text.size() > 64 || !std::ranges::all_of(text, valid)) {
    return std::format("'{}' is not the name of a header", text);
  }
  config.address_header = text;
  // What the listener looks a header up by.
  std::ranges::transform(config.address_header, config.address_header.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
  });
  return std::nullopt;
}

Error apply_guest_idle_days(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.guest_idle_days, text, 1, 36'500, "a number of days");
}

Error apply_retention_days(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.retention_days, text, 2, 36'500, "a number of days");
}

Error apply_print_days(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.print_days, text, 1, 36'500, "a number of days");
}

Error apply_bot_history_hours(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.bot_history_hours, text, 1, 876'000,
                                     "a number of hours");
}

Error apply_account_history(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.account_history, text, 100, 1'000'000'000,
                                     "a number of reports");
}

Error apply_guests_per_hour(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.guests_per_hour, text, 1, 1'000'000,
                                     "a number of guest accounts");
}

Error apply_guests_total(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.guests_per_hour_total, text, 1, 10'000'000,
                                     "a number of guest accounts");
}

Error apply_guest_orders_per_second(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.guest_orders_per_second, text, 1, 10'000'000,
                                     "a number of orders");
}

Error apply_ws_connections_total(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.ws_connections_total, text, 1, 1'000'000,
                                     "a number of connections");
}

Error apply_ws_connections(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.ws_connections_per_address, text, 1, 1'000'000,
                                     "a number of connections");
}

Error apply_sim(Config& config, std::string_view text) {
  if (text != "on" && text != "off") {
    return std::format("'{}' is not one of on, off", text);
  }
  config.sim = text == "on";
  return std::nullopt;
}

Error apply_sim_seed(Config& config, std::string_view text) {
  if (text == "random") {
    config.sim_seed = 0;
    return std::nullopt;
  }
  return apply_number<std::uint64_t>(config.sim_seed, text, 1,
                                     std::numeric_limits<std::uint64_t>::max(),
                                     "a seed (a positive number, or 'random')");
}

Error apply_sim_rate(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.sim_rate, text, 1, 1000,
                                     "a number of messages a second");
}

Error apply_api_requests(Config& config, std::string_view text) {
  return apply_number<std::uint32_t>(config.api_requests_per_second, text, 1, 1'000'000,
                                     "a number of requests");
}

Error apply_fix_logons(Config& config, std::string_view text) {
  constexpr std::uint32_t kMost = 1'000'000;
  std::uint32_t value = 0;
  const auto* const end = text.data() + text.size();
  const auto [parsed_end, error] = std::from_chars(text.data(), end, value);
  if (text.empty() || error != std::errc{} || parsed_end != end || value == 0 || value > kMost) {
    return std::format("'{}' is not a number of logons (1 to {})", text, kMost);
  }
  config.fix_logons_per_minute = value;
  return std::nullopt;
}

std::string hostname() {
  std::array<char, 256> buffer{};
  if (gethostname(buffer.data(), buffer.size() - 1) != 0) {
    return "localhost";
  }
  std::string name(buffer.data());
  // A host name may be longer or use other characters than a node name allows.
  std::ranges::replace_if(
      name,
      [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) == 0 && c != '.' && c != '-' && c != '_';
      },
      '-');
  name.resize(std::min(name.size(), kMaxNodeNameLength));
  return name.empty() ? "localhost" : name;
}

constexpr std::array<Option, 59> kOptions{{
    {.variable = "DSE_DOMAIN_ID",
     .meaning = "DDS domain",
     .default_for = [](Component) -> std::string_view { return "0"; },
     .computed_default = {},
     .apply = apply_domain_id},
    {.variable = "DSE_DISCOVERY",
     .meaning = "Discovery Server address list (`host:port,…`) this process connects to",
     .default_for = [](Component) -> std::string_view { return "127.0.0.1:11811"; },
     .computed_default = {},
     .apply = apply_discovery},
    {.variable = "DSE_DISCOVERY_SERVER",
     .meaning = "Also run an embedded discovery server on this `host:port`; `off` to disable",
     .default_for = [](Component component) -> std::string_view {
       return component == Component::data_service ? "0.0.0.0:11811" : "off";
     },
     .computed_default = {},
     .apply = apply_discovery_server},
    {.variable = "DSE_NODE_NAME",
     .meaning = "Unique node name, shown on the topology page",
     .default_for = [](Component) -> std::string_view { return {}; },
     .computed_default = "the host name",
     .apply = apply_node_name},
    {.variable = "DSE_HEALTH_ADDR",
     .meaning = "Health and metrics HTTP listener",
     .default_for = [](Component) -> std::string_view { return "0.0.0.0:8081"; },
     .computed_default = {},
     .apply = apply_health_addr},
    {.variable = "DSE_LOG_LEVEL",
     .meaning = "`trace`, `debug`, `info`, `warn` or `error`",
     .default_for = [](Component) -> std::string_view { return "info"; },
     .computed_default = {},
     .apply = apply_log_level},
    {.variable = "DSE_DATA_DIR",
     .meaning = "Persistent state (journal, database)",
     .default_for = [](Component) -> std::string_view { return "/var/lib/dse"; },
     .computed_default = {},
     .apply = apply_data_dir},
    {.variable = "DSE_DDS_INTERFACES",
     .meaning = "Network interfaces (names or IPv4 addresses, comma-separated) that DDS uses and "
                "announces to peers; `auto` is those that reach `DSE_DISCOVERY`, or all of them "
                "when it is on this host",
     .default_for = [](Component) -> std::string_view { return "auto"; },
     .computed_default = {},
     .apply = apply_dds_interfaces},
    {.variable = "DSE_DDS_MAX_MESSAGE",
     .meaning = "Largest datagram DDS sends, in bytes; keep it under the network's MTU",
     .default_for = [](Component) -> std::string_view { return "1400"; },
     .computed_default = {},
     .apply = apply_dds_max_message},
    {.variable = "DSE_DDS_SHARED_MEMORY",
     .meaning = "`on` lets processes on one host talk through shared memory, a little faster than "
                "over the network. One that is killed can leave it locked, and holds up the "
                "others: for measuring",
     .default_for = [](Component) -> std::string_view { return "off"; },
     .computed_default = {},
     .apply = apply_dds_shared_memory},
    {.variable = "DSE_DDS_TRANSPORT",
     .meaning = "What carries DDS between hosts: `udp`, or `tcp` for networks that drop UDP",
     .default_for = [](Component) -> std::string_view { return "udp"; },
     .computed_default = {},
     .apply = apply_dds_transport},
    {.variable = "DSE_MARKETS",
     .meaning = "The markets this engine owns, by name (`main,growth`); `all` is every market "
                "of the reference data. A market has one engine",
     .default_for = [](Component) -> std::string_view { return "all"; },
     .computed_default = {},
     .apply = apply_markets,
     .only = Component::matching_engine},
    {.variable = "DSE_ENGINE_THREADS",
     .meaning = "Matching threads; the owned markets are split among them",
     .default_for = [](Component) -> std::string_view { return "1"; },
     .computed_default = {},
     .apply = apply_engine_threads,
     .only = Component::matching_engine},
    {.variable = "DSE_IDLE",
     .meaning = "What a thread does with nothing to do: `spin` (lowest latency, a whole core "
                "each), `adaptive` (looks a few times, then sleeps until woken) or `park`",
     .default_for = [](Component) -> std::string_view { return "adaptive"; },
     .computed_default = {},
     .apply = apply_idle,
     .only = Component::matching_engine},
    {.variable = "DSE_CPU_AFFINITY",
     .meaning = "Processors to pin the threads to (`2,3,4,5`: sequencer, matching threads, "
                "publisher, listener, in that order, round again when there are fewer), or `off`",
     .default_for = [](Component) -> std::string_view { return "off"; },
     .computed_default = {},
     .apply = apply_cpu_affinity,
     .only = Component::matching_engine},
    {.variable = "DSE_JOURNAL_SYNC",
     .meaning = "`batch` makes every journal batch durable before its inputs are matched; "
                "`none` does not (benchmarks and previews: a crash can lose acknowledged orders)",
     .default_for = [](Component) -> std::string_view { return "batch"; },
     .computed_default = {},
     .apply = apply_journal_sync,
     .only = Component::matching_engine},
    {.variable = "DSE_JOURNAL_SEGMENT_RECORDS",
     .meaning = "Records in one journal segment file, 128 bytes each (the default is 256 MB "
                "files, taken whole when made). Smaller for a small disk; the same for the "
                "life of a data directory",
     .default_for = [](Component) -> std::string_view { return "2097152"; },
     .computed_default = {},
     .apply = apply_journal_segment,
     .only = Component::matching_engine},
    {.variable = "DSE_MAX_ORDERS",
     .meaning =
         "Open orders a market can hold. The room is address space; memory is taken as orders "
         "fill it (about 150 bytes each) and kept",
     .default_for = [](Component) -> std::string_view { return "4000000"; },
     .computed_default = {},
     .apply = apply_max_orders,
     .only = Component::matching_engine},
    {.variable = "DSE_RETRANSMIT_WINDOW",
     .meaning = "Execution reports, and market-data updates, a market keeps for consumers "
                "that missed some: 192 bytes each, twice, once the market has made that many",
     .default_for = [](Component) -> std::string_view { return "262144"; },
     .computed_default = {},
     .apply = apply_retransmit_window,
     .only = Component::matching_engine},
    {.variable = "DSE_SNAPSHOT_RECORDS",
     .meaning = "A snapshot of the markets is written every this many journal records, and "
                "at every close of a trading day; a start replays only the journal after the "
                "newest",
     .default_for = [](Component) -> std::string_view { return "5000000"; },
     .computed_default = {},
     .apply = apply_snapshot_records,
     .only = Component::matching_engine},
    {.variable = "DSE_SNAPSHOT_INTERVAL",
     .meaning = "Every symbol's book snapshot is published once in this many milliseconds; "
                "`0` publishes none",
     .default_for = [](Component) -> std::string_view { return "1000"; },
     .computed_default = {},
     .apply = apply_snapshot_interval,
     .only = Component::matching_engine},
    {.variable = "DSE_SEED",
     .meaning = "`auto` loads the seed into a database that has no reference data; `reset` "
                "empties the database first, at every start (previews)",
     .default_for = [](Component) -> std::string_view { return "auto"; },
     .computed_default = {},
     .apply = apply_seed,
     .only = Component::data_service},
    {.variable = "DSE_SEED_DIR",
     .meaning = "The directory of seed files (`*.toml`: markets and instruments)",
     .default_for = [](Component) -> std::string_view { return "/usr/share/dse/seed"; },
     .computed_default = {},
     .apply = apply_seed_dir,
     .only = Component::data_service},
    {.variable = "DSE_SHARD",
     .meaning = "Which shard of the data services this one is; gateways and engines reach it "
                "in the DDS partition `s<shard>`",
     .default_for = [](Component) -> std::string_view { return "0"; },
     .computed_default = {},
     .apply = apply_shard,
     .only = Component::data_service},
    {.variable = "DSE_GUEST_IDLE_DAYS",
     .meaning = "Days a guest account may go unused before it is deleted, with its orders, "
                "executions and credentials. One with an order still open is left",
     .default_for = [](Component) -> std::string_view { return "30"; },
     .computed_default = {},
     .apply = apply_guest_idle_days,
     .only = Component::data_service},
    {.variable = "DSE_RETENTION_DAYS",
     .meaning = "Days of candles and day statistics that are kept; candles of one second are "
                "kept two days",
     .default_for = [](Component) -> std::string_view { return "365"; },
     .computed_default = {},
     .apply = apply_retention_days,
     .only = Component::data_service},
    {.variable = "DSE_PRINT_DAYS",
     .meaning = "Days of prints (every single trade) that are kept: about 3 GB a day with "
                "the seed's companies. The candles made of them are kept longer",
     .default_for = [](Component) -> std::string_view { return "1"; },
     .computed_default = {},
     .apply = apply_print_days,
     .only = Component::data_service},
    {.variable = "DSE_BOT_HISTORY_HOURS",
     .meaning = "Hours of the simulated traders' executions, and of their orders that are "
                "over, that are kept: about 1.1 GB an hour with the seed's companies. Their "
                "balances add up all the same",
     .default_for = [](Component) -> std::string_view { return "1"; },
     .computed_default = {},
     .apply = apply_bot_history_hours,
     .only = Component::data_service},
    {.variable = "DSE_ACCOUNT_HISTORY",
     .meaning = "Execution reports that are kept of a person's account, its newest: about "
                "200 bytes each. What older ones came to is added up, so its balance is "
                "right all the same. It holds what a program that sends orders day and night "
                "can fill the disk with",
     .default_for = [](Component) -> std::string_view { return "10000"; },
     .computed_default = {},
     .apply = apply_account_history,
     .only = Component::data_service},
    {.variable = "DSE_FIX_ADDR",
     .meaning = "Where FIX 4.4 clients connect: plain TCP, or TLS when `DSE_FIX_TLS_CERT` and "
                "`DSE_FIX_TLS_KEY` are set",
     .default_for = [](Component) -> std::string_view { return "0.0.0.0:9878"; },
     .computed_default = {},
     .apply = apply_fix_addr,
     .only = Component::fix_gateway},
    {.variable = "DSE_FIX_COMP_ID",
     .meaning = "The gateway's FIX CompID: what a client's `TargetCompID` must be",
     .default_for = [](Component) -> std::string_view { return "DSE"; },
     .computed_default = {},
     .apply = apply_fix_comp_id,
     .only = Component::fix_gateway},
    {.variable = "DSE_GATEWAY_MAX_ORDERS",
     .meaning = "Orders open at a time through this gateway, over all its accounts; the memory "
                "(about a kilobyte an order) is taken at start",
     .default_for = [](Component) -> std::string_view { return "65536"; },
     .computed_default = {},
     .apply = apply_gateway_max_orders,
     .only = Component::fix_gateway},
    {.variable = "DSE_HTTP_ADDR",
     .meaning = "Where the web terminal and the public API are served (plain HTTP; TLS is the "
                "reverse proxy's); `off` for a gateway that takes FIX only",
     .default_for = [](Component) -> std::string_view { return "0.0.0.0:8080"; },
     .computed_default = {},
     .apply = apply_http_addr,
     .only = Component::fix_gateway},
    {.variable = "DSE_HTTP_THREADS",
     .meaning = "Event loops of the HTTP listener, a thread each. A change of a book reaches a "
                "loop's WebSocket clients one after another: about one loop for every 2,500 "
                "clients keeps it to all of them within about 20 ms",
     .default_for = [](Component) -> std::string_view { return "2"; },
     .computed_default = {},
     .apply = apply_http_threads,
     .only = Component::fix_gateway},
    {.variable = "DSE_WEB_DIR",
     .meaning = "The built web terminal's files, read once at start; without the directory only "
                "the API is served",
     .default_for = [](Component) -> std::string_view { return "/usr/share/dse/web"; },
     .computed_default = {},
     .apply = apply_web_dir,
     .only = Component::fix_gateway},
    {.variable = "DSE_FIX_TLS_CERT",
     .meaning = "A PEM file, the certificate first and then its chain: with it and "
                "`DSE_FIX_TLS_KEY`, FIX is taken over TLS (1.2 or later) and not in the clear. "
                "Without: plain TCP, for a reverse proxy to put TLS before",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_fix_tls_cert,
     .only = Component::fix_gateway},
    {.variable = "DSE_FIX_TLS_KEY",
     .meaning = "The certificate's private key, a PEM file. Both are read once, at start",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_fix_tls_key,
     .only = Component::fix_gateway},
    {.variable = "DSE_SESSION_SECRET",
     .meaning = "What the web's session cookies are signed with (at least 32 characters; keep "
                "it secret, and the same on every gateway of an exchange). Without one the "
                "gateway makes one at start: its sessions then end with it, and are not "
                "another gateway's",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "made at start",
     .apply = apply_session_secret,
     .only = Component::fix_gateway},
    {.variable = "DSE_GITHUB_CLIENT_ID",
     .meaning = "The client id of the GitHub OAuth app that people sign in with. Its callback "
                "is `/api/v1/auth/github/callback` at the first of `DSE_ALLOWED_ORIGINS`. "
                "Without it there is no GitHub sign-in; with it, `DSE_GITHUB_CLIENT_SECRET`, "
                "`DSE_SESSION_SECRET` and `DSE_ALLOWED_ORIGINS` must be set",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_github_client_id,
     .only = Component::fix_gateway},
    {.variable = "DSE_GITHUB_CLIENT_SECRET",
     .meaning = "The OAuth app's client secret (keep it secret)",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_github_client_secret,
     .only = Component::fix_gateway},
    {.variable = "DSE_OWNER",
     .meaning = "The GitHub login of whose exchange it is: signed in with it, the terminal has a "
                "button that lets a headline of one's choice out",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "nobody",
     .apply = apply_owner,
     .only = Component::fix_gateway},
    {.variable = "DSE_GITHUB_URL",
     .meaning = "Where GitHub's sign-in pages are; another only for a test",
     .default_for = [](Component) -> std::string_view { return "https://github.com"; },
     .computed_default = {},
     .apply = apply_github_url,
     .only = Component::fix_gateway},
    {.variable = "DSE_GITHUB_API_URL",
     .meaning = "Where GitHub's API is; another only for a test",
     .default_for = [](Component) -> std::string_view { return "https://api.github.com"; },
     .computed_default = {},
     .apply = apply_github_api_url,
     .only = Component::fix_gateway},
    {.variable = "DSE_TURNSTILE_SECRET",
     .meaning = "The secret key of a Cloudflare Turnstile widget: with it, a guest account is "
                "made only for a visitor the widget has passed. Needs `DSE_TURNSTILE_SITE_KEY`",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_turnstile_secret,
     .only = Component::fix_gateway},
    {.variable = "DSE_TURNSTILE_SITE_KEY",
     .meaning = "The widget's site key, which the terminal shows it with",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_turnstile_site_key,
     .only = Component::fix_gateway},
    {.variable = "DSE_TURNSTILE_URL",
     .meaning = "Where Turnstile's verification is; another only for a test",
     .default_for = [](Component) -> std::string_view {
       return "https://challenges.cloudflare.com";
     },
     .computed_default = {},
     .apply = apply_turnstile_url,
     .only = Component::fix_gateway},
    {.variable = "DSE_ALLOWED_ORIGINS",
     .meaning = "The origins a browser's requests that change something may come from "
                "(`https://exchange.example.com`, comma-separated); from any other they are "
                "refused. With none named, the origin of the address the request itself was "
                "sent to (its `Host`): the pages this gateway serves, and no other site's",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_allowed_origins,
     .only = Component::fix_gateway},
    {.variable = "DSE_TRUSTED_PROXIES",
     .meaning =
         "The reverse proxies that are believed about where a request comes from: addresses and "
         "networks (`10.0.0.0/8,172.16.0.0/12`), comma-separated. Containers get other "
         "addresses when they restart, so name their networks. From anyone else the "
         "header is ignored",
     .default_for = [](Component) -> std::string_view { return ""; },
     .computed_default = "none",
     .apply = apply_trusted_proxies,
     .only = Component::fix_gateway},
    {.variable = "DSE_CLIENT_ADDRESS_HEADER",
     .meaning =
         "The header in which the proxies say it: the visitor's address, or a list to which each "
         "proxy adds whom it saw. `CF-Connecting-IP` behind a Cloudflare tunnel",
     .default_for = [](Component) -> std::string_view { return "X-Forwarded-For"; },
     .computed_default = {},
     .apply = apply_address_header,
     .only = Component::fix_gateway},
    {.variable = "DSE_GUESTS_PER_HOUR",
     .meaning = "Guest accounts one address (of IPv6, one /64) may make in an hour; its /24 (/48) "
                "may make ten times as many",
     .default_for = [](Component) -> std::string_view { return "5"; },
     .computed_default = {},
     .apply = apply_guests_per_hour,
     .only = Component::fix_gateway},
    {.variable = "DSE_GUESTS_PER_HOUR_TOTAL",
     .meaning = "Guest accounts everybody together may make through this gateway in an hour: what "
                "holds when a flood comes from many addresses",
     .default_for = [](Component) -> std::string_view { return "1000"; },
     .computed_default = {},
     .apply = apply_guests_total,
     .only = Component::fix_gateway},
    {.variable = "DSE_GUEST_ORDERS_PER_SECOND",
     .meaning = "Orders, changes and cancels a second that all guests together may send through "
                "this gateway, and twice as many at once; one more is refused with `rate limit "
                "exceeded`. It bounds "
                "how fast a crowd of guests can fill the disk. People signed in with GitHub, FIX "
                "sessions and the simulator are not counted",
     .default_for = [](Component) -> std::string_view { return "500"; },
     .computed_default = {},
     .apply = apply_guest_orders_per_second,
     .only = Component::fix_gateway},
    {.variable = "DSE_WS_CONNECTIONS_PER_ADDRESS",
     .meaning = "WebSocket connections one address may have at a time; one more is told "
                "`too_many_connections` and closed. Behind a proxy that is not in "
                "`DSE_TRUSTED_PROXIES`, every client has the proxy's address",
     .default_for = [](Component) -> std::string_view { return "20"; },
     .computed_default = {},
     .apply = apply_ws_connections,
     .only = Component::fix_gateway},
    {.variable = "DSE_WS_CONNECTIONS_TOTAL",
     .meaning = "WebSocket connections this gateway has at a time, over all addresses; one more is "
                "told `too_many_connections` and closed. Keep it well under the files the process "
                "may have open",
     .default_for = [](Component) -> std::string_view { return "10000"; },
     .computed_default = {},
     .apply = apply_ws_connections_total,
     .only = Component::fix_gateway},
    {.variable = "DSE_SIM",
     .meaning =
         "`on` runs the simulator's bots in this gateway: market makers and "
         "others, each trading in its own way, so that every symbol has a two-sided market. Of "
         "several gateways that have it on, one runs them",
     .default_for = [](Component) -> std::string_view { return "off"; },
     .computed_default = {},
     .apply = apply_sim,
     .only = Component::fix_gateway},
    {.variable = "DSE_SIM_SEED",
     .meaning = "The simulator's seed: the same seed, given the same market, makes the same "
                "orders. `random` takes one from the clock at start",
     .default_for = [](Component) -> std::string_view { return "random"; },
     .computed_default = {},
     .apply = apply_sim_seed,
     .only = Component::fix_gateway},
    {.variable = "DSE_SIM_RATE",
     .meaning = "How much the simulated traders do, of 100: at 100 about 130 trades and 1,000 "
                "orders a second over the whole exchange, on average over a trading day",
     .default_for = [](Component) -> std::string_view { return "100"; },
     .computed_default = {},
     .apply = apply_sim_rate,
     .only = Component::fix_gateway},
    {.variable = "DSE_API_REQUESTS_PER_SECOND",
     .meaning = "Requests to the HTTP API (accounts, history) one address may send in a second, "
                "and twice as many at once; one more is answered `429`",
     .default_for = [](Component) -> std::string_view { return "20"; },
     .computed_default = {},
     .apply = apply_api_requests,
     .only = Component::fix_gateway},
    {.variable = "DSE_FIX_LOGONS_PER_MINUTE",
     .meaning = "FIX logons taken from one address in a minute; one more shuts the address out "
                "for 15 minutes",
     .default_for = [](Component) -> std::string_view { return "10"; },
     .computed_default = {},
     .apply = apply_fix_logons,
     .only = Component::fix_gateway},
}};

/// `DSE_HEALTH_ADDR` → `health_addr`.
std::string toml_key(std::string_view variable) {
  std::string key(variable.substr(kPrefix.size()));
  std::ranges::transform(key, key.begin(),
                         [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return key;
}

const Option* find_option_by_key(std::string_view key) {
  const auto* const found = std::ranges::find_if(
      kOptions, [&](const Option& option) { return toml_key(option.variable) == key; });
  return found == kOptions.end() ? nullptr : found;
}

void apply_toml(Component component, Config& config, std::string_view text, std::string_view name,
                std::vector<std::string>& errors) {
  toml::table table;
  try {
    table = toml::parse(text, name);
  } catch (const toml::parse_error& error) {
    errors.push_back(
        std::format("{}: line {}: {}", name, error.source().begin.line, error.description()));
    return;
  }
  for (const auto& [key, value] : table) {
    const Option* const option = find_option_by_key(key.str());
    if (option == nullptr) {
      errors.push_back(std::format("{}: unknown key '{}'", name, key.str()));
      continue;
    }
    if (!option->is_for(component)) {
      continue;  // another component's, in a file they share
    }
    // The type is checked before the value is read: toml++ converts between
    // numeric types on request, and a float out of range of an integer is
    // undefined behaviour there.
    std::string value_text;
    if (value.is_string()) {
      value_text = value.value_or(std::string{});
    } else if (value.is_integer()) {
      value_text = std::to_string(value.value_or(std::int64_t{0}));
    } else {
      errors.push_back(std::format("{}: {}: must be a string or an integer", name, key.str()));
      continue;
    }
    if (auto error = option->apply(config, value_text)) {
      errors.push_back(std::format("{}: {}: {}", name, key.str(), *error));
    }
  }
}

std::expected<LoadedConfig, std::vector<std::string>> load(Component component,
                                                           const Environment& environment,
                                                           const std::string* toml_text,
                                                           std::string_view toml_name) {
  LoadedConfig loaded;
  std::vector<std::string> errors;

  for (const Option& option : kOptions) {
    if (const auto text = option.default_for(component);
        option.is_for(component) && !text.empty()) {
      [[maybe_unused]] const auto error = option.apply(loaded.config, text);
    }
  }
  loaded.config.node_name = hostname();

  if (toml_text != nullptr) {
    apply_toml(component, loaded.config, *toml_text, toml_name, errors);
  }

  for (const auto& [variable, value] : environment) {
    if (!variable.starts_with(kPrefix) || variable == kConfigVariable) {
      continue;
    }
    const auto* const option = std::ranges::find(kOptions, variable, &Option::variable);
    if (option == kOptions.end()) {
      if (std::ranges::contains(kOfTheDeployment, variable)) {
        continue;
      }
      loaded.warnings.push_back(std::format("{}: unknown variable, ignored", variable));
      continue;
    }
    if (!option->is_for(component)) {
      continue;  // another component's, in an environment they share
    }
    if (auto error = option->apply(loaded.config, value)) {
      errors.push_back(std::format("{}: {}", variable, *error));
    }
  }

  if (!errors.empty()) {
    return std::unexpected(std::move(errors));
  }
  return loaded;
}

}  // namespace

std::string_view component_name(Component component) {
  switch (component) {
    case Component::matching_engine:
      return "matching-engine";
    case Component::data_service:
      return "data-service";
    case Component::fix_gateway:
      return "fix-gateway";
  }
  return "unknown";
}

Environment process_environment() {
  Environment environment;
  for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) {
    const std::string_view text(*entry);
    const auto equals = text.find('=');
    if (equals != std::string_view::npos) {
      environment.emplace(text.substr(0, equals), text.substr(equals + 1));
    }
  }
  return environment;
}

std::expected<LoadedConfig, std::vector<std::string>> load_config(Component component,
                                                                  const Environment& environment) {
  const auto file = environment.find(kConfigVariable);
  if (file == environment.end()) {
    return load(component, environment, nullptr, {});
  }
  std::ifstream stream(file->second, std::ios::binary);
  if (!stream) {
    return std::unexpected(
        std::vector{std::format("{}: cannot read '{}'", kConfigVariable, file->second)});
  }
  const std::string text((std::istreambuf_iterator<char>(stream)),
                         std::istreambuf_iterator<char>());
  return load(component, environment, &text, file->second);
}

std::expected<LoadedConfig, std::vector<std::string>> load_config(Component component,
                                                                  const Environment& environment,
                                                                  std::string_view toml_text,
                                                                  std::string_view toml_name) {
  const std::string text(toml_text);
  return load(component, environment, &text, toml_name);
}

std::string configuration_document() {
  std::string document =
      "# Configuration\n"
      "\n"
      "<!-- Generated by scripts/gen.sh from common/src/config.cpp. Do not edit. -->\n"
      "\n"
      "Every component is configured by environment variables. `DSE_CONFIG` may name a TOML "
      "file that sets the same options; its keys are the variable names in lower case without "
      "the `DSE_` prefix (`DSE_HEALTH_ADDR` is `health_addr`), and its values are strings or "
      "integers. A value in the environment wins over the file, and the file wins over the "
      "default.\n"
      "\n"
      "A component given an invalid configuration prints every error at once and exits with "
      "status 2. A `DSE_` variable it does not know is logged as a warning and ignored; an "
      "unknown key in the file is an error.\n";
  for (const Component component :
       {Component::matching_engine, Component::data_service, Component::fix_gateway}) {
    document += std::format(
        "\n## dse-{}\n\n| Variable | Meaning | Default |\n|---|---|---|\n"
        "| `{}` | TOML file overlaid on the defaults | none |\n",
        component_name(component), kConfigVariable);
    for (const Option& option : kOptions) {
      if (!option.is_for(component)) {
        continue;
      }
      const auto default_text = option.default_for(component);
      document += std::format("| `{}` | {} | {} |\n", option.variable, option.meaning,
                              default_text.empty() ? std::string(option.computed_default)
                                                   : std::format("`{}`", default_text));
    }
  }
  return document;
}

}  // namespace dse

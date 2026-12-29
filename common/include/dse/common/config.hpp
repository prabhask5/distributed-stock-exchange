#pragma once

#include <cstdint>
#include <expected>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/common/net.hpp"

namespace dse {

enum class Component : std::uint8_t { matching_engine, data_service, fix_gateway };

/// `matching-engine`, `data-service` or `fix-gateway`; the binary is `dse-<name>`.
[[nodiscard]] std::string_view component_name(Component component);

enum class LogLevel : std::uint8_t { trace, debug, info, warn, error };

/// What carries DDS between hosts (§ Messaging); shared memory is used within one.
enum class DdsTransport : std::uint8_t { udp, tcp };

/// The configuration every component shares (§ Topology).
struct Config {
  std::uint32_t domain_id = 0;
  std::vector<SocketAddress> discovery;
  std::optional<SocketAddress> discovery_server;
  std::string node_name;
  SocketAddress health_addr;
  LogLevel log_level = LogLevel::info;
  std::filesystem::path data_dir;
  /// Interface names or addresses; empty is `auto`.
  std::vector<std::string> dds_interfaces;
  std::uint32_t dds_max_message = 0;
  DdsTransport dds_transport = DdsTransport::udp;
  /// Whether processes on one host reach each other through shared memory (§ Messaging: not by
  /// default).
  bool dds_shared_memory = false;

  // The matching engine's own (§ Matching engine).
  /// The names of the markets this engine owns; empty is every market there is.
  std::vector<std::string> markets;
  /// `spin`, `adaptive` or `park`.
  std::string idle;
  /// The processors its threads are pinned to, in the order they are started; empty for none.
  std::vector<std::uint32_t> cpu_affinity;
  /// Records in a journal segment file.
  std::uint64_t journal_segment_records = 0;
  std::uint64_t retransmit_window = 0;
  /// A snapshot is written when the journal has this many records more than at the last one.
  std::uint64_t snapshot_records = 0;
  std::uint32_t engine_threads = 1;
  std::uint32_t max_orders = 0;
  /// Every symbol's book snapshot is published once in this many milliseconds; 0 for none.
  std::uint32_t snapshot_interval_ms = 0;
  /// Whether a journal batch is made durable before its inputs are matched.
  bool journal_sync = true;

  // The data service's own (§ Data service).
  /// Where the seed files are, read when the database has no reference data.
  std::filesystem::path seed_dir;
  /// Start from an empty database and the seed, whatever is there (previews).
  bool seed_reset = false;
  /// Which shard of the data services this one is: its RPC partition is `s<shard>`.
  std::uint32_t shard = 0;
  /// Days a guest account may go unused before it is deleted, and days of
  /// candles and of prints that are kept; hours of what the simulated
  /// traders did (§ Data service).
  std::uint32_t guest_idle_days = 0;
  std::uint32_t retention_days = 0;
  std::uint32_t print_days = 0;
  std::uint32_t bot_history_hours = 0;
  /// Execution reports kept of a person's account.
  std::uint32_t account_history = 0;

  // The gateway's own (§ Gateway).
  /// Where FIX clients connect.
  SocketAddress fix_addr;
  /// What a FIX client's `TargetCompID` must be.
  std::string fix_comp_id;
  /// Where the web terminal and the API are served (§ Web API); none with `off`.
  std::optional<SocketAddress> http_addr;
  /// The built web terminal's files.
  std::filesystem::path web_dir;
  /// What session cookies are signed with; empty for one made at start.
  std::string session_secret;
  /// The GitHub OAuth app people sign in with (§ Web API); none without a client id.
  std::string github_client_id;
  std::string github_client_secret;
  /// The GitHub login of whose exchange this is (§ News); empty for nobody's.
  std::string owner;
  /// Where GitHub's sign-in pages and its API are.
  std::string github_url;
  std::string github_api_url;
  /// Cloudflare Turnstile on guest creation (§ Security); none without a secret.
  std::string turnstile_secret;
  std::string turnstile_site_key;
  std::string turnstile_url;
  /// The origins a browser's state-changing request may come from.
  std::vector<std::string> allowed_origins;
  /// Proxies that are believed about who the visitor is: addresses and networks.
  std::vector<std::string> trusted_proxies;
  /// The header they say it in, in lower case.
  std::string address_header;
  /// Guest accounts one address may make in an hour.
  std::uint32_t guests_per_hour = 0;
  /// … and everybody together, through this gateway.
  std::uint32_t guests_per_hour_total = 0;
  /// Orders, changes and cancels a second of all guests together.
  std::uint32_t guest_orders_per_second = 0;
  /// WebSocket connections one address may have.
  std::uint32_t ws_connections_per_address = 0;
  /// … and all of them together.
  std::uint32_t ws_connections_total = 0;
  /// Logons taken from one address in a minute.
  std::uint32_t fix_logons_per_minute = 0;
  /// The simulator (§ Simulator): on in exactly one gateway of a deployment.
  bool sim = false;
  /// Its seed; 0 for one from the clock at start.
  std::uint64_t sim_seed = 0;
  /// Order messages a second a symbol, on average, all bots together.
  std::uint32_t sim_rate = 0;
  /// Requests to the API one address may send in a second.
  std::uint32_t api_requests_per_second = 0;
  /// Event loops of the HTTP listener, a thread each.
  std::uint32_t http_threads = 0;
  /// Orders open at a time through this gateway.
  std::uint32_t gateway_max_orders = 0;
  /// With both, FIX is taken over TLS with this certificate and key (PEM files).
  std::filesystem::path fix_tls_cert;
  std::filesystem::path fix_tls_key;
};

using Environment = std::map<std::string, std::string, std::less<>>;

/// The environment of this process.
[[nodiscard]] Environment process_environment();

struct LoadedConfig {
  Config config;
  /// Things worth telling the operator that do not stop the start.
  std::vector<std::string> warnings;
};

/// Builds the configuration: defaults, overlaid by the TOML file named in
/// `DSE_CONFIG`, overlaid by the environment. Returns every error found, never
/// only the first.
[[nodiscard]] std::expected<LoadedConfig, std::vector<std::string>> load_config(
    Component component, const Environment& environment);

/// The same, with the TOML text given directly instead of read from a file.
[[nodiscard]] std::expected<LoadedConfig, std::vector<std::string>> load_config(
    Component component, const Environment& environment, std::string_view toml_text,
    std::string_view toml_name);

/// The full text of `docs/configuration.md`.
[[nodiscard]] std::string configuration_document();

}  // namespace dse

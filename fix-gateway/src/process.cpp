#include "dse/gateway/process.hpp"
#include "dse/gateway/margin_desk.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "dse/common/log.hpp"
#include "dse/dds/node.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/schedule.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/api/stream.hpp"
#include "dse/gateway/api/sweep.hpp"
#include "dse/gateway/api/web.hpp"
#include "dse/gateway/connection.hpp"
#include "dse/gateway/fetch.hpp"
#include "dse/gateway/fix_server.hpp"
#include "dse/gateway/http.hpp"
#include "dse/gateway/sim/bots.hpp"
#include "dse/gateway/source_address.hpp"
#include "dse/gateway/tcp.hpp"

namespace dse::gateway {
namespace {

[[nodiscard]] std::int64_t unix_now() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::system_clock::now().time_since_epoch())
      .count();
}

/// A gateway's id: different at every start, never 0.
[[nodiscard]] std::uint64_t random_id() {
  std::random_device device;
  for (;;) {
    const std::uint64_t id = (std::uint64_t{device()} << 32) | device();
    if (id != 0) {
      return id;
    }
  }
}

constexpr std::string_view kMarketsPath = "/api/v1/markets";
constexpr std::string_view kInstrumentsPath = "/api/v1/instruments";
constexpr std::string_view kConfigPath = "/api/v1/config";
constexpr std::string_view kTopologyPath = "/api/v1/topology";
constexpr std::string_view kFirmsPath = "/api/v1/firms";
constexpr std::string_view kTradersPath = "/api/v1/traders";
constexpr std::string_view kNewsPath = "/api/v1/news";
constexpr std::string_view kHistoryPath = "/api/v1/exchange/history";
constexpr std::string_view kCompaniesPath = "/api/v1/companies";
constexpr std::string_view kSpeedPath = "/api/v1/speed";

class Gateway final : public RunningService,
                      private TcpEvents,
                      private fix::Transport,
                      private fix::Asker,
                      private fix::MarketView,
                      private api::WsMarket,
                      private dds::Waker,
                      private FirmEvents,
                      private WorldEvents,
                      private Replies {
 public:
  explicit Gateway(const ServiceContext& context)
      : config_(&context.config), health_(&context.health), metrics_(&context.metrics) {}
  Gateway(const Gateway&) = delete;
  Gateway& operator=(const Gateway&) = delete;
  Gateway(Gateway&&) = delete;
  Gateway& operator=(Gateway&&) = delete;

  ~Gateway() override {
    stopping_.store(true, std::memory_order_relaxed);
    if (tcp_) {
      tcp_->wake();
    }
    if (thread_.joinable()) {
      thread_.join();
    }
    // The listener's threads hand requests to this object: they end first.
    http_.reset();
    // So does the thread that asks GitHub: what waits there is dropped.
    fetcher_.reset();
    // The web's sessions end like the FIX ones, while there is still somewhere to say so.
    stream_.reset();
    web_.reset();
    sweep_.reset();
    // The bots' sessions too: their orders are cancelled (they asked for that).
    desk_.reset();
    bots_.reset();
    // The FIX sessions end as if their clients had gone, while there is still somewhere to send
    // the cancels of those that asked for them.
    if (connection_) {
      connection_->book_events(nullptr);
      connection_->firm_events(nullptr);
      connection_->world_events(nullptr);
    }
    fix_.reset();
    // Fast DDS wakes this gateway's sockets from a thread of its own for as long as there is
    // a reader: the readers go before the sockets do.
    connection_.reset();
    participant_.reset();
  }

  [[nodiscard]] std::expected<void, std::string> start() {
    health_->set_starting("messaging");
    dds::ParticipantOptions options = dds::ParticipantOptions::from(*config_);
    options.metrics = metrics_;
    auto participant = dds::Participant::create(std::move(options));
    if (!participant) {
      return std::unexpected(std::move(participant.error()));
    }
    participant_ = std::move(*participant);
    const std::uint64_t id = random_id();
    SessionsOptions sessions;
    sessions.gateway_id = id;
    sessions.max_orders = config_->gateway_max_orders;
    sessions.all_guests_rate = {.per_second = config_->guest_orders_per_second,
                                .burst = std::int64_t{2} * config_->guest_orders_per_second};
    auto connection = Connection::create(*participant_, {.sessions = sessions});
    if (!connection) {
      return std::unexpected(std::move(connection.error()));
    }
    connection_ = std::move(*connection);
    connection_->answers_to(this);
    connection_->world_events(this);
    auto announcer = dds::NodeAnnouncer::create(*participant_, wire::NodeKind::NODE_GATEWAY,
                                                config_->node_name, id);
    if (!announcer) {
      return std::unexpected(std::move(announcer.error()));
    }
    announcer_ = std::make_unique<dds::NodeAnnouncer>(std::move(*announcer));
    desk_ = std::make_unique<MarginDesk>(connection_->sessions(), marks_,
                                         [this](std::uint64_t account_id, SymbolKey symbol,
                                                bool sold) { closing(account_id, symbol, sold); });
    if (config_->sim) {
      // § Simulator: the bots, in this gateway. A seed from the clock unless one was given.
      const std::uint64_t seed =
          config_->sim_seed != 0 ? config_->sim_seed : std::random_device{}() | 1U;
      bots_ = std::make_unique<sim::Bots>(
          connection_->sessions(),
          [this](wire::ServiceRequest request) { return connection_->ask(std::move(request)); },
          sim::Options{.seed = seed, .rate = static_cast<double>(config_->sim_rate)},
          sim::Voice{.headline =
                         [this](const wire::Headline& headline) { connection_->ask_for(headline); },
                     .said = [this](const wire::Said& said) { connection_->tell(said); },
                     .raced = [this](const wire::RaceRun& race) { connection_->tell(race); },
                     .quoting = [this](const wire::Quoting& all) { connection_->tell(all); }});
      LOG_INFO(log::logger(), "simulator on: seed {}, {} messages a second a symbol at most", seed,
               config_->sim_rate);
    }

    auto tcp =
        TcpServer::listen(config_->fix_addr, {.tls_certificate = config_->fix_tls_cert.string(),
                                              .tls_key = config_->fix_tls_key.string()});
    if (!tcp) {
      return std::unexpected(std::format("FIX: {}", tcp.error()));
    }
    tcp_ = std::move(*tcp);
    fix::ServerOptions fix_options;
    fix_options.comp_id = config_->fix_comp_id;
    fix_options.max_attempts = static_cast<int>(config_->fix_logons_per_minute);
    fix::Asker& asker = *this;
    fix::Transport& transport = *this;
    const fix::MarketView& market = *this;
    fix_ = std::make_unique<fix::Server>(fix_options, connection_->sessions(), asker, transport,
                                         &market);
    book_fanout_.listeners.push_back(&fix_->book_events());
    connection_->book_events(&book_fanout_);
    LOG_INFO(log::logger(), "gateway {}: FIX 4.4 as {} on {}{}", id, config_->fix_comp_id,
             to_string(config_->fix_addr), tcp_->tls() ? " over TLS" : "");

    if (config_->http_addr) {
      if (!config_->github_client_id.empty() &&
          (config_->github_client_secret.empty() || config_->session_secret.empty() ||
           config_->allowed_origins.empty())) {
        // A sign-in that a restart forgets, or that cannot say where GitHub is to send people
        // back to, is not one to offer.
        return std::unexpected(
            "DSE_GITHUB_CLIENT_ID needs DSE_GITHUB_CLIENT_SECRET, DSE_SESSION_SECRET and "
            "DSE_ALLOWED_ORIGINS");
      }
      if (config_->turnstile_secret.empty() != config_->turnstile_site_key.empty()) {
        return std::unexpected(
            "DSE_TURNSTILE_SECRET and DSE_TURNSTILE_SITE_KEY are set together or not at all");
      }
      proxies_ = SourceAddress{config_->trusted_proxies};
      api::WebOptions web{.session_secret = config_->session_secret,
                          .allowed_origins = config_->allowed_origins,
                          .github_client_id = config_->github_client_id,
                          .github_client_secret = config_->github_client_secret,
                          .github_url = config_->github_url,
                          .github_api_url = config_->github_api_url,
                          .turnstile_secret = config_->turnstile_secret,
                          .turnstile_url = config_->turnstile_url,
                          .owner = config_->owner,
                          .trusted_proxies = config_->trusted_proxies,
                          .guests_per_address = config_->guests_per_hour,
                          .guests_per_network = config_->guests_per_hour * 10,
                          .guests_in_all = config_->guests_per_hour_total,
                          .requests_per_second = config_->api_requests_per_second};
      if (web.session_secret.empty()) {
        web.session_secret = api::new_session_token();
        own_secret_ = true;
        LOG_WARNING(log::logger(),
                    "no DSE_SESSION_SECRET: web sessions end with this gateway and are not "
                    "another gateway's");
      }
      fix::Asker& data_service = *this;
      api::WsAccounts ws_accounts{.sessions = &connection_->sessions(),
                                  .asker = &data_service,
                                  .session_secret = web.session_secret,
                                  .allowed_origins = web.allowed_origins,
                                  .patience = 5'000'000'000,
                                  .connections_per_address = config_->ws_connections_per_address,
                                  .connections_in_all = config_->ws_connections_total,
                                  .gateway = config_->node_name,
                                  .trusted_proxies = web.trusted_proxies};
      // GitHub and Turnstile are asked from a thread of their own.
      Fetch* github = nullptr;
      if (!web.github_client_id.empty() || !web.turnstile_secret.empty()) {
        fetcher_ = std::make_unique<Fetcher>(FetcherOptions{});
        github = &core_fetch_;
        LOG_INFO(log::logger(), "sign-in with GitHub: {}; Turnstile on guest accounts: {}",
                 web.github_client_id.empty() ? "off" : web.github_url,
                 web.turnstile_secret.empty() ? "off" : web.turnstile_url);
      }
      const api::SiteConfig site{
          .v = api::kVersion,
          .github = !web.github_client_id.empty(),
          .turnstile_site_key = config_->turnstile_site_key.empty()
                                    ? std::nullopt
                                    : std::optional{config_->turnstile_site_key}};
      sweep_ = std::make_unique<api::SessionSweep>(connection_->sessions());
      web_ = std::make_unique<api::WebApi>(std::move(web), data_service, github, sweep_.get());
      ws_out_.http = &http_;
      const api::WsMarket& ws_market = *this;
      stream_ = std::make_unique<api::WebSocketApi>(ws_out_, ws_market, std::move(ws_accounts));
      book_fanout_.listeners.push_back(stream_.get());
      web_->shows(firms_);
      web_->shows(stream_->world(),
                  [this](const wire::Headline& headline) { connection_->ask_for(headline); });
      connection_->firm_events(this);
      auto http = HttpServer::start(
          {.address = *config_->http_addr,
           .threads = config_->http_threads,
           .web_dir = config_->web_dir,
           .documents = {std::string{kMarketsPath}, std::string{kInstrumentsPath},
                         std::string{kConfigPath}, std::string{kTopologyPath},
                         std::string{kFirmsPath}, std::string{kTradersPath}, std::string{kNewsPath},
                         std::string{kHistoryPath}, std::string{kCompaniesPath},
                         std::string{kSpeedPath}},
           .turnstile = !config_->turnstile_site_key.empty(),
           .address_header = config_->address_header,
           // On a thread of the listener: the request waits for the gateway's own thread,
           // which is woken for it.
           .api =
               [this](ApiRequest request, ApiRespond respond) {
                 hand_over([this, request = std::move(request), respond = std::move(respond)] {
                   check_proxy(request);
                   web_->handle(request, respond, now_);
                 });
               },
           .ws = {.opened =
                      [this](WsOpened opened) {
                        hand_over([this, opened = std::move(opened)] { stream_->opened(opened); });
                      },
                  .message =
                      [this](WsId id, std::string text) {
                        hand_over(
                            [this, id, text = std::move(text)] { stream_->message(id, text); });
                      },
                  .closed = [this](WsId id) { hand_over([this, id] { stream_->closed(id); }); },
                  .caught_up =
                      [this](WsId id) { hand_over([this, id] { stream_->caught_up(id); }); }}},
          *health_);
      if (!http) {
        return std::unexpected(std::format("HTTP: {}", http.error()));
      }
      http_ = std::move(*http);
      http_->publish(kConfigPath, api::write(site));
      LOG_INFO(log::logger(), "HTTP on {}, {} files of the terminal",
               to_string(*config_->http_addr), http_->files());
    }

    dds::Waker& waker = *this;
    connection_->wake(waker);
    health_->set_starting("waiting for reference data");
    thread_ = std::thread([this] { run(); });
    return {};
  }

 private:
  /// One thread does everything: what the clients sent, what the exchange
  /// sent, and the clocks. It sleeps in its sockets, and is woken by a
  /// client's bytes or by Fast DDS when anything has arrived for it: an
  /// order's report goes back to its client as soon as it is here. The
  /// longest sleep is what its timers can bear.
  void run() {
    constexpr int kLongestSleepMs = 20;
    bool ready = false;
    // What arrived before the readers woke anyone.
    std::size_t happened = 1;
    while (!stopping_.load(std::memory_order_relaxed)) {
      now_ = unix_now();
      health_->beat();
      fix_->tick(now_);
      // A turn that found something looks again before it sleeps: more may have come meanwhile.
      happened = tcp_->poll(*this, happened != 0 ? 0 : kLongestSleepMs);
      now_ = unix_now();
      happened += connection_->poll(now_);
      happened += take_requests();
      if (bots_) {
        bots_->tick(now_, connection_->books(), connection_->instruments(),
                    connection_->market_records());
      }
      desk_->tick(now_);
      connection_->flush();
      messages_ += happened;
      announcer_->tick(
          now_, health_->phase(),
          {.messages = messages_,
           .fix_sessions = static_cast<std::uint32_t>(fix_->logged_on()),
           .web_connections = static_cast<std::uint32_t>(stream_ ? stream_->connections() : 0),
           .hears = connection_->data_service(now_)});
      if (stream_) {
        // What the books did in this turn goes to the web's subscribers once, at its end.
        stream_->flush();
      }
      publish_reference();
      if (!ready && connection_->knows_what_is_listed(now_)) {
        ready = true;
        // Whoever comes because it is ready is answered with what is listed.
        published_at_ = 0;
        publish_reference();
        health_->set_ready();
        LOG_INFO(log::logger(), "ready: {} markets", connection_->markets());
      }
      if (ready) {
        mind_versions();
        mind_the_secret();
      }
    }
    drain();
  }

  /// A peer that speaks another version of the protocol (§ Messaging) is said once and shown in
  /// the health for as long as it is there: nothing it is asked would be answered.
  void mind_versions() {
    std::string stranger = connection_->stranger(now_);
    if (stranger == stranger_) {
      return;
    }
    stranger_ = std::move(stranger);
    if (stranger_.empty()) {
      health_->set_ready();
    } else {
      LOG_ERROR(log::logger(), "{}", stranger_);
      health_->set_degraded(stranger_);
    }
  }

  /// Gateways behind one address need the same secret: a visitor's next request may come to any
  /// of them, and one that did not sign the session takes it for nobody's.
  void mind_the_secret() {
    if (own_secret_ && connection_->other_gateways() != 0) {
      own_secret_ = false;  // said once
      LOG_ERROR(log::logger(),
                "another gateway is at work, and this one has no DSE_SESSION_SECRET: whoever "
                "signs in at one is not signed in at the other");
    }
  }

  /// From a thread of the listener: `task` is for the gateway's own thread, which is woken
  /// for it.
  void hand_over(std::function<void()> task) {
    {
      const std::scoped_lock lock(inbox_mutex_);
      inbox_.push_back(std::move(task));
    }
    tcp_->wake();
  }

  /// What the listener's threads have handed over: requests to the web API, and what
  /// happened on the WebSocket.
  std::size_t take_requests() {
    if (!web_) {
      return 0;
    }
    stream_->tick(now_);
    sweep_->tick(now_);
    std::vector<std::function<void()>> tasks;
    {
      const std::scoped_lock lock(inbox_mutex_);
      tasks.swap(inbox_);
    }
    for (const std::function<void()>& task : tasks) {
      task();
    }
    web_->tick(now_);
    return tasks.size();
  }

  /// Says once, for each, what makes visitors share one address's limits (§ Security): a proxy
  /// that is not trusted, and trusted ones that say nothing of the visitor.
  void check_proxy(const ApiRequest& request) {
    if (request.forwarded_for.empty()) {
      return;
    }
    if (!proxies_.trusts(request.address)) {
      if (!std::exchange(warned_untrusted_, true)) {
        LOG_WARNING(log::logger(),
                    "a request from {} says whom it is for ({}), and {} is not in "
                    "DSE_TRUSTED_PROXIES: if it is your reverse proxy, all its visitors share the "
                    "limits of one address",
                    request.address, config_->address_header, request.address);
      }
    } else if (const auto visitor = proxies_.visitor(request.address, request.forwarded_for);
               proxies_.trusts(visitor) && !std::exchange(warned_no_visitor_, true)) {
      LOG_WARNING(log::logger(),
                  "the proxy at {} says that its visitor is {}, a trusted proxy itself ({}): if "
                  "every visitor looks like that, set DSE_CLIENT_ADDRESS_HEADER to the header "
                  "that has the visitor's address",
                  request.address, visitor, config_->address_header);
    }
  }

  /// The markets and the instruments, with their phases and bands, for the HTTP listener to
  /// answer with (§ Web API): made anew twice a second, and published when they have changed.
  void publish_reference() {
    constexpr std::int64_t kEvery = 500'000'000;
    constexpr std::int64_t kFirmsEvery = 5'000'000'000;
    if (!http_ || now_ - published_at_ < kEvery) {
      return;
    }
    published_at_ = now_;
    const auto& markets = connection_->market_records();
    const auto& instruments = connection_->instruments();
    std::string body;
    // Until all of it is known these are `503`, and not a market with nothing in it.
    if (!markets_json_.empty() || connection_->knows_what_is_listed(now_)) {
      body = api::write(api::markets(markets, instruments, connection_->books()));
      if (body != markets_json_) {
        markets_json_ = body;
        http_->publish(kMarketsPath, std::move(body));
      }
      api::Instruments listed = api::instruments(markets, instruments, connection_->books());
      for (api::InstrumentInfo& info : listed.instruments) {
        const api::World& world = stream_->world();
        if (const std::int64_t shares = world.shares(info.symbol); shares > 0) {
          info.shares = shares;
        }
        if (world.is_fund(info.symbol)) {
          info.fund = true;
        }
      }
      body = api::write(listed);
      if (body != instruments_json_) {
        instruments_json_ = body;
        http_->publish(kInstrumentsPath, std::move(body));
      }
    }
    if (now_ - firms_at_ >= kFirmsEvery && firms_.settled(now_) &&
        connection_->knows_what_is_listed(now_)) {
      firms_at_ = now_;
      body = api::write(firms_.firms(instruments, connection_->books()));
      if (body != firms_json_) {
        firms_json_ = body;
        http_->publish(kFirmsPath, std::move(body));
      }
    }
    if (now_ - world_at_ >= kFirmsEvery && firms_.settled(now_) && !markets.empty() &&
        connection_->knows_what_is_listed(now_)) {
      world_at_ = now_;
      api::World& world = stream_->world();
      world.listed(instruments, dds::schedule_of(markets.front().schedule()));
      publish(kTradersPath, api::write(world.traders()), traders_json_);
      publish(kNewsPath, api::write(world.news(now_, connection_->books())), news_json_);
      publish(kHistoryPath, api::write(world.history()), history_json_);
      publish(kCompaniesPath, api::write(world.companies(now_)), companies_json_);
      measure_speed(world);
      publish(kSpeedPath, api::write(world.speed()), speed_json_);
    }
    body = api::write(topology());
    if (body != topology_json_) {
      topology_json_ = body;
      http_->publish(kTopologyPath, std::move(body));
    }
  }

  /// A document, when it is not what was published last.
  void publish(std::string_view path, std::string body, std::string& last) {
    if (body != last) {
      last = body;
      http_->publish(path, std::move(body));
    }
  }

  /// Positions of an account are being closed for it: of a simulated firm, that is news.
  void closing(std::uint64_t account_id, SymbolKey symbol, bool sold) {
    LOG_INFO(log::logger(), "account {} owes more than it may: {} {}", account_id,
             sold ? "selling its" : "buying back", symbol_text(symbol));
    const auto firm = firm_names_.find(account_id);
    if (firm == firm_names_.end()) {
      return;
    }
    wire::Headline headline;
    headline.id(random_id());
    headline.kind(wire::HeadlineKind::TRADER_NEWS);
    headline.title(std::format("{} has to {}", firm->second,
                               sold ? "sell to pay back its loans" : "buy back what it bet against")
                       .c_str());
    headline.detail(
        std::format("Its lenders want their money, starting with {}.", symbol_text(symbol))
            .c_str());
    wire::HeadlineEffect effect;
    effect.symbol(symbol_text(symbol));
    headline.effects().push_back(effect);
    headline.mood_bp(-300);
    headline.trader(firm->second.c_str());
    connection_->ask_for(headline);
  }

  /// The programs of the exchange that this gateway hears of now (§ Web API).
  /// What all engines do together, and how long the slowest of them takes to answer.
  void measure_speed(api::World& world) const {
    std::uint64_t messages = 0;
    std::uint32_t p50 = 0;
    std::uint32_t p99 = 0;
    for (const Connection::Node& node : connection_->nodes(now_)) {
      if (node.kind == Connection::Node::Kind::engine) {
        messages += node.rate;
        p50 = std::max(p50, node.ack_p50_us);
        p99 = std::max(p99, node.ack_p99_us);
      }
    }
    world.measured(now_, messages, p50, p99);
  }

  [[nodiscard]] api::Topology topology() const {
    api::Topology body;
    for (const Connection::Node& node : connection_->nodes(now_)) {
      api::TopologyNode shown{
          .kind = node.kind == Connection::Node::Kind::engine    ? "engine"
                  : node.kind == Connection::Node::Kind::gateway ? "gateway"
                                                                 : "data-service",
          .name = node.name,
          .health = node.health == Connection::Node::Health::ready      ? "ready"
                    : node.health == Connection::Node::Health::degraded ? "degraded"
                                                                        : "starting",
          .messages_per_second = node.rate,
          .markets = std::nullopt,
          .ack_p50_us = std::nullopt,
          .ack_p99_us = std::nullopt,
          .fix_sessions = std::nullopt,
          .web_connections = std::nullopt,
          .self = std::nullopt,
          .leads = std::nullopt};
      if (node.kind == Connection::Node::Kind::engine) {
        std::vector<std::string> owned;
        owned.reserve(node.markets.size());
        for (const std::uint16_t market_id : node.markets) {
          owned.push_back(market_name(market_id));
        }
        std::ranges::sort(owned);
        shown.markets = std::move(owned);
        if (node.ack_p99_us > 0) {
          shown.ack_p50_us = node.ack_p50_us;
          shown.ack_p99_us = node.ack_p99_us;
        }
      } else if (node.kind == Connection::Node::Kind::gateway) {
        shown.fix_sessions = node.fix_sessions;
        shown.web_connections = node.web_connections;
        if (node.id == announcer_->node_id()) {
          shown.self = true;
        }
      } else {
        shown.leads = node.leads;
      }
      body.nodes.push_back(std::move(shown));
    }
    return body;
  }

  /// § Deployment: told to stop, the gateway takes no more clients, logs out those it has with
  /// `gateway restarting`, lets go of their accounts' leases, and is gone within ten seconds
  /// whether or not they have answered.
  void drain() {
    constexpr std::int64_t kLongest = 8'000'000'000;
    // What was last written (the releases of the leases) is given this long to leave.
    constexpr std::int64_t kSettle = 200'000'000;
    // And the word that they have arrived this long: another data service may be taking over from
    // the one they went to, or the whole exchange is stopping and there is none.
    constexpr std::int64_t kReleased = 3'000'000'000;
    health_->set_degraded("draining");
    tcp_->stop_listening();
    // The bots leave first, as clients do: their orders are cancelled and their leases go.
    desk_.reset();
    bots_.reset();
    now_ = unix_now();
    connection_->sessions().leave(now_);
    const std::int64_t began = now_;
    const std::size_t clients = fix_->connections();
    fix_->drain(now_);
    if (stream_) {
      stream_->tick(now_);
      stream_->drain();
    }
    std::int64_t done_at = 0;
    while (now_ - began < kLongest) {
      fix_->tick(now_);
      tcp_->poll(*this, 10);
      now_ = unix_now();
      connection_->poll(now_);
      take_requests();
      if (!fix_->drained() || tcp_->connections() != 0) {
        continue;
      }
      if (done_at == 0) {
        done_at = now_;
      }
      const bool released = connection_->sessions().releasing() == 0;
      if (now_ - done_at >= (released ? kSettle : kReleased)) {
        break;
      }
    }
    LOG_INFO(log::logger(), "drained: {} clients logged out in {} ms, {} left", clients,
             (now_ - began) / 1'000'000, tcp_->connections());
  }

  // TcpEvents
  void connected(TcpConnectionId connection, std::string_view address) override {
    fix_->connected(connection, address, now_);
  }
  void received(TcpConnectionId connection, std::string_view bytes) override {
    fix_->received(connection, bytes, now_);
  }
  void disconnected(TcpConnectionId connection) override { fix_->disconnected(connection, now_); }

  // fix::Transport
  void send(fix::ConnectionId connection, std::string_view bytes) override {
    tcp_->send(connection, bytes);
  }
  void close(fix::ConnectionId connection) override { tcp_->close(connection); }
  [[nodiscard]] std::size_t backlog(fix::ConnectionId connection) const override {
    return tcp_->pending(connection);
  }

  // fix::MarketView
  [[nodiscard]] bool listed(std::string_view symbol) const override {
    return symbol.size() <= 8 && connection_->listed(symbol_key(symbol));
  }
  [[nodiscard]] const Book* book(std::string_view symbol) const override {
    return connection_->books().find(symbol_key(symbol));
  }
  [[nodiscard]] const Books& books() const override { return connection_->books(); }
  // api::WsMarket (`listed` and `book` are the same question as the FIX server's)
  [[nodiscard]] std::string market_name(std::uint16_t market_id) const override {
    for (const wire::Market& market : connection_->market_records()) {
      if (market.market_id() == market_id) {
        return market.name().c_str();
      }
    }
    return {};
  }
  [[nodiscard]] bool has_market(std::string_view name) const override {
    return std::ranges::any_of(connection_->market_records(), [&](const wire::Market& market) {
      return name == market.name().c_str();
    });
  }

  [[nodiscard]] std::int64_t ends(std::uint16_t market_id, wire::Phase phase) const override {
    for (const wire::Market& market : connection_->market_records()) {
      if (market.market_id() == market_id) {
        const trading::PhaseWindow window =
            trading::phase_at(dds::schedule_of(market.schedule()), now_);
        // The schedule's phases are the wire's, by their values.
        return static_cast<std::uint32_t>(window.phase) == static_cast<std::uint32_t>(phase)
                   ? window.end
                   : 0;
      }
    }
    return 0;
  }

  void securities(std::vector<fix::Security>& out) const override {
    for (const wire::Instrument& instrument : connection_->instruments()) {
      out.push_back({.symbol = instrument.symbol().c_str(),
                     .name = instrument.display_name().c_str(),
                     .round_lot = instrument.round_lot()});
    }
  }

  // FirmEvents
  void figures(const wire::FirmFigures& figures) override {
    firms_.told(figures);
    if (bots_) {
      bots_->named(figures.name().c_str(), figures.firm_name().c_str());
    }
    if (!stream_) {
      return;
    }
    stream_->floor().meet(figures.account_id(), figures.name().c_str(), figures.firm_id().c_str());
    stream_->world().told(figures);
    if (const auto* const first = std::ranges::find(
            sim::kFirms, std::string_view{figures.name().c_str()}, &sim::FirmName::bot);
        first != sim::kFirms.end()) {
      firm_names_[figures.account_id()] = figures.firm_name().size() > 0
                                              ? std::string{figures.firm_name().c_str()}
                                              : std::string{first->name};
    }
  }
  void results(const wire::ResultChunk& chunk) override { firms_.told(chunk); }
  void traded(const wire::FloorSecond& second) override {
    if (stream_) {
      stream_->floor().traded(second);
      stream_->world().traded(second);
    }
  }

  // WorldEvents
  void headline(const wire::Headline& headline) override {
    if (bots_) {
      bots_->heard(headline);
    }
    if (stream_) {
      stream_->headline(headline);
    }
  }
  void said(const wire::Said& said) override { tell_world(said); }
  void company(const wire::Company& company) override {
    if (bots_) {
      bots_->told(company);
    }
    tell_world(company);
  }
  void record(const wire::RecordSet& record) override { tell_world(record); }
  void race(const wire::RaceRun& race) override { tell_world(race); }
  void quoting(const wire::Quoting& quoting) override { tell_world(quoting); }
  void closed(const wire::ClosedFirms& all) override { firms_.told(all); }
  void day(const wire::DayReport& day) override { tell_world(day); }
  void whole_pause(const wire::WholePause& pause) override { tell_world(pause); }
  void fortune(const wire::Fortune& fortune) override { tell_world(fortune); }
  void exchange_days(const wire::ExchangeDays& days) override { tell_world(days); }
  void margin_call(const wire::MarginCall& call) override {
    // Whoever has the account sees to it, and for one that nobody has, who runs the bots.
    if (call.gateway_id() == connection_->id() || (call.gateway_id() == 0 && bots_)) {
      desk_->call(call.account_id(), now_);
    }
  }
  template <class Said>
  void tell_world(const Said& said) {
    if (stream_) {
      stream_->world().told(said);
    }
  }

  // dds::Waker
  void wake() noexcept override { tcp_->wake(); }

  // fix::Asker
  std::uint64_t ask(wire::ServiceRequest request) override {
    return connection_->ask(std::move(request));
  }

  // Replies
  void on_reply(const wire::ServiceReply& reply, std::int64_t now) override {
    if (bots_ && bots_->on_reply(reply, now)) {
      return;
    }
    if (!fix_->on_reply(reply, now) && web_ && !web_->on_reply(reply, now)) {
      [[maybe_unused]] const bool ours = stream_->on_reply(reply);
    }
  }

  const Config* config_;
  HealthState* health_;
  MetricsRegistry* metrics_;
  std::unique_ptr<dds::Participant> participant_;
  std::unique_ptr<Connection> connection_;
  std::unique_ptr<TcpServer> tcp_;
  std::unique_ptr<fix::Server> fix_;
  /// What the listener's threads have handed over and the gateway's thread has yet to take.
  std::mutex inbox_mutex_;
  std::vector<std::function<void()>> inbox_;
  /// The books tell the FIX server and the WebSocket alike.
  struct BookFanout final : BookEvents {
    void updated(const Book& book, const wire::MarketDataUpdate& update) override {
      for (BookEvents* const listener : listeners) {
        listener->updated(book, update);
      }
    }
    void replaced(const Book& book) override {
      for (BookEvents* const listener : listeners) {
        listener->replaced(book);
      }
    }
    std::vector<BookEvents*> listeners;
  };
  BookFanout book_fanout_;
  /// The WebSocket's way out: the listener, once there is one.
  struct WsOut final : api::WsSender {
    void send(WsId connection, std::string text) override {
      (*http)->send(connection, std::move(text));
    }
    void close(WsId connection, std::string text) override {
      (*http)->close(connection, std::move(text));
    }
    void subscribe(WsId connection, std::string topic) override {
      (*http)->subscribe(connection, std::move(topic));
    }
    void unsubscribe(WsId connection, std::string topic) override {
      (*http)->unsubscribe(connection, std::move(topic));
    }
    void broadcast(std::string topic, std::string text) override {
      if (*http) {
        (*http)->broadcast(std::move(topic), std::move(text));
      }
    }
    [[nodiscard]] bool behind() const override { return *http && (*http)->behind(); }
    std::unique_ptr<HttpServer>* http = nullptr;
  };
  WsOut ws_out_;
  std::string stranger_;
  /// This gateway made its session secret itself, and has not complained of it.
  bool own_secret_ = false;
  /// GitHub is asked on a thread of the fetcher's own; its answer is handed to the gateway's.
  struct CoreFetch final : Fetch {
    explicit CoreFetch(Gateway& owner) : gateway(&owner) {}
    void fetch(FetchRequest request, FetchDone done) override {
      gateway->fetcher_->fetch(
          std::move(request), [gateway = gateway, done = std::move(done)](
                                  std::expected<FetchResult, std::string> answer) {
            gateway->hand_over([done, answer = std::move(answer)] { done(answer); });
          });
    }
    Gateway* gateway;
  };
  CoreFetch core_fetch_{*this};
  std::unique_ptr<Fetcher> fetcher_;
  std::unique_ptr<api::WebSocketApi> stream_;
  /// Cancels an account's orders before a reset; outlives `web_`, which uses it.
  std::unique_ptr<api::SessionSweep> sweep_;
  /// The simulator's bots, when this gateway runs them (`DSE_SIM`).
  std::unique_ptr<sim::Bots> bots_;
  /// What a share is worth now, by the books.
  struct BookMarks final : Marks {
    explicit BookMarks(const Gateway& owner) : gateway(&owner) {}
    [[nodiscard]] std::int64_t mark(SymbolKey symbol) const override {
      const Book* const book = gateway->connection_->books().find(symbol);
      return book == nullptr               ? 0
             : book->statistics.last() > 0 ? book->statistics.last()
                                           : book->statistics.previous_close();
    }
    const Gateway* gateway;
  };
  BookMarks marks_{*this};
  /// Closes positions of who owes too much (§ Gateway, "Borrowing").
  std::unique_ptr<MarginDesk> desk_;
  /// The simulated traders' accounts, by the simulator's names for them.
  std::map<std::uint64_t, std::string> firm_names_;
  /// What the data service last said of the simulated traders; outlives `web_`, which shows it.
  api::FirmBook firms_;
  std::unique_ptr<api::WebApi> web_;
  SourceAddress proxies_{{}};
  bool warned_untrusted_ = false;
  bool warned_no_visitor_ = false;
  std::unique_ptr<HttpServer> http_;
  /// What was last published of the reference data, and when it was last looked at.
  std::string markets_json_;
  std::string instruments_json_;
  std::string topology_json_;
  std::string firms_json_;
  std::int64_t firms_at_ = 0;
  std::string traders_json_;
  std::string news_json_;
  std::string companies_json_;
  std::string speed_json_;
  std::string history_json_;
  std::int64_t world_at_ = 0;
  /// This gateway's own place among the nodes, and how much it has done.
  std::unique_ptr<dds::NodeAnnouncer> announcer_;
  std::uint64_t messages_ = 0;
  std::int64_t published_at_ = 0;
  std::thread thread_;
  std::atomic<bool> stopping_{false};
  std::int64_t now_ = 0;
};

}  // namespace

std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_gateway(
    const ServiceContext& context) {
  auto gateway = std::make_unique<Gateway>(context);
  if (auto started = gateway->start(); !started) {
    return std::unexpected(ServiceFailure(std::move(started.error())));
  }
  return gateway;
}

}  // namespace dse::gateway

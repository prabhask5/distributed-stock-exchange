#include "dse/gateway/http.hpp"

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
#include <uwebsockets/App.h>

#include <cerrno>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <fstream>
#include <future>
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace dse::gateway {
namespace {

/// A file of the terminal, as it is served.
struct File {
  std::string body;
  /// Precompressed variants, empty when there is none.
  std::string brotli;
  std::string gzip;
  std::string_view content_type;
  /// Its name carries a hash of its content: it never changes under that name.
  bool immutable = false;
};

[[nodiscard]] std::string_view content_type_of(const std::filesystem::path& path) {
  static const std::unordered_map<std::string_view, std::string_view> kTypes{
      {".html", "text/html; charset=utf-8"},
      {".js", "text/javascript; charset=utf-8"},
      {".mjs", "text/javascript; charset=utf-8"},
      {".css", "text/css; charset=utf-8"},
      {".json", "application/json"},
      {".map", "application/json"},
      {".svg", "image/svg+xml"},
      {".png", "image/png"},
      {".ico", "image/x-icon"},
      {".webp", "image/webp"},
      {".woff2", "font/woff2"},
      {".txt", "text/plain; charset=utf-8"},
      {".webmanifest", "application/manifest+json"},
      {".wasm", "application/wasm"},
  };
  const std::string extension = path.extension().string();
  const auto found = kTypes.find(extension);
  return found == kTypes.end() ? std::string_view{"application/octet-stream"} : found->second;
}

[[nodiscard]] std::optional<std::string> read_file(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return std::nullopt;
  }
  return std::string(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
}

using Files = std::unordered_map<std::string, File>;

/// Every file under `directory`, by the path it is asked for. A `.br` or `.gz`
/// beside a file is that file compressed, not a file of its own.
[[nodiscard]] Files load(const std::filesystem::path& directory) {
  Files files;
  std::error_code error;
  if (directory.empty() || !std::filesystem::is_directory(directory, error)) {
    return files;
  }
  for (const auto& entry : std::filesystem::recursive_directory_iterator(directory, error)) {
    if (!entry.is_regular_file(error)) {
      continue;
    }
    const std::filesystem::path& path = entry.path();
    const std::string extension = path.extension().string();
    if ((extension == ".br" || extension == ".gz") &&
        std::filesystem::is_regular_file(std::filesystem::path(path).replace_extension(), error)) {
      continue;
    }
    auto body = read_file(path);
    if (!body) {
      continue;
    }
    const std::string name =
        "/" + std::filesystem::relative(path, directory, error).generic_string();
    File file{.body = std::move(*body),
              .brotli = read_file(path.string() + ".br").value_or(std::string{}),
              .gzip = read_file(path.string() + ".gz").value_or(std::string{}),
              .content_type = content_type_of(path),
              // The build puts what it names by content under /assets/ (§ Web API).
              .immutable = name.starts_with("/assets/")};
    files.emplace(name, std::move(file));
  }
  return files;
}

/// What a WebSocket connection carries with it.
struct PerSocket {
  WsId id = 0;
  /// Told of at `open`, then empty.
  WsOpened opened;
  /// A message was not sent to it because too much was waiting.
  bool behind = false;
  /// What it is subscribed to.
  std::vector<std::string> topics;
};
using Socket = uWS::WebSocket<false, true, PerSocket>;

using Response = uWS::HttpResponse<false>;
using Request = uWS::HttpRequest;

/// What every response says (§ Security).
void common_headers(Response* response) {
  response->writeHeader("X-Content-Type-Options", "nosniff")
      ->writeHeader("Referrer-Policy", "no-referrer")
      ->writeHeader("Strict-Transport-Security", kStrictTransportSecurity);
}

void plain(Response* response, std::string_view status, std::string_view body) {
  response->writeStatus(status);
  common_headers(response);
  response->writeHeader("Content-Type", "text/plain; charset=utf-8")
      ->writeHeader("Cache-Control", "no-store")
      ->end(body);
}

/// An answer of the API that is an error: `{"v":1,"type":"error","error":"…"}`.
void api_error(Response* response, std::string_view status, std::string_view text) {
  response->writeStatus(status);
  common_headers(response);
  response->writeHeader("Content-Type", "application/json")
      ->writeHeader("Cache-Control", "no-store")
      ->end(std::string{R"({"v":1,"type":"error","error":")"} + std::string{text} + "\"}");
}

void serve(Response* response, Request* request, const File& file, bool head,
           std::string_view policy) {
  const std::string_view accepted = request->getHeader("accept-encoding");
  std::string_view body = file.body;
  std::string_view encoding;
  if (!file.brotli.empty() && accepted.find("br") != std::string_view::npos) {
    body = file.brotli;
    encoding = "br";
  } else if (!file.gzip.empty() && accepted.find("gzip") != std::string_view::npos) {
    body = file.gzip;
    encoding = "gzip";
  }
  response->writeStatus("200 OK");
  common_headers(response);
  response->writeHeader("Content-Type", file.content_type)
      ->writeHeader("Cache-Control",
                    file.immutable ? "public, max-age=31536000, immutable" : "no-cache")
      ->writeHeader("Content-Security-Policy", policy);
  if (!file.brotli.empty() || !file.gzip.empty()) {
    response->writeHeader("Vary", "Accept-Encoding");
  }
  if (!encoding.empty()) {
    response->writeHeader("Content-Encoding", encoding);
  }
  if (head) {
    response->endWithoutBody(body.size());
  } else {
    response->end(body);
  }
}

}  // namespace

std::string content_security_policy(bool turnstile) {
  std::string policy{kContentSecurityPolicy};
  if (turnstile) {
    constexpr std::string_view kScripts = "script-src 'self'";
    const auto scripts = policy.find(kScripts);
    policy.insert(scripts + kScripts.size(), " " + std::string{kTurnstileOrigin});
    policy += "; frame-src " + std::string{kTurnstileOrigin};
  }
  return policy;
}

struct HttpServer::State {
  /// One event loop: its thread, and what stops it from another.
  struct Worker {
    std::thread thread;
    uWS::Loop* loop = nullptr;
    uWS::App* app = nullptr;
    /// Which of the loops it is: the top byte of its connections' ids.
    std::uint64_t index = 0;
    std::uint64_t last_socket = 0;
    /// Its WebSocket connections. On its own thread only.
    std::unordered_map<WsId, Socket*> sockets;
    /// Who is subscribed to what. The lists are ours and not uWebSockets' topics: a message
    /// that a connection has no room for is then known to have missed that connection.
    std::unordered_map<std::string, std::vector<Socket*>> topics;
    /// Broadcasts handed to the loop that it has not finished.
    std::atomic<std::size_t> waiting{0};

    /// Sends `text` to `socket`, or notes that it could not be.
    static void deliver(Socket& socket, std::string_view text) {
      if (socket.send(text, uWS::OpCode::TEXT) == Socket::DROPPED) {
        socket.getUserData()->behind = true;
      }
    }
    /// Held to use `loop` from another thread, and to end it: an answer that comes after
    /// the loop is gone finds it null.
    std::mutex alive;
    /// What keeps a loop that does not listen from ending.
    us_timer_t* awake = nullptr;
  };

  void routes(uWS::App& app) const {
    app.get("/api/v1/status", [this](Response* response, Request* /*request*/) {
      const HttpResponse answer = health->response();
      plain(response, answer.status == 200 ? "200 OK" : "503 Service Unavailable", answer.body);
    });
    if (options.ws.opened) {
      websocket(app);
    }
    app.any("/api/*", [this](Response* response, Request* request) {
      const auto document = documents.find(request->getUrl());
      if (document == documents.end() || request->getMethod() != "get") {
        if (options.api) {
          hand_on(response, request);
        } else {
          api_error(response, "404 Not Found", "not found");
        }
        return;
      }
      // The body is kept by the response until it is sent, whatever is published meanwhile.
      const std::shared_ptr<const std::string> body = document->second.load();
      if (!body) {
        api_error(response, "503 Service Unavailable", "starting");
        return;
      }
      response->writeStatus("200 OK");
      common_headers(response);
      response->writeHeader("Content-Type", "application/json")
          ->writeHeader("Cache-Control", "no-store")
          ->end(*body);
    });
    app.any("/*", [this](Response* response, Request* request) {
      const std::string_view method = request->getMethod();
      if (method != "get" && method != "head") {
        response->writeStatus("405 Method Not Allowed");
        common_headers(response);
        response->writeHeader("Allow", "GET, HEAD")->end();
        return;
      }
      const std::string path{request->getUrl()};
      auto found = files.find(path == "/" ? "/index.html" : path);
      if (found == files.end()) {
        // The terminal routes in the browser: any other path is its page.
        found = files.find("/index.html");
      }
      if (found == files.end()) {
        plain(response, "404 Not Found", "not found\n");
        return;
      }
      serve(response, request, found->second, method == "head", policy);
    });
  }

  /// `/api/v1/ws` (§ Web API).
  void websocket(uWS::App& app) const {
    uWS::App::WebSocketBehavior<PerSocket> behavior;
    behavior.maxPayloadLength = kMaxWsMessageBytes;
    behavior.idleTimeout = static_cast<unsigned short>(options.ws_idle_seconds);
    behavior.maxBackpressure = kMaxWsBacklogBytes;
    behavior.closeOnBackpressureLimit = false;
    // A client says it is there with its own messages (`ping`); the server does not ask.
    behavior.sendPingsAutomatically = false;
    behavior.upgrade = [this](Response* response, Request* request, us_socket_context_t* context) {
      PerSocket data;
      data.opened.origin = request->getHeader("origin");
      data.opened.host = request->getHeader("host");
      data.opened.cookie = request->getHeader("cookie");
      data.opened.authorization = request->getHeader("authorization");
      data.opened.forwarded_for = request->getHeader(options.address_header);
      data.opened.address = response->getRemoteAddressAsText();
      response->upgrade<PerSocket>(std::move(data), request->getHeader("sec-websocket-key"),
                                   request->getHeader("sec-websocket-protocol"),
                                   request->getHeader("sec-websocket-extensions"), context);
    };
    behavior.open = [this](Socket* socket) {
      Worker& worker = *t_worker;
      PerSocket& data = *socket->getUserData();
      constexpr unsigned kIndexShift = 56;
      data.id = (worker.index << kIndexShift) | ++worker.last_socket;
      worker.sockets.emplace(data.id, socket);
      data.opened.id = data.id;
      options.ws.opened(std::exchange(data.opened, {}));
    };
    behavior.message = [this](Socket* socket, std::string_view text, uWS::OpCode code) {
      if (code == uWS::OpCode::TEXT && options.ws.message) {
        options.ws.message(socket->getUserData()->id, std::string{text});
      }
    };
    behavior.drain = [this](Socket* socket) {
      PerSocket& data = *socket->getUserData();
      if (data.behind && socket->getBufferedAmount() == 0) {
        data.behind = false;
        if (options.ws.caught_up) {
          options.ws.caught_up(data.id);
        }
      }
    };
    behavior.close = [this](Socket* socket, int /*code*/, std::string_view /*reason*/) {
      const WsId id = socket->getUserData()->id;
      Worker& worker = *t_worker;
      worker.sockets.erase(id);
      for (const std::string& topic : socket->getUserData()->topics) {
        std::erase(worker.topics[topic], socket);
      }
      if (options.ws.closed) {
        options.ws.closed(id);
      }
    };
    app.ws<PerSocket>("/api/v1/ws", std::move(behavior));
  }

  /// Runs `task` on the loop of worker `index`, if that loop is still there.
  template <class Task>
  void on_loop(std::size_t index, Task task) const {
    if (index >= workers.size()) {
      return;
    }
    const std::shared_ptr<Worker>& worker = workers[index];
    const std::scoped_lock lock(worker->alive);
    if (worker->loop != nullptr) {
      worker->loop->defer([raw = worker.get(), task = std::move(task)]() mutable { task(*raw); });
    }
  }

  /// Runs `task` with the connection on its loop, if the connection is still there.
  template <class Task>
  void on_socket(WsId id, Task task) const {
    constexpr unsigned kIndexShift = 56;
    on_loop(static_cast<std::size_t>(id >> kIndexShift),
            [id, task = std::move(task)](Worker& worker) mutable {
              if (const auto found = worker.sockets.find(id); found != worker.sockets.end()) {
                task(worker, *found->second);
              }
            });
  }

  /// The worker whose loop the thread runs: a thread of the listener knows its own.
  static inline thread_local std::shared_ptr<Worker> t_worker;

  /// A request that waits for its answer. Touched on its loop's thread only.
  struct Pending {
    Response* response = nullptr;
    /// The client went, or the answer was sent.
    bool over = false;
  };

  /// Gives the request to the API's handler with the means to answer it from anywhere.
  void hand_on(Response* response, Request* request) const {
    ApiRequest asked;
    asked.method = request->getMethod();
    std::ranges::transform(asked.method, asked.method.begin(),
                           [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    asked.path = request->getUrl();
    asked.query = request->getQuery();
    asked.content_type = request->getHeader("content-type");
    asked.origin = request->getHeader("origin");
    asked.host = request->getHeader("host");
    asked.cookie = request->getHeader("cookie");
    asked.authorization = request->getHeader("authorization");
    asked.forwarded_for = request->getHeader(options.address_header);
    asked.address = response->getRemoteAddressAsText();
    if (const std::string_view length = request->getHeader("content-length"); !length.empty()) {
      std::size_t said = 0;
      const auto parsed = std::from_chars(length.data(), length.data() + length.size(), said);
      if (parsed.ec != std::errc{} || said > kMaxBodyBytes) {
        api_error(response, "413 Content Too Large", "too large");
        return;
      }
    }

    auto pending = std::make_shared<Pending>();
    pending->response = response;
    response->onAborted([pending] { pending->over = true; });
    // The loop this request is on, kept alive by the answer that may come when the server
    // is no more.
    const std::shared_ptr<Worker> worker = t_worker;
    ApiRespond respond = [pending, worker](ApiResponse answer) {
      const std::scoped_lock lock(worker->alive);
      if (worker->loop == nullptr) {
        return;
      }
      worker->loop->defer([pending, answer = std::move(answer)] {
        if (pending->over) {
          return;
        }
        pending->over = true;
        pending->response->cork([&] {
          pending->response->writeStatus(answer.status);
          common_headers(pending->response);
          pending->response->writeHeader("Content-Type", "application/json")
              ->writeHeader("Cache-Control", "no-store");
          for (const auto& [name, value] : answer.headers) {
            pending->response->writeHeader(name, value);
          }
          pending->response->end(answer.body);
        });
      });
    };
    // The body, as it comes; the handler is called when it is whole.
    auto body = std::make_shared<std::string>();
    response->onData([this, pending, body, asked = std::move(asked), respond = std::move(respond)](
                         std::string_view chunk, bool last) mutable {
      if (pending->over) {
        return;
      }
      if (body->size() + chunk.size() > kMaxBodyBytes) {
        pending->over = true;
        api_error(pending->response, "413 Content Too Large", "too large");
        return;
      }
      body->append(chunk);
      if (last) {
        asked.body = std::move(*body);
        options.api(std::move(asked), std::move(respond));
      }
    });
  }

  /// An event loop that serves the connections it is given, until it is stopped.
  void serve_on(const std::shared_ptr<Worker>& own, std::promise<void>& started) const {
    Worker& worker = *own;
    t_worker = own;
    {
      uWS::App app;
      routes(app);
      // A loop with nothing to watch ends: this keeps it until the server stops.
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): uSockets' own cast
      worker.awake = us_create_timer(reinterpret_cast<us_loop_t*>(uWS::Loop::get()), 0, 0);
      constexpr int kEvery = 60'000;
      us_timer_set(worker.awake, [](us_timer_t* /*timer*/) {}, kEvery, kEvery);
      worker.app = &app;
      worker.loop = uWS::Loop::get();
      started.set_value();
      app.run();
      worker.app = nullptr;
    }
    {
      const std::scoped_lock lock(worker.alive);
      worker.loop = nullptr;
    }
    t_worker.reset();
    // The app is gone before its loop is: it lets go of the loop as it goes.
    uWS::Loop::get()->free();
  }

  /// Takes the connections and gives each to one of the loops, in turn.
  void accept() {
    std::size_t next = 0;
    for (;;) {
      sockaddr_storage peer{};
      socklen_t length = sizeof peer;
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
      const int fd = ::accept4(listen_fd, reinterpret_cast<sockaddr*>(&peer), &length,
                               SOCK_CLOEXEC | SOCK_NONBLOCK);
      if (fd < 0) {
        if (errno == EINTR || errno == ECONNABORTED || errno == EMFILE || errno == ENFILE) {
          continue;
        }
        return;  // the listener was shut: the server is stopping
      }
      const int enable = 1;
      ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &enable, sizeof enable);
      // The address as its bytes, which is how uWebSockets keeps it.
      std::string address;
      // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own casts
      if (peer.ss_family == AF_INET) {
        const auto* v4 = reinterpret_cast<const sockaddr_in*>(&peer);
        address.assign(reinterpret_cast<const char*>(&v4->sin_addr), sizeof v4->sin_addr);
      } else if (peer.ss_family == AF_INET6) {
        const auto* v6 = reinterpret_cast<const sockaddr_in6*>(&peer);
        address.assign(reinterpret_cast<const char*>(&v6->sin6_addr), sizeof v6->sin6_addr);
      }
      // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
      Worker* const worker = workers[next].get();
      next = (next + 1) % workers.size();
      worker->loop->defer([worker, fd, address = std::move(address)] {
        if (worker->app != nullptr) {
          worker->app->adoptSocket(fd, address);
        } else {
          ::close(fd);
        }
      });
    }
  }

  /// Ends a worker's loop, from the loop's own thread, and waits for its thread.
  static void stop(Worker& worker) {
    Worker* const raw = &worker;
    raw->loop->defer([raw] {
      us_timer_close(raw->awake);
      raw->awake = nullptr;
      raw->app->close();
    });
    worker.thread.join();
  }

  HttpOptions options;
  /// By path; the set of paths is fixed at the start, what each holds is not.
  std::unordered_map<std::string_view, std::atomic<std::shared_ptr<const std::string>>> documents;
  /// `Content-Security-Policy` of the terminal's pages.
  std::string policy;
  const HealthState* health = nullptr;
  Files files;
  std::uint16_t port = 0;
  /// The loops that serve, and the thread that takes connections for them.
  std::vector<std::shared_ptr<Worker>> workers;
  int listen_fd = -1;
  std::thread acceptor;
};

HttpServer::HttpServer(std::unique_ptr<State> state) : state_(std::move(state)) {}

HttpServer::~HttpServer() {
  // No new connection first; then those there are.
  if (state_->acceptor.joinable()) {
    ::shutdown(state_->listen_fd, SHUT_RDWR);
    state_->acceptor.join();
  }
  if (state_->listen_fd >= 0) {
    ::close(state_->listen_fd);
  }
  for (const auto& worker : state_->workers) {
    State::stop(*worker);
  }
}

std::expected<std::unique_ptr<HttpServer>, std::string> HttpServer::start(
    const HttpOptions& options, const HealthState& health) {
  auto state = std::make_unique<State>();
  state->options = options;
  state->health = &health;

  // The listener is this file's own: uSockets does not let several loops listen on one port,
  // and the hook uWebSockets 20.80 hands connections between loops with is not the one
  // uSockets 0.8.8 has (ARCHITECTURE.md, outside programs).
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = AI_PASSIVE | AI_NUMERICSERV;
  addrinfo* resolved = nullptr;
  const std::string service = std::to_string(options.address.port);
  if (const int code =
          ::getaddrinfo(options.address.host.c_str(), service.c_str(), &hints, &resolved);
      code != 0) {
    return std::unexpected("cannot resolve " + to_string(options.address) + ": " +
                           ::gai_strerror(code));
  }
  const std::unique_ptr<addrinfo, void (*)(addrinfo*)> owned{resolved, ::freeaddrinfo};
  const int fd =
      ::socket(resolved->ai_family, resolved->ai_socktype | SOCK_CLOEXEC, resolved->ai_protocol);
  const int enable = 1;
  constexpr int kBacklog = 1024;
  sockaddr_storage bound{};
  socklen_t length = sizeof bound;
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own casts
  if (fd < 0 || ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enable, sizeof enable) != 0 ||
      ::bind(fd, resolved->ai_addr, resolved->ai_addrlen) != 0 || ::listen(fd, kBacklog) != 0 ||
      ::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &length) != 0) {
    const std::string why = error_text(errno);
    if (fd >= 0) {
      ::close(fd);
    }
    return std::unexpected("cannot listen on " + to_string(options.address) + ": " + why);
  }
  state->listen_fd = fd;
  state->port =
      ntohs(bound.ss_family == AF_INET6 ? reinterpret_cast<const sockaddr_in6*>(&bound)->sin6_port
                                        : reinterpret_cast<const sockaddr_in*>(&bound)->sin_port);
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)

  state->files = load(options.web_dir);
  state->policy = content_security_policy(state->options.turnstile);
  for (const std::string& path : state->options.documents) {
    state->documents.try_emplace(path);
  }
  State* const raw = state.get();
  for (unsigned i = 0; i < std::max(1U, options.threads); ++i) {
    auto worker = std::make_shared<State::Worker>();
    worker->index = i;
    State::Worker* const made = worker.get();
    std::promise<void> started;
    made->thread = std::thread([raw, worker, &started] { raw->serve_on(worker, started); });
    started.get_future().get();
    state->workers.push_back(std::move(worker));
  }
  state->acceptor = std::thread([raw] { raw->accept(); });
  return std::unique_ptr<HttpServer>(new HttpServer(std::move(state)));
}

void HttpServer::send(WsId connection, std::string text) {
  state_->on_socket(connection,
                    [text = std::move(text)](State::Worker& /*worker*/, Socket& socket) {
                      State::Worker::deliver(socket, text);
                    });
}

void HttpServer::close(WsId connection, std::string text) {
  state_->on_socket(connection,
                    [text = std::move(text)](State::Worker& /*worker*/, Socket& socket) {
                      if (!text.empty()) {
                        socket.send(text, uWS::OpCode::TEXT);
                      }
                      constexpr int kNormal = 1000;
                      socket.end(kNormal);
                    });
}

void HttpServer::subscribe(WsId connection, std::string topic) {
  state_->on_socket(connection, [topic = std::move(topic)](State::Worker& worker, Socket& socket) {
    std::vector<std::string>& mine = socket.getUserData()->topics;
    if (std::ranges::find(mine, topic) == mine.end()) {
      mine.push_back(topic);
      worker.topics[topic].push_back(&socket);
    }
  });
}

void HttpServer::unsubscribe(WsId connection, std::string topic) {
  state_->on_socket(connection, [topic = std::move(topic)](State::Worker& worker, Socket& socket) {
    if (std::erase(socket.getUserData()->topics, topic) != 0) {
      std::erase(worker.topics[topic], &socket);
    }
  });
}

void HttpServer::broadcast(std::string topic, std::string text) {
  // One copy of the text for all the loops.
  const auto shared = std::make_shared<const std::pair<std::string, std::string>>(std::move(topic),
                                                                                  std::move(text));
  for (std::size_t index = 0; index < state_->workers.size(); ++index) {
    state_->workers[index]->waiting.fetch_add(1, std::memory_order_relaxed);
    state_->on_loop(index, [shared](State::Worker& worker) {
      if (const auto subscribed = worker.topics.find(shared->first);
          subscribed != worker.topics.end()) {
        for (Socket* const socket : subscribed->second) {
          State::Worker::deliver(*socket, shared->second);
        }
      }
      worker.waiting.fetch_sub(1, std::memory_order_relaxed);
    });
  }
}

bool HttpServer::behind() const {
  constexpr std::size_t kMany = 2;
  return std::ranges::any_of(state_->workers, [](const auto& worker) {
    return worker->waiting.load(std::memory_order_relaxed) >= kMany;
  });
}

void HttpServer::publish(std::string_view path, std::string body) {
  if (const auto document = state_->documents.find(path); document != state_->documents.end()) {
    document->second.store(std::make_shared<const std::string>(std::move(body)));
  }
}

std::uint16_t HttpServer::port() const noexcept { return state_->port; }
std::size_t HttpServer::files() const noexcept { return state_->files.size(); }

}  // namespace dse::gateway

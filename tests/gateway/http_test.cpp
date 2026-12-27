#include "dse/gateway/http.hpp"

#include "ws_client.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// The gateway's public HTTP listener (§ Web API, § Security), against real sockets on loopback.

namespace dse::gateway {
namespace {

using ::testing::HasSubstr;
using ::testing::Not;
using ::testing::StartsWith;

/// A directory of the test's with the files of a built terminal in it.
class WebDirectory {
 public:
  WebDirectory()
      : path_(std::filesystem::temp_directory_path() /
              ("dse-web-" + std::to_string(::getpid()) + "-" + std::to_string(++made_))) {
    std::filesystem::create_directories(path_ / "assets");
    write("index.html", "<!doctype html><title>exchange</title>");
    write("favicon.svg", "<svg/>");
    write("assets/app-4f9a1c.js", "console.log('plain')");
    write("assets/app-4f9a1c.js.br", "BROTLI-BYTES");
    write("assets/app-4f9a1c.js.gz", "GZIP-BYTES");
    write("assets/style-77aa01.css", "body{}");
    // A file whose own name ends as a variant's does: it is served as itself.
    write("notes.gz", "not a variant");
  }
  WebDirectory(const WebDirectory&) = delete;
  WebDirectory& operator=(const WebDirectory&) = delete;
  WebDirectory(WebDirectory&&) = delete;
  WebDirectory& operator=(WebDirectory&&) = delete;
  ~WebDirectory() { std::filesystem::remove_all(path_); }

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  void write(const std::string& name, std::string_view text) const {
    std::ofstream(path_ / name, std::ios::binary) << text;
  }

  static inline int made_ = 0;
  std::filesystem::path path_;
};

/// Sends `request` on a new connection and returns everything the server answers until it
/// closes the connection, or for two seconds.
std::string converse(std::uint16_t port, const std::string& request) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(port);
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  std::string answer;
  if (fd < 0) {
    return answer;
  }
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
  if (::connect(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0) {
    const timeval patience{.tv_sec = 2, .tv_usec = 0};
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    ::send(fd, request.data(), request.size(), MSG_NOSIGNAL);
    std::string chunk(65'536, '\0');
    for (;;) {
      const ssize_t got = ::recv(fd, chunk.data(), chunk.size(), 0);
      if (got <= 0) {
        break;
      }
      answer.append(chunk.data(), static_cast<std::size_t>(got));
    }
  }
  ::close(fd);
  return answer;
}

std::string get(std::uint16_t port, std::string_view path, std::string_view headers = "",
                std::string_view method = "GET", std::string_view body = "") {
  return converse(port, std::string{method} + " " + std::string{path} +
                            " HTTP/1.1\r\nHost: test\r\nConnection: close\r\n" +
                            std::string{headers} + "\r\n" + std::string{body});
}

std::string_view body_of(std::string_view response) {
  const auto end = response.find("\r\n\r\n");
  return end == std::string_view::npos ? std::string_view{} : response.substr(end + 4);
}

struct Serving {
  explicit Serving(unsigned threads = 2) {
    auto started = HttpServer::start(
        {.address = {.host = "127.0.0.1", .port = 0}, .threads = threads, .web_dir = web.path()},
        health);
    EXPECT_TRUE(started.has_value()) << (started ? "" : started.error());
    server = started ? std::move(*started) : nullptr;
  }

  WebDirectory web;
  HealthState health;
  std::unique_ptr<HttpServer> server;
};

TEST(Http, TheStatusIsTheGatewaysHealthForAnyoneToAsk) {
  Serving serving;
  ASSERT_NE(serving.server, nullptr);
  serving.health.set_starting("reference data");
  std::string answer = get(serving.server->port(), "/api/v1/status");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 503 "));
  EXPECT_EQ(body_of(answer), "starting: reference data\n");
  serving.health.set_ready();
  answer = get(serving.server->port(), "/api/v1/status");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 "));
  EXPECT_EQ(body_of(answer), "ok\n");
  EXPECT_THAT(answer, HasSubstr("Cache-Control: no-store\r\n"));
}

TEST(Http, TheTerminalsFilesAreServedWithTheirTypesAndHowLongTheyMayBeKept) {
  Serving serving;
  ASSERT_NE(serving.server, nullptr);
  EXPECT_EQ(serving.server->files(), 5U) << "the two variants are not files of their own";
  const std::uint16_t port = serving.server->port();

  std::string answer = get(port, "/");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 "));
  EXPECT_THAT(answer, HasSubstr("Content-Type: text/html; charset=utf-8\r\n"));
  EXPECT_THAT(answer, HasSubstr("Cache-Control: no-cache\r\n"));
  EXPECT_EQ(body_of(answer), "<!doctype html><title>exchange</title>");

  // What the build named by its content never changes under that name.
  answer = get(port, "/assets/style-77aa01.css");
  EXPECT_THAT(answer, HasSubstr("Content-Type: text/css; charset=utf-8\r\n"));
  EXPECT_THAT(answer, HasSubstr("Cache-Control: public, max-age=31536000, immutable\r\n"));
  EXPECT_THAT(answer, Not(HasSubstr("Content-Encoding")));
  EXPECT_EQ(body_of(answer), "body{}");

  answer = get(port, "/favicon.svg?v=2");
  EXPECT_THAT(answer, HasSubstr("Content-Type: image/svg+xml\r\n"));
  EXPECT_THAT(answer, HasSubstr("Cache-Control: no-cache\r\n"));
  EXPECT_EQ(body_of(get(port, "/notes.gz")), "not a variant");

  // A HEAD is the same without the body.
  answer = get(port, "/assets/style-77aa01.css", "", "HEAD");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 "));
  EXPECT_THAT(answer, HasSubstr("Content-Length: 6\r\n"));
  EXPECT_EQ(body_of(answer), "");
}

TEST(Http, AFileIsSentCompressedTheWayTheClientTakesIt) {
  Serving serving;
  ASSERT_NE(serving.server, nullptr);
  const std::uint16_t port = serving.server->port();
  std::string answer = get(port, "/assets/app-4f9a1c.js", "Accept-Encoding: gzip, deflate, br\r\n");
  EXPECT_THAT(answer, HasSubstr("Content-Encoding: br\r\n"));
  EXPECT_THAT(answer, HasSubstr("Vary: Accept-Encoding\r\n"));
  EXPECT_THAT(answer, HasSubstr("Content-Type: text/javascript; charset=utf-8\r\n"));
  EXPECT_EQ(body_of(answer), "BROTLI-BYTES");
  answer = get(port, "/assets/app-4f9a1c.js", "Accept-Encoding: gzip\r\n");
  EXPECT_THAT(answer, HasSubstr("Content-Encoding: gzip\r\n"));
  EXPECT_EQ(body_of(answer), "GZIP-BYTES");
  answer = get(port, "/assets/app-4f9a1c.js");
  EXPECT_THAT(answer, Not(HasSubstr("Content-Encoding")));
  EXPECT_THAT(answer, HasSubstr("Vary: Accept-Encoding\r\n"));
  EXPECT_EQ(body_of(answer), "console.log('plain')");
  // The variants are not to be had by their own names: such a path is a page of the terminal.
  EXPECT_EQ(body_of(get(port, "/assets/app-4f9a1c.js.br")),
            "<!doctype html><title>exchange</title>");
}

TEST(Http, APathThatIsNoFileIsTheTerminalsPageAndOneOfTheApiIsNotFound) {
  Serving serving;
  ASSERT_NE(serving.server, nullptr);
  const std::uint16_t port = serving.server->port();
  for (const char* path : {"/trade/QUILO", "/markets", "/../../etc/passwd", "/%2e%2e/secret"}) {
    const std::string answer = get(port, path);
    EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 ")) << path;
    EXPECT_EQ(body_of(answer), "<!doctype html><title>exchange</title>") << path;
  }
  std::string answer = get(port, "/api/v1/nothing");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 404 "));
  EXPECT_THAT(answer, HasSubstr("Content-Type: application/json\r\n"));
  EXPECT_EQ(body_of(answer), R"({"v":1,"type":"error","error":"not found"})");
  answer = get(port, "/api/v1/status", "", "POST");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 404 "));
  // Only reading is offered of the files.
  answer = get(port, "/index.html", "Content-Length: 0\r\n", "POST");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 405 "));
  EXPECT_THAT(answer, HasSubstr("Allow: GET, HEAD\r\n"));
}

// § Security, hardening.
TEST(Http, EveryAnswerCarriesTheSecurityHeadersAndAPageItsContentPolicy) {
  Serving serving;
  ASSERT_NE(serving.server, nullptr);
  const std::uint16_t port = serving.server->port();
  for (const char* path : {"/", "/assets/style-77aa01.css", "/api/v1/status", "/api/v1/nothing"}) {
    const std::string answer = get(port, path);
    EXPECT_THAT(answer, HasSubstr("X-Content-Type-Options: nosniff\r\n")) << path;
    EXPECT_THAT(answer, HasSubstr("Referrer-Policy: no-referrer\r\n")) << path;
    EXPECT_THAT(answer,
                HasSubstr("Strict-Transport-Security: max-age=31536000; includeSubDomains\r\n"))
        << path;
  }
  const std::string page = get(port, "/");
  EXPECT_THAT(page, HasSubstr("Content-Security-Policy: default-src 'self'; script-src 'self';"));
  EXPECT_THAT(page, HasSubstr("connect-src 'self';"));
  EXPECT_THAT(page, HasSubstr("frame-ancestors 'none'"));
  EXPECT_THAT(page, Not(HasSubstr("unsafe-inline")));
}

TEST(Http, ADocumentTheGatewayPublishesIsWhatItsPathIsAnsweredWith) {
  HealthState health;
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = 2,
                                    .web_dir = {},
                                    .documents = {"/api/v1/markets"}},
                                   health);
  ASSERT_TRUE(started.has_value()) << started.error();
  HttpServer& server = **started;
  // Nothing yet: the gateway has not heard of its markets.
  std::string answer = get(server.port(), "/api/v1/markets");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 503 "));
  EXPECT_EQ(body_of(answer), R"({"v":1,"type":"error","error":"starting"})");

  server.publish("/api/v1/markets", R"({"v":1,"markets":[]})");
  answer = get(server.port(), "/api/v1/markets?x=1");
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 "));
  EXPECT_THAT(answer, HasSubstr("Content-Type: application/json\r\n"));
  EXPECT_THAT(answer, HasSubstr("Cache-Control: no-store\r\n"));
  EXPECT_THAT(answer, HasSubstr("X-Content-Type-Options: nosniff\r\n"));
  EXPECT_EQ(body_of(answer), R"({"v":1,"markets":[]})");
  server.publish("/api/v1/markets", R"({"v":1,"markets":[{"name":"main"}]})");
  EXPECT_EQ(body_of(get(server.port(), "/api/v1/markets")),
            R"({"v":1,"markets":[{"name":"main"}]})");

  // It is read, not written; and a path that was not named at the start is not one.
  EXPECT_THAT(get(server.port(), "/api/v1/markets", "Content-Length: 0\r\n", "POST"),
              StartsWith("HTTP/1.1 404 "));
  server.publish("/api/v1/other", "{}");
  EXPECT_THAT(get(server.port(), "/api/v1/other"), StartsWith("HTTP/1.1 404 "));
}

/// An API whose answers come later, from a thread of its own, as the gateway's core's do.
class LaterApi {
 public:
  LaterApi() : thread_([this] { run(); }) {}
  LaterApi(const LaterApi&) = delete;
  LaterApi& operator=(const LaterApi&) = delete;
  LaterApi(LaterApi&&) = delete;
  LaterApi& operator=(LaterApi&&) = delete;
  ~LaterApi() {
    {
      const std::scoped_lock lock(mutex_);
      stopping_ = true;
    }
    wake_.notify_all();
    thread_.join();
  }

  [[nodiscard]] ApiHandler handler() {
    return [this](ApiRequest request, ApiRespond respond) {
      {
        const std::scoped_lock lock(mutex_);
        waiting_.emplace_back(std::move(request), std::move(respond));
      }
      wake_.notify_all();
    };
  }
  [[nodiscard]] std::vector<ApiRequest> seen() {
    const std::scoped_lock lock(mutex_);
    return seen_;
  }
  /// Answers are held back until this is called: for a client that goes meanwhile.
  void hold(bool held) {
    {
      const std::scoped_lock lock(mutex_);
      held_ = held;
    }
    wake_.notify_all();
  }
  /// An answer that was never given, to give when its server is gone.
  [[nodiscard]] ApiRespond keep_one() {
    std::unique_lock lock(mutex_);
    wake_.wait(lock, [this] { return !waiting_.empty(); });
    ApiRespond kept = std::move(waiting_.front().second);
    waiting_.erase(waiting_.begin());
    return kept;
  }

 private:
  void run() {
    std::unique_lock lock(mutex_);
    for (;;) {
      wake_.wait(lock, [this] { return stopping_ || (!held_ && !waiting_.empty()); });
      if (stopping_) {
        return;
      }
      auto [request, respond] = std::move(waiting_.front());
      waiting_.erase(waiting_.begin());
      seen_.push_back(request);
      lock.unlock();
      ApiResponse answer;
      if (request.path == "/api/v1/echo") {
        answer.body = R"({"method":")" + request.method + R"(","body":)" +
                      (request.body.empty() ? "null" : request.body) + "}";
        answer.headers.emplace_back("Set-Cookie", "seen=1; HttpOnly");
      } else {
        answer.status = "404 Not Found";
        answer.body = R"({"v":1,"type":"error","error":"not found"})";
      }
      respond(std::move(answer));
      lock.lock();
    }
  }

  std::mutex mutex_;
  std::condition_variable wake_;
  std::vector<std::pair<ApiRequest, ApiRespond>> waiting_;
  std::vector<ApiRequest> seen_;
  bool held_ = false;
  bool stopping_ = false;
  std::thread thread_;
};

TEST(Http, ARequestToTheApiIsHandedOnAndAnsweredLaterFromAnotherThread) {
  LaterApi api;
  HealthState health;
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = 2,
                                    .web_dir = {},
                                    .documents = {},
                                    .api = api.handler()},
                                   health);
  ASSERT_TRUE(started.has_value()) << started.error();
  const std::uint16_t port = (*started)->port();

  const std::string body = R"({"keep":"guest"})";
  std::string answer =
      get(port, "/api/v1/echo?a=1&b=2",
          "Content-Type: application/json\r\nOrigin: https://exchange.example.com\r\n"
          "Cookie: dse_session=abc\r\nAuthorization: Bearer dse_FAKE\r\n"
          "X-Forwarded-For: 203.0.113.7\r\nContent-Length: " +
              std::to_string(body.size()) + "\r\n",
          "POST", body);
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 200 "));
  EXPECT_THAT(answer, HasSubstr("Content-Type: application/json\r\n"));
  EXPECT_THAT(answer, HasSubstr("Cache-Control: no-store\r\n"));
  EXPECT_THAT(answer, HasSubstr("X-Content-Type-Options: nosniff\r\n"));
  EXPECT_THAT(answer, HasSubstr("Set-Cookie: seen=1; HttpOnly\r\n"));
  EXPECT_EQ(body_of(answer), R"({"method":"POST","body":{"keep":"guest"}})");
  const std::vector<ApiRequest> seen = api.seen();
  ASSERT_EQ(seen.size(), 1U);
  EXPECT_EQ(seen[0].method, "POST");
  EXPECT_EQ(seen[0].path, "/api/v1/echo");
  EXPECT_EQ(seen[0].query, "a=1&b=2");
  EXPECT_EQ(seen[0].body, body);
  EXPECT_EQ(seen[0].content_type, "application/json");
  EXPECT_EQ(seen[0].origin, "https://exchange.example.com");
  EXPECT_EQ(seen[0].cookie, "dse_session=abc");
  EXPECT_EQ(seen[0].authorization, "Bearer dse_FAKE");
  EXPECT_EQ(seen[0].forwarded_for, "203.0.113.7");
  EXPECT_EQ(seen[0].address, "127.0.0.1");

  // A request without a body, and a path the API does not have.
  EXPECT_EQ(body_of(get(port, "/api/v1/echo")), R"({"method":"GET","body":null})");
  EXPECT_THAT(get(port, "/api/v1/nothing"), StartsWith("HTTP/1.1 404 "));
}

// § Security: an HTTP body may be 64 KB.
TEST(Http, ABodyLargerThanTheLimitIsRefusedAndNeverReachesTheApi) {
  LaterApi api;
  HealthState health;
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = 1,
                                    .web_dir = {},
                                    .documents = {},
                                    .api = api.handler()},
                                   health);
  ASSERT_TRUE(started.has_value()) << started.error();
  const std::uint16_t port = (*started)->port();
  const std::string most(kMaxBodyBytes, 'x');
  EXPECT_THAT(get(port, "/api/v1/other", "Content-Length: " + std::to_string(most.size()) + "\r\n",
                  "POST", most),
              StartsWith("HTTP/1.1 404 "))
      << "the limit itself is taken";
  const std::string more(kMaxBodyBytes + 1, 'x');
  const std::string answer =
      get(port, "/api/v1/other", "Content-Length: " + std::to_string(more.size()) + "\r\n", "POST",
          more);
  EXPECT_THAT(answer, StartsWith("HTTP/1.1 413 "));
  EXPECT_EQ(api.seen().size(), 1U);
}

TEST(Http, AnAnswerToAClientThatHasGoneOrFromAServerThatHasStoppedGoesNowhere) {
  LaterApi api;
  HealthState health;
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = 2,
                                    .web_dir = {},
                                    .documents = {},
                                    .api = api.handler()},
                                   health);
  ASSERT_TRUE(started.has_value()) << started.error();
  const std::uint16_t port = (*started)->port();
  api.hold(true);
  // The client asks and hangs up before the answer (its read gives up after two seconds).
  EXPECT_EQ(get(port, "/api/v1/echo"), "");
  // Another asks; its answer is kept until the server is gone.
  std::thread asker([port] { EXPECT_EQ(get(port, "/api/v1/echo"), ""); });
  ApiRespond first = api.keep_one();
  ApiRespond second = api.keep_one();
  first({.status = "200 OK", .body = "{}", .headers = {}});
  // The server still answers others.
  api.hold(false);
  EXPECT_THAT(get(port, "/api/v1/echo"), StartsWith("HTTP/1.1 200 "));
  started->reset();
  asker.join();
  second({.status = "200 OK", .body = "{}", .headers = {}});
}

/// What the listener tells of its WebSocket, gathered from its threads.
struct WsSeen {
  [[nodiscard]] WsHandlers handlers() {
    return {.opened =
                [this](WsOpened opened) {
                  const std::scoped_lock lock(mutex);
                  connections.push_back(std::move(opened));
                },
            .message =
                [this](WsId id, std::string text) {
                  const std::scoped_lock lock(mutex);
                  messages.emplace_back(id, std::move(text));
                },
            .closed =
                [this](WsId id) {
                  const std::scoped_lock lock(mutex);
                  gone.push_back(id);
                },
            .caught_up =
                [this](WsId id) {
                  const std::scoped_lock lock(mutex);
                  caught_up.push_back(id);
                }};
  }
  /// Waits for `count` connections, and gives their ids in the order they came.
  [[nodiscard]] std::vector<WsId> ids(std::size_t count) {
    for (int i = 0; i < 400; ++i) {
      {
        const std::scoped_lock lock(mutex);
        if (connections.size() >= count) {
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    const std::scoped_lock lock(mutex);
    std::vector<WsId> found;
    found.reserve(connections.size());
    for (const WsOpened& each : connections) {
      found.push_back(each.id);
    }
    return found;
  }
  template <class Done>
  [[nodiscard]] bool eventually(Done done) {
    for (int i = 0; i < 1000; ++i) {
      {
        const std::scoped_lock lock(mutex);
        if (done()) {
          return true;
        }
      }
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
  }

  std::mutex mutex;
  std::vector<WsOpened> connections;
  std::vector<std::pair<WsId, std::string>> messages;
  std::vector<WsId> gone;
  std::vector<WsId> caught_up;
};

std::unique_ptr<HttpServer> with_websocket(WsSeen& seen, const HealthState& health,
                                           unsigned threads = 2) {
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = threads,
                                    .web_dir = {},
                                    .documents = {},
                                    .api = {},
                                    .ws = seen.handlers()},
                                   health);
  EXPECT_TRUE(started.has_value()) << (started ? "" : started.error());
  return started ? std::move(*started) : nullptr;
}

TEST(HttpWebSocket, AClientConnectsIsHeardAnsweredAndSeenToGo) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health);
  ASSERT_NE(server, nullptr);
  test::WsClient client(server->port(),
                        "Origin: https://exchange.example.com\r\n"
                        "Cookie: dse_session=abc\r\nAuthorization: Bearer dse_FAKE\r\n"
                        "X-Forwarded-For: 203.0.113.7\r\n");
  ASSERT_TRUE(client.open()) << client.head();
  const std::vector<WsId> ids = seen.ids(1);
  ASSERT_EQ(ids.size(), 1U);
  {
    const std::scoped_lock lock(seen.mutex);
    const WsOpened& opened = seen.connections.front();
    EXPECT_EQ(opened.origin, "https://exchange.example.com");
    EXPECT_EQ(opened.cookie, "dse_session=abc");
    EXPECT_EQ(opened.authorization, "Bearer dse_FAKE");
    EXPECT_EQ(opened.forwarded_for, "203.0.113.7");
    EXPECT_EQ(opened.address, "127.0.0.1");
  }
  client.say(R"({"type":"ping","v":1,"id":"p1"})");
  ASSERT_TRUE(seen.eventually([&] { return seen.messages.size() == 1; }));
  EXPECT_EQ(seen.messages.front(),
            (std::pair<WsId, std::string>{ids[0], R"({"type":"ping","v":1,"id":"p1"})"}));
  server->send(ids[0], R"({"type":"pong","v":1,"id":"p1"})");
  EXPECT_EQ(client.hear(), R"({"type":"pong","v":1,"id":"p1"})");
  // In the order they were sent.
  for (int i = 0; i < 50; ++i) {
    server->send(ids[0], std::to_string(i));
  }
  for (int i = 0; i < 50; ++i) {
    ASSERT_EQ(client.hear(), std::to_string(i));
  }

  client.hang_up();
  ASSERT_TRUE(seen.eventually([&] { return seen.gone.size() == 1; }));
  EXPECT_EQ(seen.gone.front(), ids[0]);
  // What is sent to a connection that is gone goes nowhere.
  server->send(ids[0], "anyone?");
  server->close(ids[0]);
}

TEST(HttpWebSocket, WhatIsBroadcastReachesThoseSubscribedOnWhicheverLoopTheyAre) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health, 3);
  ASSERT_NE(server, nullptr);
  // More clients than loops: every loop has some.
  std::vector<std::unique_ptr<test::WsClient>> clients;
  for (int i = 0; i < 7; ++i) {
    clients.push_back(std::make_unique<test::WsClient>(server->port()));
    ASSERT_TRUE(clients.back()->open());
  }
  // Each in turn, so that the ids are in the order of the clients.
  std::vector<WsId> ids = seen.ids(7);
  ASSERT_EQ(ids.size(), 7U);
  for (std::size_t i = 0; i < 7; ++i) {
    server->send(ids[i], "you are " + std::to_string(i));
  }
  std::vector<std::size_t> client_of(7);
  for (std::size_t i = 0; i < 7; ++i) {
    const std::string told = clients[i]->hear().value_or("");
    ASSERT_TRUE(told.starts_with("you are "));
    client_of[std::stoul(told.substr(8))] = i;
  }
  // The first five take the book; all but the first the trades.
  for (std::size_t n = 0; n < 5; ++n) {
    server->subscribe(ids[n], "book:QUILO");
  }
  for (std::size_t n = 1; n < 7; ++n) {
    server->subscribe(ids[n], "trades:QUILO");
  }
  server->broadcast("book:QUILO", "book 1");
  server->broadcast("trades:QUILO", "trade 1");
  server->unsubscribe(ids[4], "book:QUILO");
  server->broadcast("book:QUILO", "book 2");
  server->send(ids[0], "end");
  for (std::size_t n = 0; n < 7; ++n) {
    server->send(ids[n], "end");
  }
  for (std::size_t n = 0; n < 7; ++n) {
    std::vector<std::string> heard;
    for (;;) {
      const std::string message = clients[client_of[n]]->hear().value_or("end");
      if (message == "end") {
        break;
      }
      heard.push_back(message);
    }
    std::vector<std::string> expected;
    if (n < 5) {
      expected.emplace_back("book 1");
    }
    if (n >= 1) {
      expected.emplace_back("trade 1");
    }
    if (n < 4) {
      expected.emplace_back("book 2");
    }
    EXPECT_EQ(heard, expected) << "connection " << n;
  }
}

TEST(HttpWebSocket, AConnectionIsClosedByTheServerAfterALastWord) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health);
  ASSERT_NE(server, nullptr);
  test::WsClient client(server->port());
  ASSERT_TRUE(client.open());
  const std::vector<WsId> ids = seen.ids(1);
  ASSERT_EQ(ids.size(), 1U);
  server->close(ids[0], R"({"type":"kick","v":1,"reason":"reconnect"})");
  EXPECT_EQ(client.hear(), R"({"type":"kick","v":1,"reason":"reconnect"})");
  EXPECT_EQ(client.hear(), std::nullopt);
  EXPECT_TRUE(client.closed());
  ASSERT_TRUE(seen.eventually([&] { return seen.gone.size() == 1; }));
}

// § Security: a WebSocket message may be 16 KB.
TEST(HttpWebSocket, AMessageLargerThanTheLimitEndsTheConnection) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health, 1);
  ASSERT_NE(server, nullptr);
  test::WsClient client(server->port());
  ASSERT_TRUE(client.open());
  client.say(std::string(kMaxWsMessageBytes, 'x'));
  ASSERT_TRUE(seen.eventually([&] { return seen.messages.size() == 1; }));
  EXPECT_EQ(seen.messages.front().second.size(), kMaxWsMessageBytes);
  client.say(std::string(kMaxWsMessageBytes + 1, 'x'));
  ASSERT_TRUE(seen.eventually([&] { return seen.gone.size() == 1; }));
  EXPECT_EQ(seen.messages.size(), 1U);
}

// § Security: a WebSocket that says nothing for its time is closed (two minutes as the gateway
// runs; eight seconds here, the least uWebSockets takes). What the server sends it does
// not count: the client says it is there with its own messages.
TEST(HttpWebSocket, AConnectionThatSaysNothingForItsTimeIsClosedAndOneThatSpeaksIsKept) {
  EXPECT_EQ(HttpOptions{}.ws_idle_seconds, 120);
  WsSeen seen;
  const HealthState health;
  auto started = HttpServer::start({.address = {.host = "127.0.0.1", .port = 0},
                                    .threads = 1,
                                    .web_dir = {},
                                    .documents = {},
                                    .api = {},
                                    .ws = seen.handlers(),
                                    .ws_idle_seconds = 8},
                                   health);
  ASSERT_TRUE(started.has_value()) << started.error();
  const auto& server = *started;
  test::WsClient quiet(server->port());
  ASSERT_TRUE(quiet.open());
  const std::vector<WsId> first = seen.ids(1);
  ASSERT_EQ(first.size(), 1U);
  test::WsClient lively(server->port());
  ASSERT_TRUE(lively.open());
  const std::vector<WsId> both = seen.ids(2);
  ASSERT_EQ(both.size(), 2U);
  const WsId lively_id = both[0] == first[0] ? both[1] : both[0];
  const auto began = std::chrono::steady_clock::now();
  // Twenty seconds: the quiet one is sent things and says nothing, the other speaks.
  while (std::chrono::steady_clock::now() - began < std::chrono::seconds(20)) {
    lively.say(R"({"type":"ping","v":1,"id":"p"})");
    server->send(first[0], "still there?");
    std::this_thread::sleep_for(std::chrono::seconds(2));
    const std::scoped_lock lock(seen.mutex);
    if (!seen.gone.empty()) {
      break;
    }
  }
  const auto after = std::chrono::steady_clock::now() - began;
  ASSERT_TRUE(seen.eventually([&] { return seen.gone.size() == 1; }));
  {
    const std::scoped_lock lock(seen.mutex);
    EXPECT_EQ(seen.gone.front(), first[0]);
  }
  EXPECT_GE(after, std::chrono::seconds(6));
  EXPECT_LT(after, std::chrono::seconds(18));
  // The one that spoke is still heard and answered.
  server->send(lively_id, "you are");
  EXPECT_EQ(lively.hear(), "you are");
}

// § Gateway and § Web API: a client that does not read is not sent what it has no room for, and is
// known to have caught up when it has taken what was waiting.
TEST(HttpWebSocket, AClientThatDoesNotReadIsNotSentMoreAndIsToldOfWhenItHasCaughtUp) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health, 1);
  ASSERT_NE(server, nullptr);
  test::WsClient slow(server->port());
  test::WsClient quick(server->port());
  ASSERT_TRUE(slow.open() && quick.open());
  const std::vector<WsId> ids = seen.ids(2);
  ASSERT_EQ(ids.size(), 2U);
  server->subscribe(ids[0], "book:QUILO");
  server->subscribe(ids[1], "book:QUILO");
  // Far more than the system and the server keep for one client.
  const std::string update(4'096, 'u');
  constexpr int kUpdates = 4'000;
  // One of the two reads each as it comes, and so gets every one; the other reads nothing.
  // Which client is which connection is told to each first.
  server->send(ids[0], "first");
  server->send(ids[1], "second");
  const bool slow_is_first = slow.hear() == "first";
  ASSERT_EQ(quick.hear(), slow_is_first ? "second" : "first");
  for (int i = 0; i < kUpdates; ++i) {
    server->broadcast("book:QUILO", update);
    ASSERT_EQ(quick.hear(), update) << i;
  }
  // (Whether it has "caught up" meanwhile is the system's doing: its buffers may have taken
  // what waited and then filled again, any number of times.)
  // Now it reads: fewer than were sent, and then the server knows it is there again.
  slow.patience(300);
  int got = 0;
  while (slow.hear().has_value()) {
    ++got;
  }
  EXPECT_GT(got, 0);
  EXPECT_LT(got, kUpdates);
  ASSERT_TRUE(seen.eventually([&] { return !seen.caught_up.empty(); }));
  {
    const std::scoped_lock lock(seen.mutex);
    for (const WsId id : seen.caught_up) {
      EXPECT_EQ(id, slow_is_first ? ids[0] : ids[1]) << "the quick one never fell behind";
    }
  }
  // And what is sent from then on arrives.
  server->broadcast("book:QUILO", "snapshot");
  slow.patience(2000);
  EXPECT_EQ(slow.hear(), "snapshot");
}

// § Performance: more broadcasts than a loop can send do not pile up unseen.
TEST(HttpWebSocket, ALoopThatHasNotSentWhatWasBroadcastIsBehindUntilItHas) {
  WsSeen seen;
  const HealthState health;
  const auto server = with_websocket(seen, health, 2);
  ASSERT_NE(server, nullptr);
  const test::WsClient client(server->port());
  ASSERT_TRUE(client.open());
  ASSERT_EQ(seen.ids(1).size(), 1U);
  EXPECT_FALSE(server->behind());
  {
    // The client's loop stops at the lock when it tells of the message.
    const std::scoped_lock lock(seen.mutex);
    client.say("hello");
    for (int i = 0; i < 1000 && !server->behind(); ++i) {
      server->broadcast("book:QUILO", "update");
      std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_TRUE(server->behind());
  }
  EXPECT_TRUE(seen.eventually([&] { return !server->behind(); }));
}

TEST(Http, WithoutATerminalOnlyTheApiIsThere) {
  HealthState health;
  health.set_ready();
  auto server = HttpServer::start(
      {.address = {.host = "127.0.0.1", .port = 0}, .threads = 1, .web_dir = "/nowhere/at/all"},
      health);
  ASSERT_TRUE(server.has_value()) << server.error();
  EXPECT_EQ((*server)->files(), 0U);
  EXPECT_THAT(get((*server)->port(), "/"), StartsWith("HTTP/1.1 404 "));
  EXPECT_THAT(get((*server)->port(), "/api/v1/status"), StartsWith("HTTP/1.1 200 "));
}

TEST(Http, AnAddressInUseIsAnErrorAndAStoppedServerAnswersNoMore) {
  auto serving = std::make_unique<Serving>(3);
  ASSERT_NE(serving->server, nullptr);
  const std::uint16_t port = serving->server->port();
  // Its own loops share the port; another server may not have it.
  HealthState health;
  auto second = HttpServer::start(
      {.address = {.host = "127.0.0.1", .port = port}, .threads = 1, .web_dir = {}}, health);
  EXPECT_FALSE(second.has_value());
  if (!second) {
    EXPECT_THAT(second.error(), StartsWith("cannot listen on 127.0.0.1:"));
  }
  // Each of many connections is answered, whichever loop it is given to.
  for (int i = 0; i < 40; ++i) {
    ASSERT_THAT(get(port, "/"), StartsWith("HTTP/1.1 200 ")) << i;
  }
  second = std::unexpected("stopped");
  serving.reset();
  EXPECT_EQ(get(port, "/"), "");
}

// § Security: the terminal's pages let in nothing but their own, and Turnstile's widget where
// the exchange uses it.
TEST(Http, ThePolicyOfThePagesLetsTurnstileInOnlyWhereItIsUsed) {
  EXPECT_EQ(content_security_policy(false), kContentSecurityPolicy);
  const std::string with = content_security_policy(true);
  EXPECT_THAT(with, HasSubstr("script-src 'self' https://challenges.cloudflare.com;"));
  EXPECT_THAT(with, ::testing::EndsWith("; frame-src https://challenges.cloudflare.com"));
  EXPECT_THAT(with, HasSubstr("default-src 'self';"));
  EXPECT_THAT(with, HasSubstr("frame-ancestors 'none'"));
}

}  // namespace
}  // namespace dse::gateway

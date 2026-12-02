#include "dse/gateway/tcp.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The gateway's TCP connections (spec 07), against real sockets on loopback.

namespace dse::gateway {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

struct Seen : TcpEvents {
  void connected(TcpConnectionId connection, std::string_view address) override {
    connections.emplace_back(connection, std::string{address});
  }
  void received(TcpConnectionId connection, std::string_view bytes) override {
    last = connection;
    data.append(bytes);
  }
  void disconnected(TcpConnectionId connection) override { gone.push_back(connection); }

  std::vector<std::pair<TcpConnectionId, std::string>> connections;
  TcpConnectionId last = 0;
  std::string data;
  std::vector<TcpConnectionId> gone;
};

/// A client with a blocking socket that gives up on a read after two seconds.
class Client {
 public:
  explicit Client(std::uint16_t port) : fd_(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    connected_ = ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) == 0;
    const timeval patience{.tv_sec = 2, .tv_usec = 0};
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
  }
  Client(const Client&) = delete;
  Client& operator=(const Client&) = delete;
  Client(Client&&) = delete;
  Client& operator=(Client&&) = delete;
  ~Client() { hang_up(); }

  [[nodiscard]] bool connected() const { return connected_; }
  void say(std::string_view bytes) const { ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL); }
  void hang_up() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }
  /// Up to `most` bytes of what has come; empty at the end of the connection or after two seconds.
  [[nodiscard]] std::string hear(std::size_t most = 4096) const {
    std::string bytes(most, '\0');
    const ssize_t got = ::recv(fd_, bytes.data(), bytes.size(), 0);
    bytes.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
    return bytes;
  }

 private:
  int fd_;
  bool connected_ = false;
};

/// Turns of the server until `done` or two seconds.
template <class Done>
bool turns(TcpServer& server, Seen& seen, Done done) {
  for (int i = 0; i < 200 && !done(); ++i) {
    server.poll(seen, 10);
  }
  return done();
}

std::unique_ptr<TcpServer> listening(const TcpOptions& options = {}) {
  auto server = TcpServer::listen({.host = "127.0.0.1", .port = 0}, options);
  EXPECT_TRUE(server.has_value()) << (server ? "" : server.error());
  return server ? std::move(*server) : nullptr;
}

TEST(Tcp, AClientConnectsIsHeardAndAnsweredAndIsSeenToGo) {
  const auto server = listening();
  ASSERT_NE(server, nullptr);
  EXPECT_NE(server->port(), 0);
  Seen seen;
  Client client(server->port());
  ASSERT_TRUE(client.connected());
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  const TcpConnectionId id = seen.connections.front().first;
  EXPECT_EQ(seen.connections.front().second, "127.0.0.1");
  EXPECT_EQ(server->connections(), 1U);

  client.say("hello");
  ASSERT_TRUE(turns(*server, seen, [&] { return seen.data == "hello"; }));
  EXPECT_EQ(seen.last, id);
  server->send(id, "and to you");
  EXPECT_EQ(client.hear(), "and to you");

  client.hang_up();
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.gone.empty(); }));
  EXPECT_THAT(seen.gone, ElementsAre(id));
  EXPECT_EQ(server->connections(), 0U);
  // What is sent to a connection that is gone goes nowhere.
  server->send(id, "anyone?");
  server->close(id);
}

TEST(Tcp, WhatWasSentBeforeACloseArrivesAndTheOwnerHearsNoMoreOfIt) {
  const auto server = listening();
  ASSERT_NE(server, nullptr);
  Seen seen;
  Client client(server->port());
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  const TcpConnectionId id = seen.connections.front().first;
  // More than a socket takes at once, and the client has said something that is not read.
  const std::string much(3'000'000, 'x');
  client.say("unread");
  server->send(id, much);
  server->close(id);
  std::size_t heard = 0;
  bool ended = false;
  for (int i = 0; i < 4000 && !ended; ++i) {
    server->poll(seen, 0);
    const std::string part = client.hear(65536);
    heard += part.size();
    ended = part.empty();
  }
  EXPECT_EQ(heard, much.size());
  EXPECT_TRUE(ended);
  ASSERT_TRUE(turns(*server, seen, [&] { return server->connections() == 0; }));
  EXPECT_THAT(seen.gone, IsEmpty());
  EXPECT_THAT(seen.data, IsEmpty()) << "nothing is taken from a connection that is being closed";
}

TEST(Tcp, AClientThatDoesNotReadIsLetGoWhenTooMuchWaitsForIt) {
  const auto server = listening({.max_pending = 262'144});
  ASSERT_NE(server, nullptr);
  Seen seen;
  const Client client(server->port());
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  const TcpConnectionId id = seen.connections.front().first;
  const std::string chunk(65'536, 'x');
  // The kernel takes some megabytes for the client; then it piles up here.
  for (int i = 0; i < 2000 && server->connections() == 1 && seen.gone.empty(); ++i) {
    server->send(id, chunk);
    server->poll(seen, 0);
  }
  EXPECT_THAT(seen.gone, ElementsAre(id));
  EXPECT_EQ(server->connections(), 0U);
}

TEST(Tcp, AClosedConnectionThatNeverTakesItsBytesIsDroppedAfterAWhile) {
  const auto server = listening({.linger_ms = 100});
  ASSERT_NE(server, nullptr);
  Seen seen;
  const Client client(server->port());
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  server->close(seen.connections.front().first);
  // The client neither reads nor closes.
  ASSERT_TRUE(turns(*server, seen, [&] { return server->connections() == 0; }));
  EXPECT_THAT(seen.gone, IsEmpty());
}

TEST(Tcp, AServerThatHasStoppedListeningKeepsItsClientsAndTakesNoMore) {
  const auto server = listening();
  ASSERT_NE(server, nullptr);
  Seen seen;
  Client client(server->port());
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  const TcpConnectionId id = seen.connections.front().first;

  server->stop_listening();
  const Client late(server->port());
  EXPECT_FALSE(late.connected());
  // Another may listen there at once: a gateway that takes this one's place.
  EXPECT_TRUE(TcpServer::listen({.host = "127.0.0.1", .port = server->port()}).has_value());

  client.say("still here");
  ASSERT_TRUE(turns(*server, seen, [&] { return seen.data == "still here"; }));
  server->send(id, "and so am I");
  EXPECT_EQ(client.hear(), "and so am I");
  EXPECT_EQ(seen.connections.size(), 1U);
}

TEST(Tcp, AnAddressInUseIsAnErrorThatSaysSo) {
  const auto server = listening();
  ASSERT_NE(server, nullptr);
  const auto second = TcpServer::listen({.host = "127.0.0.1", .port = server->port()});
  ASSERT_FALSE(second.has_value());
  EXPECT_THAT(second.error(), ::testing::HasSubstr("cannot listen on 127.0.0.1:"));
}

}  // namespace
}  // namespace dse::gateway

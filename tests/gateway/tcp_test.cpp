#include "dse/gateway/tcp.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>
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

// TLS (spec 07): the same connections with a certificate.

/// A certificate for `localhost` and its key, made for the test and gone with it.
class Certificate {
 public:
  Certificate()
      : directory_(std::filesystem::temp_directory_path() /
                   ("dse-tls-" + std::to_string(::getpid()) + "-" + std::to_string(++made_))) {
    std::filesystem::create_directories(directory_);
    EVP_PKEY* const key = EVP_EC_gen("P-256");
    X509* const x509 = X509_new();
    ASN1_INTEGER_set(X509_get_serialNumber(x509), 1);
    X509_gmtime_adj(X509_getm_notBefore(x509), -60);
    X509_gmtime_adj(X509_getm_notAfter(x509), 3600);
    X509_set_pubkey(x509, key);
    X509_NAME* const name = X509_get_subject_name(x509);
    const std::string host = "localhost";
    X509_NAME_add_entry_by_txt(name, "CN", MBSTRING_ASC,
                               // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
                               reinterpret_cast<const unsigned char*>(host.c_str()), -1, -1, 0);
    X509_set_issuer_name(x509, name);
    X509_sign(x509, key, EVP_sha256());
    write(certificate(), [&](std::FILE* file) { PEM_write_X509(file, x509); });
    write(key_file(), [&](std::FILE* file) {
      PEM_write_PrivateKey(file, key, nullptr, nullptr, 0, nullptr, nullptr);
    });
    X509_free(x509);
    EVP_PKEY_free(key);
  }
  Certificate(const Certificate&) = delete;
  Certificate& operator=(const Certificate&) = delete;
  Certificate(Certificate&&) = delete;
  Certificate& operator=(Certificate&&) = delete;
  ~Certificate() { std::filesystem::remove_all(directory_); }

  [[nodiscard]] std::string certificate() const { return (directory_ / "cert.pem").string(); }
  [[nodiscard]] std::string key_file() const { return (directory_ / "key.pem").string(); }
  [[nodiscard]] TcpOptions options() const {
    return {.tls_certificate = certificate(), .tls_key = key_file()};
  }

 private:
  template <class Write>
  static void write(const std::string& path, Write write) {
    const std::unique_ptr<std::FILE, int (*)(std::FILE*)> file{std::fopen(path.c_str(), "w"),
                                                               std::fclose};
    ASSERT_NE(file, nullptr) << path;
    write(file.get());
  }

  static inline int made_ = 0;
  std::filesystem::path directory_;
};

/// A TLS client that trusts `certificate` alone. Its handshake needs the
/// server's turns, so it is done in steps with a socket that does not wait.
class TlsClient {
 public:
  TlsClient(std::uint16_t port, const Certificate& certificate)
      : context_(SSL_CTX_new(TLS_client_method())), fd_(::socket(AF_INET, SOCK_STREAM, 0)) {
    SSL_CTX_load_verify_locations(context_, certificate.certificate().c_str(), nullptr);
    SSL_CTX_set_verify(context_, SSL_VERIFY_PEER, nullptr);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    EXPECT_EQ(::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
    const timeval patience{.tv_sec = 0, .tv_usec = 10'000};
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
    ssl_ = SSL_new(context_);
    SSL_set_fd(ssl_, fd_);
    SSL_set_connect_state(ssl_);
  }
  TlsClient(const TlsClient&) = delete;
  TlsClient& operator=(const TlsClient&) = delete;
  TlsClient(TlsClient&&) = delete;
  TlsClient& operator=(TlsClient&&) = delete;
  ~TlsClient() {
    SSL_free(ssl_);
    SSL_CTX_free(context_);
    ::close(fd_);
  }

  /// A step of the handshake; true once it is over.
  [[nodiscard]] bool shaken() { return SSL_do_handshake(ssl_) == 1; }
  [[nodiscard]] long verified() const { return SSL_get_verify_result(ssl_); }
  [[nodiscard]] int version() const { return SSL_version(ssl_); }
  void say(std::string_view bytes) {
    EXPECT_EQ(SSL_write(ssl_, bytes.data(), static_cast<int>(bytes.size())),
              static_cast<int>(bytes.size()));
  }
  /// What has come, if anything; `ended` when the server has said that no more comes.
  [[nodiscard]] std::string hear() {
    std::string bytes(65'536, '\0');
    const int got = SSL_read(ssl_, bytes.data(), static_cast<int>(bytes.size()));
    if (got <= 0) {
      ended_ = ended_ || SSL_get_error(ssl_, got) == SSL_ERROR_ZERO_RETURN;
    }
    bytes.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
    return bytes;
  }

  [[nodiscard]] bool ended() const { return ended_; }

 private:
  bool ended_ = false;
  SSL_CTX* context_;
  int fd_;
  SSL* ssl_ = nullptr;
};

TEST(TcpTls, AClientThatTrustsTheCertificateIsHeardAndAnsweredAndToldOfTheEnd) {
  const Certificate certificate;
  const auto server = listening(certificate.options());
  ASSERT_NE(server, nullptr);
  EXPECT_TRUE(server->tls());
  Seen seen;
  TlsClient client(server->port(), certificate);
  ASSERT_TRUE(turns(*server, seen, [&] { return client.shaken(); }));
  EXPECT_EQ(client.verified(), X509_V_OK);
  EXPECT_GE(client.version(), TLS1_2_VERSION);
  ASSERT_EQ(seen.connections.size(), 1U);
  const TcpConnectionId id = seen.connections.front().first;
  // Nothing of the handshake is the owner's to see.
  EXPECT_THAT(seen.data, IsEmpty());

  client.say("hello");
  ASSERT_TRUE(turns(*server, seen, [&] { return seen.data == "hello"; }));
  // More than a record holds, each way.
  const std::string much(300'000, 'x');
  server->send(id, much);
  std::string heard;
  ASSERT_TRUE(turns(*server, seen, [&] {
    heard += client.hear();
    return heard.size() >= much.size();
  }));
  EXPECT_EQ(heard, much);
  seen.data.clear();
  client.say(much);
  ASSERT_TRUE(turns(*server, seen, [&] { return seen.data.size() >= much.size(); }));
  EXPECT_EQ(seen.data, much);

  // A close says so in TLS, after what was sent: an end, not a cut.
  server->send(id, "goodbye");
  server->close(id);
  heard.clear();
  ASSERT_TRUE(turns(*server, seen, [&] {
    heard += client.hear();
    return client.ended();
  }));
  EXPECT_EQ(heard, "goodbye");
  EXPECT_THAT(seen.gone, IsEmpty());
}

TEST(TcpTls, WhatIsSentBeforeTheHandshakeIsOverWaitsForItAndIsNeverSentInTheClear) {
  const Certificate certificate;
  const auto server = listening(certificate.options());
  ASSERT_NE(server, nullptr);
  Seen seen;
  TlsClient client(server->port(), certificate);
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.connections.empty(); }));
  const TcpConnectionId id = seen.connections.front().first;
  server->send(id, "early");
  EXPECT_EQ(server->pending(id), 5U);
  ASSERT_TRUE(turns(*server, seen, [&] { return client.shaken(); }));
  std::string heard;
  ASSERT_TRUE(turns(*server, seen, [&] {
    heard += client.hear();
    return !heard.empty();
  }));
  EXPECT_EQ(heard, "early");
}

TEST(TcpTls, AClientThatDoesNotSpeakTlsIsLetGoAndHearsNothing) {
  const Certificate certificate;
  const auto server = listening(certificate.options());
  ASSERT_NE(server, nullptr);
  Seen seen;
  Client client(server->port());
  client.say(
      "8=FIX.4.4\x01"
      "9=5\x01"
      "35=0\x01"
      "10=000\x01");
  ASSERT_TRUE(turns(*server, seen, [&] { return !seen.gone.empty(); }));
  EXPECT_THAT(seen.data, IsEmpty());
  EXPECT_EQ(server->connections(), 0U);
  // At most a TLS alert came back; nothing a FIX client could read.
  EXPECT_EQ(client.hear().find("8=FIX"), std::string::npos);
}

TEST(TcpTls, ACertificateOrKeyThatCannotBeUsedIsAnErrorThatSaysWhich) {
  const Certificate certificate;
  const Certificate another;
  const SocketAddress address{.host = "127.0.0.1", .port = 0};
  auto server = TcpServer::listen(
      address, {.tls_certificate = "/nowhere/cert.pem", .tls_key = certificate.key_file()});
  ASSERT_FALSE(server.has_value());
  EXPECT_THAT(server.error(),
              ::testing::StartsWith("cannot read the certificate /nowhere/cert.pem"));
  server = TcpServer::listen(
      address, {.tls_certificate = certificate.certificate(), .tls_key = "/nowhere/key.pem"});
  ASSERT_FALSE(server.has_value());
  EXPECT_THAT(server.error(), ::testing::StartsWith("cannot use the private key /nowhere/key.pem"));
  server = TcpServer::listen(
      address, {.tls_certificate = certificate.certificate(), .tls_key = another.key_file()});
  ASSERT_FALSE(server.has_value());
  EXPECT_THAT(server.error(), ::testing::HasSubstr("key values mismatch"));
  server = TcpServer::listen(address, {.tls_certificate = certificate.certificate()});
  ASSERT_FALSE(server.has_value());
  EXPECT_EQ(server.error(), "TLS needs a certificate and its key, and has only one");
}

}  // namespace
}  // namespace dse::gateway

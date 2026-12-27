#include "dse/gateway/fetch.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <openssl/ssl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <string>
#include <thread>
#include <utility>

#include "test_certificate.hpp"

// The gateway's requests to other servers (§ Web API), against a server of the test's own on
// the loopback address: plain, and with TLS under a certificate made for the test.

namespace dse::gateway {
namespace {

using ::testing::HasSubstr;

/// A server that takes one connection, reads a request, and answers with what the test
/// says; with a certificate it does so over TLS.
class Server {
 public:
  explicit Server(std::string answer, const Certificate* certificate = nullptr,
                  std::chrono::milliseconds delay = {})
      : listener_(::socket(AF_INET, SOCK_STREAM, 0)), secure_(certificate != nullptr) {
    const int yes = 1;
    ::setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof yes);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    EXPECT_EQ(::bind(listener_, reinterpret_cast<const sockaddr*>(&address), sizeof address), 0);
    EXPECT_EQ(::listen(listener_, 4), 0);
    socklen_t size = sizeof address;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    ::getsockname(listener_, reinterpret_cast<sockaddr*>(&address), &size);
    port_ = ntohs(address.sin_port);
    thread_ = std::thread([this, answer = std::move(answer), certificate, delay] {
      serve(answer, certificate, delay);
    });
  }
  Server(const Server&) = delete;
  Server& operator=(const Server&) = delete;
  Server(Server&&) = delete;
  Server& operator=(Server&&) = delete;
  ~Server() {
    ::shutdown(listener_, SHUT_RDWR);
    ::close(listener_);
    thread_.join();
  }

  [[nodiscard]] std::string url(std::string_view path, std::string_view host = "localhost") const {
    return std::string{secure_ ? "https://" : "http://"} + std::string{host} + ":" +
           std::to_string(port_) + std::string{path};
  }
  /// What the client sent, once it has been answered.
  [[nodiscard]] const std::string& request() const { return request_; }

 private:
  void serve(const std::string& answer, const Certificate* certificate,
             std::chrono::milliseconds delay) {
    const int client = ::accept(listener_, nullptr, nullptr);
    if (client < 0) {
      return;
    }
    SSL_CTX* context = nullptr;
    SSL* ssl = nullptr;
    if (certificate != nullptr) {
      context = SSL_CTX_new(TLS_server_method());
      SSL_CTX_use_certificate_file(context, certificate->certificate().c_str(), SSL_FILETYPE_PEM);
      SSL_CTX_use_PrivateKey_file(context, certificate->key_file().c_str(), SSL_FILETYPE_PEM);
      ssl = SSL_new(context);
      SSL_set_fd(ssl, client);
      if (SSL_accept(ssl) != 1) {
        SSL_free(ssl);
        SSL_CTX_free(context);
        ::close(client);
        return;
      }
    }
    const auto read = [&](char* buffer, std::size_t size) {
      return ssl != nullptr ? SSL_read(ssl, buffer, static_cast<int>(size))
                            : static_cast<int>(::recv(client, buffer, size, 0));
    };
    // The head, and as much body as it says.
    std::array<char, 2048> buffer{};
    std::size_t wanted = std::string::npos;
    while (request_.size() < wanted) {
      const int got = read(buffer.data(), buffer.size());
      if (got <= 0) {
        break;
      }
      request_.append(buffer.data(), static_cast<std::size_t>(got));
      if (const auto end = request_.find("\r\n\r\n"); end != std::string::npos) {
        const auto length = request_.find("Content-Length: ");
        wanted =
            end + 4 +
            (length != std::string::npos && length < end ? std::stoul(request_.substr(length + 16))
                                                         : 0);
      }
    }
    std::this_thread::sleep_for(delay);
    if (ssl != nullptr) {
      SSL_write(ssl, answer.data(), static_cast<int>(answer.size()));
      SSL_shutdown(ssl);
      SSL_free(ssl);
      SSL_CTX_free(context);
    } else {
      ::send(client, answer.data(), answer.size(), MSG_NOSIGNAL);
    }
    ::close(client);
  }

  int listener_;
  std::uint16_t port_ = 0;
  bool secure_ = false;
  std::string request_;
  std::thread thread_;
};

/// Sends `request` through a `Fetcher` and waits for its answer.
std::expected<FetchResult, std::string> fetched(FetchRequest request, FetcherOptions options = {}) {
  options.timeout_ms = options.timeout_ms == 5000 ? 2000 : options.timeout_ms;
  Fetcher fetcher(std::move(options));
  std::promise<std::expected<FetchResult, std::string>> answered;
  fetcher.fetch(std::move(request), [&](std::expected<FetchResult, std::string> result) {
    answered.set_value(std::move(result));
  });
  return answered.get_future().get();
}

FetchRequest get(std::string url) {
  FetchRequest request;
  request.url = std::move(url);
  return request;
}

TEST(Fetch, ARequestIsSentAndItsAnswerReadByItsLength) {
  const Server server(
      "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n"
      "content-length: 9\r\n\r\n{\"ok\":1}\nand more that is not of it");
  FetchRequest request = get(server.url("/user?x=1"));
  request.headers = {{"Authorization", "Bearer FAKE"}, {"Accept", "application/json"}};
  const auto answer = fetched(request);
  ASSERT_TRUE(answer.has_value()) << answer.error();
  EXPECT_EQ(answer->status, 200);
  EXPECT_EQ(answer->body, "{\"ok\":1}\n");
  EXPECT_THAT(server.request(),
              ::testing::StartsWith("GET /user?x=1 HTTP/1.1\r\nHost: localhost:"));
  EXPECT_THAT(server.request(), HasSubstr("\r\nConnection: close\r\n"));
  EXPECT_THAT(server.request(), HasSubstr("\r\nAuthorization: Bearer FAKE\r\n"));
  EXPECT_THAT(server.request(), ::testing::Not(HasSubstr("Content-Length")));
}

TEST(Fetch, ABodyIsSentWithItsLengthAndAChunkedAnswerPutTogether) {
  const Server server(
      "HTTP/1.1 201 Created\r\nTransfer-Encoding: chunked\r\n\r\n"
      "5\r\nhello\r\n1;note=x\r\n \r\nb\r\nchunky here\r\n0\r\n\r\n");
  FetchRequest request = get(server.url("/login/oauth/access_token"));
  request.method = "POST";
  request.body = "code=FAKE&client_id=abc";
  const auto answer = fetched(request);
  ASSERT_TRUE(answer.has_value()) << answer.error();
  EXPECT_EQ(answer->status, 201);
  EXPECT_EQ(answer->body, "hello chunky here");
  EXPECT_THAT(server.request(), ::testing::StartsWith("POST /login/oauth/access_token HTTP/1.1"));
  EXPECT_THAT(server.request(), HasSubstr("\r\nContent-Length: 23\r\n"));
  EXPECT_THAT(server.request(), ::testing::EndsWith("\r\n\r\ncode=FAKE&client_id=abc"));
}

TEST(Fetch, AnAnswerWithoutALengthIsAllThereIsAndAnErrorStatusIsAnAnswer) {
  const Server server("HTTP/1.0 404 Not Found\r\n\r\nno such thing");
  const auto answer = fetched(get(server.url("/")));
  ASSERT_TRUE(answer.has_value()) << answer.error();
  EXPECT_EQ(answer->status, 404);
  EXPECT_EQ(answer->body, "no such thing");
}

TEST(Fetch, WhatCannotBeFetchedSaysWhy) {
  EXPECT_THAT(fetched(get("ftp://example.com/")).error(), HasSubstr("not a URL"));
  EXPECT_THAT(fetched(get("http://:80/")).error(), HasSubstr("not a URL"));
  EXPECT_THAT(fetched(get("http://localhost:port/")).error(), HasSubstr("not a URL"));
  {
    // Nothing listens where a server just was.
    std::string gone;
    {
      const Server server("");
      gone = server.url("/");
      EXPECT_FALSE(fetched(get(gone)).has_value());
    }
    EXPECT_FALSE(fetched(get(gone)).has_value());
  }
  {
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 70000\r\n\r\n");
    EXPECT_THAT(fetched(get(server.url("/"))).error(), HasSubstr("too large"));
  }
  {
    const Server server("HTTP/1.1 200 OK\r\n\r\n" + std::string(70'000, 'x'));
    EXPECT_THAT(fetched(get(server.url("/"))).error(), HasSubstr("too large"));
  }
  {
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 10\r\n\r\nshort");
    EXPECT_THAT(fetched(get(server.url("/"))).error(), HasSubstr("broke off"));
  }
  {
    const Server server("SSH-2.0-OpenSSH\r\n\r\n");
    EXPECT_THAT(fetched(get(server.url("/"))).error(), HasSubstr("not an HTTP answer"));
  }
  {
    // A server that takes its time: the client does not wait for it.
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok", nullptr,
                        std::chrono::milliseconds(1500));
    const auto began = std::chrono::steady_clock::now();
    EXPECT_THAT(fetched(get(server.url("/")), {.timeout_ms = 300}).error(),
                HasSubstr("no answer in time"));
    EXPECT_LT(std::chrono::steady_clock::now() - began, std::chrono::milliseconds(1200));
  }
}

TEST(Fetch, OverTlsTheServersCertificateMustBeTheHostsAndFromAnAuthorityThatIsTrusted) {
  const Certificate certificate;
  {
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret", &certificate);
    const auto answer = fetched(get(server.url("/user")), {.ca_file = certificate.certificate()});
    ASSERT_TRUE(answer.has_value()) << answer.error();
    EXPECT_EQ(answer->body, "secret");
    EXPECT_THAT(server.request(), ::testing::StartsWith("GET /user HTTP/1.1"));
  }
  {
    // The system's authorities did not sign it.
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret", &certificate);
    const auto answer = fetched(get(server.url("/user")));
    ASSERT_FALSE(answer.has_value());
    EXPECT_THAT(answer.error(), HasSubstr("certificate not accepted"));
    EXPECT_EQ(server.request(), "") << "nothing was sent to a server that was not believed";
  }
  {
    // It is `localhost`'s, and that is not what was asked for.
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 6\r\n\r\nsecret", &certificate);
    const auto answer =
        fetched(get(server.url("/user", "127.0.0.1")), {.ca_file = certificate.certificate()});
    ASSERT_FALSE(answer.has_value());
    EXPECT_THAT(answer.error(), HasSubstr("certificate not accepted"));
  }
  {
    // A server that does not speak TLS at all.
    const Server server("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok");
    std::string url = server.url("/");
    url.replace(0, 4, "https");
    EXPECT_FALSE(fetched(get(url), {.ca_file = certificate.certificate()}).has_value());
  }
  {
    // And one that does, asked without: it hangs up, which is not the same as being slow.
    const Server server("", &certificate);
    std::string url = server.url("/");
    url.replace(0, 5, "http");
    EXPECT_THAT(fetched(get(url)).error(), HasSubstr("the connection broke"));
  }
}

TEST(Fetch, NoMoreRequestsWaitThanMayAndThoseLeftWhenItGoesAreDropped) {
  const Server server("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok", nullptr,
                      std::chrono::milliseconds(300));
  // Answers come on the fetcher's thread, refusals on this one.
  std::atomic<int> refused{0};
  std::atomic<int> answered{0};
  {
    Fetcher fetcher({.timeout_ms = 2000, .max_waiting = 2});
    std::promise<void> first;
    fetcher.fetch(get(server.url("/")), [&](const auto& result) {
      answered += result.has_value() ? 1 : 0;
      first.set_value();
    });
    // The first is in hand or waiting; of four more, at most two wait.
    for (int i = 0; i < 4; ++i) {
      fetcher.fetch(get("http://localhost:1/"), [&](const auto& result) {
        refused += !result.has_value() && result.error() == "too many requests are waiting" ? 1 : 0;
      });
    }
    EXPECT_GE(refused.load(), 2);
    first.get_future().get();
  }
  EXPECT_EQ(answered.load(), 1);
}

TEST(Fetch, WhatAUrlDoesNotTakeAsItIsIsEncoded) {
  EXPECT_EQ(url_encoded("abc-XYZ_0.9~"), "abc-XYZ_0.9~");
  EXPECT_EQ(url_encoded("https://exchange.example.com/a b?c=d&e"),
            "https%3A%2F%2Fexchange.example.com%2Fa%20b%3Fc%3Dd%26e");
  EXPECT_EQ(url_encoded("\xC3\xA9+"), "%C3%A9%2B");
}

}  // namespace
}  // namespace dse::gateway

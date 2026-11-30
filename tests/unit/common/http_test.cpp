#include <gtest/gtest.h>

#include <string>

#include "dse/common/http.hpp"

namespace dse {
namespace {

TEST(HttpRequest, ParsesMethodAndPath) {
  const std::string text = "GET /health HTTP/1.1\r\nHost: localhost\r\n\r\n";
  const HttpRequest request = parse_http_request(text);
  EXPECT_EQ(request.status, HttpParseStatus::complete);
  EXPECT_EQ(request.method, "GET");
  EXPECT_EQ(request.path, "/health");
}

TEST(HttpRequest, DropsTheQueryString) {
  const std::string text = "GET /metrics?name=x HTTP/1.0\r\n\r\n";
  const HttpRequest request = parse_http_request(text);
  EXPECT_EQ(request.status, HttpParseStatus::complete);
  EXPECT_EQ(request.path, "/metrics");
}

TEST(HttpRequest, IsIncompleteUntilTheBlankLine) {
  EXPECT_EQ(parse_http_request("").status, HttpParseStatus::incomplete);
  EXPECT_EQ(parse_http_request("GET /health HTTP/1.1\r\n").status, HttpParseStatus::incomplete);
  EXPECT_EQ(parse_http_request("GET /health HTTP/1.1\r\nHost: x\r\n\r").status,
            HttpParseStatus::incomplete);
}

TEST(HttpRequest, IsTooLargeAtTheLimitWithoutABlankLine) {
  EXPECT_EQ(parse_http_request(std::string(kMaxHttpRequestBytes - 1, 'a')).status,
            HttpParseStatus::incomplete);
  EXPECT_EQ(parse_http_request(std::string(kMaxHttpRequestBytes, 'a')).status,
            HttpParseStatus::too_large);
  const std::string long_head =
      "GET / HTTP/1.1\r\nX: " + std::string(kMaxHttpRequestBytes, 'a') + "\r\n\r\n";
  EXPECT_EQ(parse_http_request(long_head).status, HttpParseStatus::too_large);
}

TEST(HttpRequest, RejectsMalformedRequestLines) {
  for (const char* line : {"GET", "GET /health", "get /health HTTP/1.1", "GET health HTTP/1.1",
                           "GET /health HTTP/2", "GET /a b HTTP/1.1", " /health HTTP/1.1",
                           "GETGETGETGETGETGET / HTTP/1.1", "GET /\x01 HTTP/1.1", ""}) {
    EXPECT_EQ(parse_http_request(std::string(line) + "\r\n\r\n").status,
              HttpParseStatus::bad_request)
        << line;
  }
}

TEST(HttpResponse, FormatsACompleteCloseDelimitedResponse) {
  EXPECT_EQ(format_http_response(200, "text/plain; charset=utf-8", "ok\n"),
            "HTTP/1.1 200 OK\r\n"
            "Content-Type: text/plain; charset=utf-8\r\n"
            "Content-Length: 3\r\n"
            "Connection: close\r\n"
            "\r\n"
            "ok\n");
}

TEST(HttpResponse, MethodNotAllowedNamesTheAllowedMethod) {
  EXPECT_NE(format_http_response(405, "text/plain", "").find("\r\nAllow: GET\r\n"),
            std::string::npos);
}

TEST(HttpResponse, ParsesStatusAndBody) {
  const auto response =
      parse_http_response(format_http_response(503, "text/plain", "starting: journal\n"));
  ASSERT_TRUE(response.has_value());
  EXPECT_EQ(response->status, 503);
  EXPECT_EQ(response->body, "starting: journal\n");
}

TEST(HttpResponse, RejectsWhatIsNotAResponse) {
  for (const char* text :
       {"", "HTTP/1.1 200 OK\r\n", "SSH-2.0-x\r\n\r\n", "HTTP/1.1 2x0 OK\r\n\r\n"}) {
    EXPECT_FALSE(parse_http_response(text).has_value()) << text;
  }
}

TEST(HttpGet, FailsWithTheAddressWhenNothingListens) {
  // Port 1 on loopback is never open in the test environment.
  const auto response = http_get({"127.0.0.1", 1}, "/health", std::chrono::seconds(1));
  ASSERT_FALSE(response.has_value());
  EXPECT_NE(response.error().find("cannot connect to 127.0.0.1:1: "), std::string::npos)
      << response.error();
}

}  // namespace
}  // namespace dse

#include "dse/gateway/api/web.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

// The accounts of the web API (spec 08, spec 13), with a stand-in for the data service: the
// questions it is asked are looked at and answered by the test.

namespace dse::gateway::api {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::StartsWith;

constexpr std::string_view kSecret = "FAKE-session-secret-of-the-test-0123456789";
constexpr std::string_view kOrigin = "https://exchange.example.com";
constexpr std::int64_t kSecond = 1'000'000'000;
constexpr std::uint64_t kAccount = 1'000'007;
constexpr std::uint64_t kCredential = 31;

struct Desk : fix::Asker {
  Desk()
      : api({.session_secret = std::string{kSecret},
             .allowed_origins = {std::string{kOrigin}},
             .trusted_proxies = {"10.0.0.2"}},
            *this) {}

  std::uint64_t ask(wire::ServiceRequest request) override {
    asked.push_back(std::move(request));
    return 100 + asked.size();
  }

  /// A request as a browser of the exchange's own pages would send it.
  static ApiRequest request(std::string method, std::string path) {
    ApiRequest made;
    made.method = std::move(method);
    made.path = std::move(path);
    made.content_type = "application/json";
    made.origin = kOrigin;
    made.address = "198.51.100.7";
    return made;
  }

  void send(const ApiRequest& request) {
    answer.reset();
    api.handle(request, [this](ApiResponse response) { answer = std::move(response); }, now);
  }

  /// Answers the question asked last.
  void reply(wire::RpcStatus status, const std::function<void(wire::RpcReplyBody&)>& fill) {
    wire::ServiceReply reply;
    reply.correlation_id(100 + asked.size());
    reply.status(status);
    fill(reply.body());
    EXPECT_TRUE(api.on_reply(reply, now));
  }
  void account_made() {
    reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
      wire::AccountChangeReply made;
      made.account_id(kAccount);
      body.account_change(made);
    });
  }
  void credential_kept() {
    reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) { body.credentials({}); });
  }
  void credential_is(bool valid) {
    reply(wire::RpcStatus::RPC_OK, [valid](wire::RpcReplyBody& body) {
      wire::CredentialCheckReply checked;
      checked.valid(valid);
      checked.account_id(kAccount);
      checked.credential_id(kCredential);
      body.credential_check(checked);
    });
  }
  void account_loaded() {
    reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
      wire::AccountPage page;
      page.account_id(kAccount);
      page.kind(wire::AccountKind::GUEST);
      page.display_name("swift-otter-4821");
      page.cash(1'000'000'000);
      wire::Position held;
      held.symbol("QUILO");
      held.quantity(300);
      page.positions().push_back(held);
      page.last_page(true);
      body.account(page);
    });
  }

  /// Makes a guest and returns the cookie the browser was given, as it would send it back.
  std::string guest() {
    send(request("POST", "/api/v1/auth/guest"));
    account_made();
    credential_kept();
    account_loaded();
    if (got().headers.empty()) {
      return {};
    }
    const std::string& set = got().headers.front().second;
    return set.substr(0, set.find(';'));
  }

  /// The answer that was given; a test that reads it when none was fails here.
  [[nodiscard]] const ApiResponse& got() const {
    static const ApiResponse kNone{.status = "no answer", .body = {}, .headers = {}};
    EXPECT_TRUE(answer.has_value());
    return answer ? *answer : kNone;
  }

  std::vector<wire::ServiceRequest> asked;
  std::optional<ApiResponse> answer;
  std::int64_t now = 1'800'000'000 * kSecond;
  WebApi api;
};

TEST(ApiWeb, ASessionCookieIsATokenSignedWithTheSecretAndNothingElseIsTaken) {
  const std::string token = new_session_token();
  EXPECT_THAT(token, StartsWith("dse_"));
  EXPECT_EQ(token.size(), 47U);
  EXPECT_NE(new_session_token(), token);
  const std::string value = sign_session(token, kSecret);
  EXPECT_THAT(value, StartsWith(token + "."));
  EXPECT_EQ(verify_session(value, kSecret), token);
  // Another secret, a changed token, a changed signature, no signature, nothing.
  EXPECT_EQ(verify_session(value, "FAKE-another-secret"), std::nullopt);
  std::string changed = value;
  changed[6] = changed[6] == 'A' ? 'B' : 'A';
  EXPECT_EQ(verify_session(changed, kSecret), std::nullopt);
  changed = value;
  changed.back() = changed.back() == 'A' ? 'B' : 'A';
  EXPECT_EQ(verify_session(changed, kSecret), std::nullopt);
  EXPECT_EQ(verify_session(token, kSecret), std::nullopt);
  EXPECT_EQ(verify_session(token + ".", kSecret), std::nullopt);
  EXPECT_EQ(verify_session("", kSecret), std::nullopt);
  EXPECT_EQ(verify_session("." + value.substr(value.find('.') + 1), kSecret), std::nullopt);
}

TEST(ApiWeb, ACookieIsFoundByItsNameAmongOthers) {
  EXPECT_EQ(cookie("dse_session=abc", "dse_session"), "abc");
  EXPECT_EQ(cookie("theme=dark; dse_session=abc.def; other=1", "dse_session"), "abc.def");
  EXPECT_EQ(cookie("xdse_session=no; dse_session2=no", "dse_session"), std::nullopt);
  EXPECT_EQ(cookie("", "dse_session"), std::nullopt);
}

TEST(ApiWeb, AGuestIsMadeGivenASessionAndToldWhoItIs) {
  Desk desk;
  desk.send(Desk::request("POST", "/api/v1/auth/guest"));
  EXPECT_FALSE(desk.answer.has_value()) << "the data service has not answered";
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_EQ(desk.asked[0].body().account_change().action(), wire::AccountAction::CREATE_GUEST);
  EXPECT_NE(desk.asked[0].body().account_change().request_key(), 0U);
  desk.account_made();
  // The session is a token of the account's: the data service is given the secret to hash.
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::CredentialChangeRequest& session = desk.asked[1].body().credential_change();
  EXPECT_EQ(session.action(), wire::CredentialAction::CREATE_API_TOKEN);
  EXPECT_EQ(session.account_id(), kAccount);
  EXPECT_EQ(session.scope(), wire::TokenScope::SCOPE_TRADE);
  EXPECT_STREQ(session.label().c_str(), "session");
  const std::string token = session.secret().c_str();
  EXPECT_THAT(token, StartsWith("dse_"));
  desk.credential_kept();
  ASSERT_EQ(desk.asked.size(), 3U);
  EXPECT_EQ(desk.asked[2].body().account_load().account_id(), kAccount);
  desk.account_loaded();

  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"account":{"id":"1000007","name":"swift-otter-4821","kind":"guest"},)"
            R"("cash":"100000.00","positions":[{"symbol":"QUILO","quantity":300,"reserved":0,)"
            R"("average_cost":"0.00"}]})");
  ASSERT_EQ(desk.got().headers.size(), 1U);
  EXPECT_EQ(desk.got().headers[0].first, "Set-Cookie");
  // The cookie: the token signed, for scripts not to read, over TLS only, for ninety days.
  EXPECT_EQ(desk.got().headers[0].second,
            "dse_session=" + sign_session(token, kSecret) +
                "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=7776000");
  EXPECT_EQ(desk.api.waiting(), 0U);
}

// Spec 08, CSRF: a request that changes something is JSON from an allowed origin.
TEST(ApiWeb, ARequestThatChangesSomethingFromAnotherOriginOrNotAsJsonIsRefused) {
  Desk desk;
  for (const char* path : {"/api/v1/auth/guest", "/api/v1/auth/logout"}) {
    ApiRequest elsewhere = Desk::request("POST", path);
    elsewhere.origin = "https://evil.example.com";
    desk.send(elsewhere);
    ASSERT_TRUE(desk.answer.has_value()) << path;
    EXPECT_EQ(desk.got().status, "403 Forbidden") << path;
    EXPECT_EQ(desk.got().body, R"({"v":1,"type":"error","error":"origin not allowed"})");
    ApiRequest none = Desk::request("POST", path);
    none.origin.clear();
    desk.send(none);
    EXPECT_EQ(desk.got().status, "403 Forbidden") << path;
    // A form a page elsewhere could post without asking.
    ApiRequest form = Desk::request("POST", path);
    form.content_type = "application/x-www-form-urlencoded";
    desk.send(form);
    EXPECT_EQ(desk.got().status, "415 Unsupported Media Type") << path;
  }
  EXPECT_THAT(desk.asked, IsEmpty());
}

TEST(ApiWeb, AnAccountIsToldToWhoeverShowsItsSessionOrAToken) {
  Desk desk;
  const std::string cookie_pair = desk.guest();
  desk.asked.clear();

  ApiRequest mine = Desk::request("GET", "/api/v1/account");
  mine.cookie = "theme=dark; " + cookie_pair;
  desk.send(mine);
  ASSERT_EQ(desk.asked.size(), 1U);
  const wire::CredentialCheckRequest& check = desk.asked[0].body().credential_check();
  EXPECT_EQ(check.kind(), wire::CredentialKind::API_TOKEN);
  EXPECT_EQ(sign_session(check.secret().c_str(), kSecret),
            cookie_pair.substr(cookie_pair.find('=') + 1));
  desk.credential_is(true);
  desk.account_loaded();
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_THAT(desk.got().body, HasSubstr(R"("name":"swift-otter-4821")"));
  EXPECT_THAT(desk.got().headers, IsEmpty());

  // An API token (the Developers page) says the same without a cookie.
  desk.asked.clear();
  ApiRequest program = Desk::request("GET", "/api/v1/account");
  program.origin.clear();
  program.content_type.clear();
  program.authorization = "Bearer dse_FAKETOKENFAKETOKENFAKETOKENFAKETOKENFAKE";
  desk.send(program);
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_STREQ(desk.asked[0].body().credential_check().secret().c_str(),
               "dse_FAKETOKENFAKETOKENFAKETOKENFAKETOKENFAKE");
  desk.credential_is(true);
  desk.account_loaded();
  EXPECT_EQ(desk.got().status, "200 OK");
}

// Spec 13: a session cannot be made up, and one that has ended is no session.
TEST(ApiWeb, WithoutASessionWithAForgedOneOrWithOneThatEndedThereIsNoAccount) {
  Desk desk;
  desk.send(Desk::request("GET", "/api/v1/account"));
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "401 Unauthorized");
  EXPECT_EQ(desk.got().body, R"({"v":1,"type":"error","error":"not signed in"})");

  // A cookie this exchange did not sign: the data service is not even asked.
  ApiRequest forged = Desk::request("GET", "/api/v1/account");
  forged.cookie = "dse_session=" + sign_session(new_session_token(), "FAKE-another-secret");
  desk.send(forged);
  EXPECT_EQ(desk.got().status, "401 Unauthorized");
  forged.cookie = "dse_session=" + new_session_token();
  desk.send(forged);
  EXPECT_EQ(desk.got().status, "401 Unauthorized");
  EXPECT_THAT(desk.asked, IsEmpty());

  // One it did sign, that the data service no longer has (logged out, revoked).
  ApiRequest ended = Desk::request("GET", "/api/v1/account");
  ended.cookie = "dse_session=" + sign_session(new_session_token(), kSecret);
  desk.send(ended);
  ASSERT_EQ(desk.asked.size(), 1U);
  desk.credential_is(false);
  EXPECT_EQ(desk.got().status, "401 Unauthorized");
}

TEST(ApiWeb, ALogoutEndsTheSessionAtTheDataServiceAndTakesTheCookieAway) {
  Desk desk;
  const std::string cookie_pair = desk.guest();
  desk.asked.clear();
  ApiRequest logout = Desk::request("POST", "/api/v1/auth/logout");
  logout.cookie = cookie_pair;
  desk.send(logout);
  ASSERT_EQ(desk.asked.size(), 1U);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::CredentialChangeRequest& revoke = desk.asked[1].body().credential_change();
  EXPECT_EQ(revoke.action(), wire::CredentialAction::REVOKE_CREDENTIAL);
  EXPECT_EQ(revoke.account_id(), kAccount);
  EXPECT_EQ(revoke.credential_id(), kCredential);
  desk.credential_kept();
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "200 OK");
  ASSERT_EQ(desk.got().headers.size(), 1U);
  EXPECT_EQ(desk.got().headers[0].second,
            "dse_session=; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=0");

  // Without a session there is nothing to end, and the cookie goes all the same.
  desk.asked.clear();
  desk.send(Desk::request("POST", "/api/v1/auth/logout"));
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_THAT(desk.got().headers[0].second, StartsWith("dse_session=; "));
  EXPECT_THAT(desk.asked, IsEmpty());
}

// Spec 13: 5 guests an address an hour, 50 a /24.
TEST(ApiWeb, AnAddressMayMakeFiveGuestsAnHourAndItsNetworkFifty) {
  Desk desk;
  for (int i = 0; i < 5; ++i) {
    EXPECT_FALSE(desk.guest().empty()) << i;
  }
  desk.asked.clear();
  desk.send(Desk::request("POST", "/api/v1/auth/guest"));
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
  EXPECT_EQ(desk.got().headers.front(),
            (std::pair<std::string, std::string>{"Retry-After", "3600"}));
  EXPECT_THAT(desk.asked, IsEmpty());
  // Another address of the same /24 still may, until the network has had its fifty.
  int made = 5;
  for (int host = 8; host < 20; ++host) {
    for (int i = 0; i < 5 && made < 50; ++i, ++made) {
      ApiRequest neighbour = Desk::request("POST", "/api/v1/auth/guest");
      neighbour.address = "198.51.100." + std::to_string(host);
      desk.send(neighbour);
      ASSERT_FALSE(desk.answer.has_value()) << "guest " << made << " was refused";
      desk.account_made();
      desk.credential_kept();
      desk.account_loaded();
    }
  }
  ApiRequest one_more = Desk::request("POST", "/api/v1/auth/guest");
  one_more.address = "198.51.100.200";
  desk.send(one_more);
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
  // Another network is not held to it; and an hour later the first address may again.
  one_more.address = "203.0.113.9";
  desk.send(one_more);
  EXPECT_FALSE(desk.answer.has_value());
  desk.account_made();
  desk.credential_kept();
  desk.account_loaded();
  desk.now += 3600 * kSecond;
  EXPECT_FALSE(desk.guest().empty());
}

// Spec 13: the source address is what a trusted proxy says, and only what a trusted proxy says.
TEST(ApiWeb, TheAddressAProxySaysIsBelievedOnlyOfATrustedProxy) {
  Desk desk;
  // Through the proxy: each client is counted by its own address.
  for (int client = 0; client < 8; ++client) {
    ApiRequest through = Desk::request("POST", "/api/v1/auth/guest");
    through.address = "10.0.0.2";
    through.forwarded_for = "192.0.2.1, 203.0.113." + std::to_string(client);
    desk.send(through);
    ASSERT_FALSE(desk.answer.has_value()) << client;
    desk.account_made();
    desk.credential_kept();
    desk.account_loaded();
  }
  // Not through it: the header is anyone's to write, and the connection's address counts.
  for (int i = 0; i < 6; ++i) {
    ApiRequest direct = Desk::request("POST", "/api/v1/auth/guest");
    direct.address = "192.0.2.77";
    direct.forwarded_for = "203.0.113." + std::to_string(100 + i);
    desk.send(direct);
    if (i < 5) {
      ASSERT_FALSE(desk.answer.has_value()) << i;
      desk.account_made();
      desk.credential_kept();
      desk.account_loaded();
    }
  }
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
}

TEST(ApiWeb, WhenTheDataServiceDoesNotAnswerTheExchangeIsBusy) {
  Desk desk;
  desk.send(Desk::request("POST", "/api/v1/auth/guest"));
  desk.now += 4 * kSecond;
  desk.api.tick(desk.now);
  EXPECT_FALSE(desk.answer.has_value());
  desk.now += 2 * kSecond;
  desk.api.tick(desk.now);
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "503 Service Unavailable");
  EXPECT_EQ(desk.got().body, R"({"v":1,"type":"error","error":"exchange busy"})");
  EXPECT_EQ(desk.api.waiting(), 0U);
  // Its answer, when it comes after all, is to no question any more.
  wire::ServiceReply late;
  late.correlation_id(101);
  EXPECT_FALSE(desk.api.on_reply(late, desk.now));
}

TEST(ApiWeb, AnotherMethodOrPathIsSaidToBe) {
  Desk desk;
  desk.send(Desk::request("GET", "/api/v1/auth/guest"));
  EXPECT_EQ(desk.got().status, "405 Method Not Allowed");
  EXPECT_EQ(desk.got().headers.front(), (std::pair<std::string, std::string>{"Allow", "POST"}));
  desk.send(Desk::request("DELETE", "/api/v1/account"));
  EXPECT_EQ(desk.got().status, "405 Method Not Allowed");
  EXPECT_EQ(desk.got().headers.front(), (std::pair<std::string, std::string>{"Allow", "GET"}));
  desk.send(Desk::request("GET", "/api/v1/orders"));
  EXPECT_EQ(desk.got().status, "404 Not Found");
  desk.send(Desk::request("GET", "/api/v2/account"));
  EXPECT_EQ(desk.got().status, "404 Not Found");
}

}  // namespace
}  // namespace dse::gateway::api

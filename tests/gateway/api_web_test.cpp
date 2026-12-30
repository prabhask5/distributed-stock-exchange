#include "dse/gateway/api/web.hpp"

#include "dse/dds/report_rows.hpp"
#include "dse/gateway/api/history.hpp"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <optional>
#include <string>
#include <vector>

// The accounts of the web API (§ Web API, § Security), with a stand-in for the data service: the
// questions it is asked are looked at and answered by the test.

namespace dse::gateway::api {
namespace {

using ::testing::EndsWith;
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
      : Desk(WebOptions{.session_secret = std::string{kSecret},
                        .allowed_origins = {std::string{kOrigin}},
                        .trusted_proxies = {"10.0.0.2"}}) {}
  explicit Desk(WebOptions options) : api(std::move(options), *this) {}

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
      // A session's token trades.
      checked.scope(wire::TokenScope::SCOPE_TRADE);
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
      // Bought at $48.10.
      held.cost(144'300'000);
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
            R"("average_cost":"48.10"}],"self_trade":"cancel_newest"})");
  ASSERT_EQ(desk.got().headers.size(), 1U);
  EXPECT_EQ(desk.got().headers[0].first, "Set-Cookie");
  // The cookie: the token signed, for scripts not to read, over TLS only, for ninety days.
  EXPECT_EQ(desk.got().headers[0].second,
            "dse_session=" + sign_session(token, kSecret) +
                "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=7776000");
  EXPECT_EQ(desk.api.waiting(), 0U);
}

// A browser does not keep a `Secure` cookie for a page it got without TLS: Safari not even for
// `http://localhost`, where the first look at the exchange is.
TEST(ApiWeb, ThePageOfAnExchangeWithoutTlsGetsACookieItCanKeep) {
  Desk desk{WebOptions{.session_secret = std::string{kSecret},
                       .allowed_origins = {"http://localhost:8080", std::string{kOrigin}}}};
  ApiRequest make = Desk::request("POST", "/api/v1/auth/guest");
  make.origin = "http://localhost:8080";
  desk.send(make);
  desk.account_made();
  desk.credential_kept();
  desk.account_loaded();
  ASSERT_EQ(desk.got().headers.size(), 1U);
  EXPECT_THAT(desk.got().headers[0].second,
              EndsWith("; Path=/; HttpOnly; SameSite=Lax; Max-Age=7776000"));
  ApiRequest logout = Desk::request("POST", "/api/v1/auth/logout");
  logout.origin = "http://localhost:8080";
  desk.send(logout);
  EXPECT_EQ(desk.got().headers[0].second,
            "dse_session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0");
}

// § Web API, CSRF: a request that changes something is JSON from an allowed origin.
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

// § Web API: which origins are the exchange's own pages. Named, those and no other; not
// named, the origin of the address the request was sent to, so that an exchange started
// with no configuration can be used from the pages it serves and from no other site's.
TEST(ApiWeb, WithNoOriginsNamedTheGatewaysOwnAddressIsTheOneThatIsAllowed) {
  const std::vector<std::string> named{"https://exchange.example.com"};
  EXPECT_TRUE(origin_allowed(named, "https://exchange.example.com", "internal:8080"));
  EXPECT_FALSE(origin_allowed(named, "http://internal:8080", "internal:8080"));
  EXPECT_FALSE(origin_allowed(named, "", "exchange.example.com"));
  const std::vector<std::string> none;
  EXPECT_TRUE(origin_allowed(none, "http://localhost:8080", "localhost:8080"));
  EXPECT_TRUE(origin_allowed(none, "https://Exchange.Example.com", "exchange.example.com"));
  for (const auto& [origin, host] : std::initializer_list<std::pair<const char*, const char*>>{
           {"https://evil.example.com", "exchange.example.com"},
           {"http://localhost:8081", "localhost:8080"},
           {"http://localhost", "localhost:8080"},
           {"https://exchange.example.com.evil.example.com", "exchange.example.com"},
           {"https://exchange.example.com", ""},
           {"", ""},
           {"", "localhost:8080"},
           {"null", "null"},
           {"localhost:8080", "localhost:8080"},
           {"ftp://localhost:8080", "localhost:8080"}}) {
    EXPECT_FALSE(origin_allowed(none, origin, host)) << origin << " to " << host;
  }

  // Through the API: a gateway told of no origin makes a guest for its own page only.
  WebOptions options;
  options.session_secret = std::string{kSecret};
  Desk desk(options);
  ApiRequest request = Desk::request("POST", "/api/v1/auth/guest");
  request.origin = "http://localhost:8080";
  request.host = "exchange.example.com";
  desk.send(request);
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "403 Forbidden");
  EXPECT_THAT(desk.asked, IsEmpty());
  request.host = "localhost:8080";
  desk.send(request);
  EXPECT_EQ(desk.asked.size(), 1U) << "the data service is asked for an account";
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
  // The session slides: its cookie comes back with its ninety days again.
  ASSERT_EQ(desk.got().headers.size(), 1U);
  EXPECT_EQ(desk.got().headers[0].first, "Set-Cookie");
  EXPECT_EQ(desk.got().headers[0].second,
            cookie_pair + "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=7776000");

  // An API token says the same without a cookie.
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

// § Security: a session cannot be made up, and one that has ended is no session.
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

// § Security: 5 guests an address an hour, 50 a /24.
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

// § Security: a flood from many addresses, none of which makes more than its share.
TEST(ApiWeb, EverybodyTogetherMayMakeSoManyGuestsAnHour) {
  Desk desk(WebOptions{.session_secret = std::string{kSecret},
                       .allowed_origins = {std::string{kOrigin}},
                       .guests_in_all = 3});
  const auto from = [&desk](int network) {
    ApiRequest request = Desk::request("POST", "/api/v1/auth/guest");
    request.address = "203." + std::to_string(network) + ".113.9";
    desk.send(request);
  };
  for (int network = 1; network <= 3; ++network) {
    from(network);
    ASSERT_FALSE(desk.answer.has_value()) << network;
    desk.account_made();
    desk.credential_kept();
    desk.account_loaded();
    desk.now += 60 * kSecond;
  }
  from(4);
  ASSERT_TRUE(desk.answer.has_value());
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
  // The first was made three minutes ago: there is room again when it is an hour old.
  EXPECT_EQ(desk.got().headers.front(),
            (std::pair<std::string, std::string>{"Retry-After", "3421"}));
  desk.now += 3421 * kSecond;
  from(4);
  EXPECT_FALSE(desk.answer.has_value());
}

// § Security: the source address is what a trusted proxy says, and only what a trusted proxy says.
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

// One IPv6 customer has a /64 to choose addresses from.
TEST(ApiWeb, AnIpv6VisitorIsCountedByItsNetwork) {
  Desk desk;
  for (int i = 0; i < 6; ++i) {
    ApiRequest request = Desk::request("POST", "/api/v1/auth/guest");
    request.address = "2001:db8:1:2::" + std::to_string(i + 1);
    desk.send(request);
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
  desk.send(Desk::request("POST", "/api/v1/candles"));
  EXPECT_EQ(desk.got().status, "405 Method Not Allowed");
  desk.send(Desk::request("GET", "/api/v1/nothing"));
  EXPECT_EQ(desk.got().status, "404 Not Found");
  desk.send(Desk::request("GET", "/api/v2/account"));
  EXPECT_EQ(desk.got().status, "404 Not Found");
}

// --- history (§ Web API) ---------------------------------------------------------------

/// A `GET` of `path` with `query`, as anyone might send it.
ApiRequest get(std::string path, std::string query, std::string cookie = {}) {
  ApiRequest made = Desk::request("GET", std::move(path));
  made.content_type.clear();
  made.origin.clear();
  made.query = std::move(query);
  made.cookie = std::move(cookie);
  return made;
}

// 2026-12-02T14:30:00Z
constexpr std::int64_t kHalfPast = 1'796'221'800 * kSecond;

TEST(ApiWeb, CandlesAreAPageOfTheDataServicesNewestFirstWithWhereTheNextBegins) {
  Desk desk;
  desk.send(get("/api/v1/candles",
                "symbol=QUILO&interval=300&from=2026-12-02T14%3A00%3A00Z&to=2026-12-02T15:00:00Z"));
  ASSERT_EQ(desk.asked.size(), 1U);
  const wire::HistoryRequest& asked = desk.asked[0].body().history();
  EXPECT_EQ(asked.kind(), wire::HistoryKind::CANDLES);
  EXPECT_STREQ(asked.symbol().c_str(), "QUILO");
  EXPECT_EQ(asked.interval_seconds(), 300U);
  EXPECT_EQ(asked.from_time(), kHalfPast - (1800 * kSecond));
  EXPECT_EQ(asked.to_time(), kHalfPast + (1800 * kSecond));
  EXPECT_EQ(asked.cursor(), 0U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::Candle candle;
    candle.start_time(kHalfPast);
    candle.open(481'000);
    candle.high(482'200);
    candle.low(481'000);
    candle.close(482'000);
    candle.volume(800);
    wire::HistoryPage page;
    page.rows().candles({candle});
    page.next_cursor(static_cast<std::uint64_t>(kHalfPast));
    body.history(page);
  });
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"symbol":"QUILO","interval":300,"candles":[{"time":)"
            R"("2026-12-02T14:30:00.000000Z","open":"48.10","high":"48.22","low":"48.10",)"
            R"("close":"48.20","volume":800}],"next":"1796221800000000000"})");

  // The page after it, and a minute's candles when no interval is said.
  desk.send(get("/api/v1/candles", "symbol=QUILO&before=1796221800000000000"));
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().history().cursor(), static_cast<std::uint64_t>(kHalfPast));
  EXPECT_EQ(desk.asked[1].body().history().interval_seconds(), 60U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::HistoryPage page;
    page.rows().candles({});
    body.history(page);
  });
  EXPECT_EQ(desk.got().body, R"({"v":1,"symbol":"QUILO","interval":60,"candles":[]})");
}

TEST(ApiWeb, AQueryThatCannotBeReadIsABadRequestAndTheDataServiceIsNotAsked) {
  Desk desk;
  for (const char* query :
       {"", "interval=60", "symbol=", "symbol=TOOLONGSYM", "symbol=QUILO&interval=7",
        "symbol=QUILO&interval=sixty", "symbol=QUILO&from=yesterday",
        "symbol=QUILO&to=2026-13-02T14:30:00Z", "symbol=QUILO&before=0", "symbol=QUILO&before=x",
        // Found by the `api_web` fuzz target: a year whose nanoseconds 64 bits do not hold.
        "symbol=QUILO&from=6211-12-02T14:00:01Z", "symbol=QUILO&to=1969-12-31T23:59:59Z"}) {
    desk.send(get("/api/v1/candles", query));
    EXPECT_EQ(desk.got().status, "400 Bad Request") << query;
    EXPECT_EQ(desk.got().body, R"({"v":1,"type":"error","error":"bad request"})");
  }
  desk.send(get("/api/v1/trades", "before=5"));
  EXPECT_EQ(desk.got().status, "400 Bad Request");
  desk.send(get("/api/v1/leaderboard", "period=year"));
  EXPECT_EQ(desk.got().status, "400 Bad Request");
  EXPECT_THAT(desk.asked, IsEmpty());
  // What the data service itself calls invalid is the request's fault too.
  desk.send(get("/api/v1/trades", "symbol=QUILO"));
  desk.reply(wire::RpcStatus::RPC_INVALID, [](wire::RpcReplyBody& body) { body.history({}); });
  EXPECT_EQ(desk.got().status, "400 Bad Request");
}

// § Web API: a day's candles are asked of the data service as its day statistics.
TEST(ApiWeb, ADaysCandlesAreTheDaysFigures) {
  Desk desk;
  desk.send(get("/api/v1/candles", "symbol=QUILO&interval=86400"));
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_EQ(desk.asked[0].body().history().kind(), wire::HistoryKind::DAY_STATS);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::Candle day;
    day.start_time(kHalfPast - (1800 * kSecond));
    day.open(480'000);
    day.high(491'000);
    day.low(479'000);
    day.close(486'200);
    day.volume(166'000);
    wire::HistoryPage page;
    page.rows().candles({day});
    // As the data service says it: the kind that was asked.
    page.rows()._d(wire::HistoryKind::DAY_STATS);
    body.history(page);
  });
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"symbol":"QUILO","interval":86400,"candles":[{"time":)"
            R"("2026-12-02T14:00:00.000000Z","open":"48.00","high":"49.10","low":"47.90",)"
            R"("close":"48.62","volume":166000}]})");
  desk.send(get("/api/v1/candles", "symbol=QUILO&interval=7200"));
  EXPECT_EQ(desk.got().status, "400 Bad Request");
}

TEST(ApiWeb, TradesAreThePrintsNewestFirst) {
  Desk desk;
  desk.send(get("/api/v1/trades", "symbol=QUILO&before=9002"));
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_EQ(desk.asked[0].body().history().kind(), wire::HistoryKind::TRADES);
  EXPECT_EQ(desk.asked[0].body().history().cursor(), 9002U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::TradeRecord trade;
    trade.trade_id(9001);
    trade.time(kHalfPast + kSecond);
    trade.price(481'000);
    trade.quantity(40);
    trade.aggressor(wire::Side::SELL);
    wire::HistoryPage page;
    page.rows().trades({trade});
    body.history(page);
  });
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"symbol":"QUILO","trades":[{"trade_id":"9001",)"
            R"("time":"2026-12-02T14:30:01.000000Z","price":"48.10","quantity":40,)"
            R"("aggressor":"sell","condition":"regular"}]})");
}

TEST(ApiWeb, TheResultsAgainstTheFirmsAreAnsweredWithoutAskingForThem) {
  Desk desk;
  FirmBook firms;
  wire::FirmFigures figures;
  figures.account_id(1'000'001);
  figures.name("maker-1");
  firms.told(figures);
  wire::AgainstFirm against;
  against.firm_account_id(1'000'001);
  against.trades(2);
  against.made(84'000);
  wire::ResultRow row;
  row.account_id(kAccount);
  row.display_name("swift-otter-4821");
  row.firms().push_back(against);
  wire::ResultChunk chunk;
  chunk.chunks(1);
  chunk.rows().push_back(row);
  firms.told(chunk);
  desk.api.shows(firms);

  const std::string cookie = desk.guest();
  desk.asked.clear();
  desk.send(get("/api/v1/firms/results", ""));
  EXPECT_THAT(desk.asked, ::testing::IsEmpty());
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"best":[{"rank":1,"name":"swift-otter-4821","kind":"guest","ahead":1,)"
            R"("made":"8.40"}],"firms":[{"firm":"halden-pryce","people_ahead_percent":100}],)"
            R"("ahead_of_all":1,"people":1})");
  // Whose the session is, is all that is asked.
  desk.send(get("/api/v1/firms/results", "", cookie));
  desk.credential_is(true);
  EXPECT_EQ(desk.asked.size(), 1U);
  EXPECT_THAT(desk.got().body,
              ::testing::HasSubstr(R"("own":{"standing":{"rank":1,"name":"swift-otter-4821",)"
                                   R"("kind":"guest","ahead":1,"made":"8.40"},"firms":[{"firm":)"
                                   R"("halden-pryce","trades":2,"made":"8.40"}]})"));
}

TEST(ApiWeb, TheLeaderboardIsAnyonesToReadAndTellsWhoIsSignedInTheirOwnPlace) {
  Desk desk;
  const auto board = [](wire::RpcReplyBody& body) {
    wire::LeaderboardRow first;
    first.rank(1);
    first.display_name("swift-otter-4821");
    first.equity(1'125'000'000);
    first.return_bp(1250);
    wire::LeaderboardRow own;
    own.rank(2);
    own.display_name("octocat");
    own.kind(wire::AccountKind::GITHUB);
    own.equity(969'300'000);
    own.return_bp(-307);
    wire::LeaderboardPage page;
    page.rows({first, own});
    page.own(own);
    page.accounts(2);
    page.computed_at(kHalfPast + (10 * kSecond));
    body.leaderboard(page);
  };
  const std::string cookie = desk.guest();
  desk.asked.clear();
  desk.send(get("/api/v1/leaderboard", "period=all", cookie));
  ASSERT_EQ(desk.asked.size(), 1U);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().leaderboard().period(), wire::LeaderboardPeriod::PERIOD_ALL);
  EXPECT_EQ(desk.asked[1].body().leaderboard().account_id(), kAccount);
  desk.reply(wire::RpcStatus::RPC_OK, board);
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"period":"all","rows":[{"rank":1,"name":"swift-otter-4821","kind":"guest",)"
            R"("equity":"112500.00","return_percent":"12.50"},{"rank":2,"name":"octocat",)"
            R"("kind":"github","equity":"96930.00","return_percent":"-3.07"}],"own":{"rank":2,)"
            R"("name":"octocat","kind":"github","equity":"96930.00","return_percent":"-3.07"},)"
            R"("accounts":2,"computed_at":"2026-12-02T14:30:10.000000Z"})");

  // Without a session, and with one that has ended: the board all the same, for nobody.
  desk.asked.clear();
  desk.send(get("/api/v1/leaderboard", ""));
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_EQ(desk.asked[0].body().leaderboard().period(), wire::LeaderboardPeriod::PERIOD_DAY);
  EXPECT_EQ(desk.asked[0].body().leaderboard().account_id(), 0U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) { body.leaderboard({}); });
  EXPECT_EQ(desk.got().body, R"({"v":1,"period":"day","rows":[],"accounts":0})");
  desk.asked.clear();
  desk.send(get("/api/v1/leaderboard", "", cookie));
  desk.credential_is(false);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().leaderboard().account_id(), 0U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) { body.leaderboard({}); });

  // Found by the `api_web` fuzz target: with a credential and a data service that says
  // nothing, the request waited to be told whose the credential is and then asked for the
  // board, to wait as long again. It is told `busy` when the first wait is over.
  desk.asked.clear();
  desk.answer.reset();
  desk.send(get("/api/v1/leaderboard", "", cookie));
  ASSERT_EQ(desk.asked.size(), 1U);
  desk.now += 6 * kSecond;
  desk.api.tick(desk.now);
  EXPECT_EQ(desk.got().status, "503 Service Unavailable");
  EXPECT_EQ(desk.asked.size(), 1U) << "nothing more is asked";
  EXPECT_EQ(desk.api.waiting(), 0U);
}

TEST(ApiWeb, AnAccountsOrdersAndExecutionsAreItsOwnToRead) {
  Desk desk;
  for (const char* path : {"/api/v1/orders", "/api/v1/executions"}) {
    desk.send(get(path, ""));
    EXPECT_EQ(desk.got().status, "401 Unauthorized") << path;
  }
  EXPECT_THAT(desk.asked, IsEmpty());
  const std::string cookie = desk.guest();
  wire::ExecutionReport quilo;
  quilo.market_id(1);
  quilo.exec_id(4411);
  quilo.order_id(88213);
  quilo.symbol("QUILO");
  quilo.price(481'000);
  quilo.quantity(100);
  quilo.leaves_quantity(100);
  quilo.timestamp(kHalfPast);
  wire::ExecutionReport night = quilo;
  night.symbol("NIGHT");
  night.order_id(88214);

  desk.asked.clear();
  desk.send(get("/api/v1/orders", "status=all&symbol=QUILO&before=88300", cookie));
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::OrderStatusRequest& asked = desk.asked[1].body().order_status();
  EXPECT_EQ(asked.account_id(), kAccount);
  EXPECT_FALSE(asked.open_only());
  EXPECT_EQ(asked.cursor(), 88300U);
  desk.reply(wire::RpcStatus::RPC_OK, [&](wire::RpcReplyBody& body) {
    wire::OrderStatusPage page;
    dds::put_report(page.orders(), page.more(), night);
    dds::put_report(page.orders(), page.more(), quilo);
    page.next_cursor(88213);
    body.order_status(page);
  });
  const std::string row =
      R"({"v":1,"exec_type":"accepted","exec_id":"E1-4411","order_id":"88213","symbol":"QUILO",)"
      R"("side":"buy","order_type":"limit","time_in_force":"day","status":"open","quantity":100,)"
      R"("price":"48.10","leaves":100,"filled":0,"time":"2026-12-02T14:30:00.123456Z"})";
  const std::string at_half_past = std::string{row}.replace(row.find(".123456"), 7, ".000000");
  EXPECT_EQ(desk.got().body, R"({"v":1,"orders":[)" + at_half_past + R"(],"next":"88213"})");

  // Open orders are what is asked for unless all are.
  desk.send(get("/api/v1/orders", "", cookie));
  desk.credential_is(true);
  EXPECT_TRUE(desk.asked.back().body().order_status().open_only());
  desk.send(get("/api/v1/orders", "status=closed", cookie));
  EXPECT_EQ(desk.got().status, "400 Bad Request");

  desk.asked.clear();
  desk.send(get("/api/v1/executions", "", cookie));
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().history().kind(), wire::HistoryKind::EXECUTIONS);
  EXPECT_EQ(desk.asked[1].body().history().account_id(), kAccount);
  desk.reply(wire::RpcStatus::RPC_OK, [&](wire::RpcReplyBody& body) {
    wire::HistoryPage page;
    std::vector<wire::ReportRow> rows;
    dds::put_report(rows, page.more(), quilo);
    page.rows().executions(rows);
    body.history(page);
  });
  EXPECT_EQ(desk.got().body, R"({"v":1,"executions":[)" + at_half_past + "]}");
}

// § Security: an address may ask the API 20 times a second, 40 at once.
TEST(ApiWeb, AnAddressThatAsksTooFastIsToldToWait) {
  Desk desk;
  for (int i = 0; i < 40; ++i) {
    desk.send(get("/api/v1/trades", "symbol=QUILO"));
    EXPECT_FALSE(desk.answer.has_value()) << "asked of the data service";
  }
  desk.send(get("/api/v1/trades", "symbol=QUILO"));
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
  EXPECT_EQ(desk.got().headers.front(), (std::pair<std::string, std::string>{"Retry-After", "1"}));
  EXPECT_EQ(desk.asked.size(), 40U);
  // Another address is not held to it, and a second later this one may ask twenty more.
  ApiRequest other = get("/api/v1/trades", "symbol=QUILO");
  other.address = "203.0.113.9";
  desk.send(other);
  EXPECT_FALSE(desk.answer.has_value());
  desk.now += kSecond;
  for (int i = 0; i < 20; ++i) {
    desk.send(get("/api/v1/trades", "symbol=QUILO"));
    EXPECT_FALSE(desk.answer.has_value());
  }
  desk.send(get("/api/v1/trades", "symbol=QUILO"));
  EXPECT_EQ(desk.got().status, "429 Too Many Requests");
}

TEST(ApiWeb, AQuerysValuesAreDecoded) {
  EXPECT_EQ(query_value("a=1&b=x%3Ay+z&c=", "b"), "x:y z");
  EXPECT_EQ(query_value("a=1&b=2", "a"), "1");
  EXPECT_EQ(query_value("a=1&b=2", "c"), std::nullopt);
  EXPECT_EQ(query_value("ab=1", "a"), std::nullopt);
  EXPECT_EQ(query_value("a=%zz%4", "a"), "%zz%4");
  EXPECT_EQ(query_value("a=1&c=", "c"), "");
}

// --- reset, and credentials (§ Web API) ---------------------------

constexpr const char* kBearer = "Bearer dse_FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK";

/// The data service's answer about a credential: valid, of `kAccount`, with `scope`.
void whose(Desk& desk, wire::TokenScope scope) {
  desk.reply(wire::RpcStatus::RPC_OK, [scope](wire::RpcReplyBody& body) {
    wire::CredentialCheckReply checked;
    checked.valid(true);
    checked.account_id(kAccount);
    checked.credential_id(kCredential);
    checked.scope(scope);
    body.credential_check(checked);
  });
}

wire::CredentialInfo credential_info(std::uint64_t id, wire::CredentialKind kind, const char* name,
                                     const char* label) {
  wire::CredentialInfo info;
  info.credential_id(id);
  info.kind(kind);
  info.identity(name);
  info.label(label);
  info.scope(wire::TokenScope::SCOPE_READ);
  info.cancel_on_disconnect(true);
  info.created_at(kHalfPast);
  return info;
}

TEST(ApiWeb, AResetIsAskedOfTheDataServiceAndAnsweredWithTheAccount) {
  Desk desk;
  const std::string cookie = desk.guest();
  desk.asked.clear();
  ApiRequest request = Desk::request("POST", "/api/v1/account/reset");
  request.cookie = cookie;
  desk.send(request);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::AccountChangeRequest& change = desk.asked[1].body().account_change();
  EXPECT_EQ(change.action(), wire::AccountAction::RESET);
  EXPECT_EQ(change.account_id(), kAccount);
  EXPECT_NE(change.request_key(), 0U);
  desk.account_made();
  desk.account_loaded();
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_THAT(desk.got().body, HasSubstr(R"("cash":"100000.00")"));
}

TEST(ApiWeb, WhatChangesTheAccountNeedsItsOwnPagesSessionOrATokenThatMayTrade) {
  Desk desk;
  const std::string cookie = desk.guest();
  desk.asked.clear();
  for (const auto& [method, path] :
       std::vector<std::pair<std::string, std::string>>{{"POST", "/api/v1/account/reset"},
                                                        {"POST", "/api/v1/credentials/fix"},
                                                        {"POST", "/api/v1/credentials/tokens"},
                                                        {"DELETE", "/api/v1/credentials/fix"},
                                                        {"DELETE", "/api/v1/credentials/tokens"}}) {
    const auto request = [&] {
      ApiRequest made = Desk::request(method, path);
      made.query = "id=41";
      return made;
    };
    // No one.
    desk.send(request());
    EXPECT_EQ(desk.got().status, "401 Unauthorized") << method << path;
    // The cookie, from another site's page, and not as JSON.
    ApiRequest forged = request();
    forged.cookie = cookie;
    forged.origin = "https://evil.example.com";
    desk.send(forged);
    EXPECT_EQ(desk.got().status, "403 Forbidden") << method << path;
    forged.origin = kOrigin;
    forged.content_type = "text/plain";
    desk.send(forged);
    EXPECT_EQ(desk.got().status, "415 Unsupported Media Type") << method << path;
    EXPECT_THAT(desk.asked, IsEmpty());
    // A token that only reads; a token has no origin to show.
    ApiRequest token = request();
    token.origin.clear();
    token.authorization = kBearer;
    desk.send(token);
    whose(desk, wire::TokenScope::SCOPE_READ);
    EXPECT_EQ(desk.got().status, "403 Forbidden") << method << path;
    EXPECT_EQ(desk.got().body, R"({"v":1,"type":"error","error":"the token may read, not trade"})");
    EXPECT_EQ(desk.asked.size(), 1U) << "nothing was changed";
    // One that trades goes on to the change.
    desk.send(token);
    whose(desk, wire::TokenScope::SCOPE_TRADE);
    EXPECT_EQ(desk.asked.size(), 3U) << method << path;
    EXPECT_FALSE(desk.answer.has_value());
    desk.asked.clear();
  }
}

TEST(ApiWeb, ACredentialIsMadeWithASecretThatIsShownOnceAndKeptNowhere) {
  Desk desk;
  const std::string cookie = desk.guest();
  desk.asked.clear();
  ApiRequest request = Desk::request("POST", "/api/v1/credentials/fix");
  request.cookie = cookie;
  request.body = R"({"label":"my bot","cancel_on_disconnect":false})";
  desk.send(request);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::CredentialChangeRequest made = desk.asked[1].body().credential_change();
  EXPECT_EQ(made.action(), wire::CredentialAction::CREATE_FIX_CREDENTIAL);
  EXPECT_EQ(made.account_id(), kAccount);
  EXPECT_STREQ(made.label().c_str(), "my bot");
  EXPECT_FALSE(made.cancel_on_disconnect());
  const std::string password = made.secret().c_str();
  EXPECT_EQ(password.size(), 43U) << "32 random bytes";
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::CredentialPage page;
    page.credentials(
        {credential_info(41, wire::CredentialKind::FIX_LOGON, "DSE-K7Q2M9XA4T", "my bot")});
    body.credentials(page);
  });
  EXPECT_EQ(desk.got().status, "201 Created");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"credential":{"id":"41","name":"DSE-K7Q2M9XA4T","label":"my bot",)"
            R"("cancel_on_disconnect":true,"created":"2026-12-02T14:30:00.000000Z"},"secret":")" +
                password + "\"}");

  // A token: `trade` unless it says `read`; another secret each time.
  request.path = "/api/v1/credentials/tokens";
  request.body = R"({"scope":"read"})";
  desk.send(request);
  desk.credential_is(true);
  const wire::CredentialChangeRequest token = desk.asked.back().body().credential_change();
  EXPECT_EQ(token.action(), wire::CredentialAction::CREATE_API_TOKEN);
  EXPECT_EQ(token.scope(), wire::TokenScope::SCOPE_READ);
  EXPECT_THAT(std::string{token.secret().c_str()}, StartsWith("dse_"));
  request.body.clear();
  desk.send(request);
  desk.credential_is(true);
  EXPECT_EQ(desk.asked.back().body().credential_change().scope(), wire::TokenScope::SCOPE_TRADE);
  EXPECT_STRNE(desk.asked.back().body().credential_change().secret().c_str(),
               token.secret().c_str());
  // The twenty-first.
  desk.reply(wire::RpcStatus::RPC_INVALID, [](wire::RpcReplyBody& body) { body.credentials({}); });
  EXPECT_EQ(desk.got().status, "409 Conflict");

  // What cannot be a credential is not asked for.
  desk.asked.clear();
  for (const std::string& body :
       {std::string{"not json"}, std::string{R"({"scope":"admin"})"},
        std::string{R"({"label":"session"})"}, std::string{R"({"label":"tab\there"})"},
        R"({"label":")" + std::string(65, 'x') + "\"}"}) {
    request.body = body;
    desk.send(request);
    EXPECT_EQ(desk.got().status, "400 Bad Request") << body;
  }
  EXPECT_THAT(desk.asked, IsEmpty());
}

TEST(ApiWeb, CredentialsAreListedByKindWithoutTheRevokedAndTheSessionsAndRevokedById) {
  Desk desk;
  const std::string cookie = desk.guest();
  desk.asked.clear();
  ApiRequest request = get("/api/v1/credentials/tokens", "", cookie);
  desk.send(request);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().credential_change().action(),
            wire::CredentialAction::LIST_CREDENTIALS);
  EXPECT_EQ(desk.asked[1].body().credential_change().credential_id(), 0U);
  // The first page: a session, a FIX credential, a token; more follow.
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::CredentialPage page;
    page.credentials(
        {credential_info(31, wire::CredentialKind::API_TOKEN, "dse_Aa1b", "session"),
         credential_info(41, wire::CredentialKind::FIX_LOGON, "DSE-K7Q2M9XA4T", "my bot"),
         credential_info(42, wire::CredentialKind::API_TOKEN, "dse_Zk3v", "notebook")});
    body.credentials(page);
  });
  EXPECT_FALSE(desk.answer.has_value());
  ASSERT_EQ(desk.asked.size(), 3U);
  EXPECT_EQ(desk.asked[2].body().credential_change().credential_id(), 42U);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::CredentialInfo revoked =
        credential_info(43, wire::CredentialKind::API_TOKEN, "dse_Qq9x", "old");
    revoked.revoked(true);
    wire::CredentialInfo used =
        credential_info(44, wire::CredentialKind::API_TOKEN, "dse_Mm2c", "");
    used.scope(wire::TokenScope::SCOPE_TRADE);
    used.last_used_at(kHalfPast + kSecond);
    wire::CredentialPage page;
    page.credentials({revoked, used});
    page.last_page(true);
    body.credentials(page);
  });
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"credentials":[{"id":"42","name":"dse_Zk3v","label":"notebook",)"
            R"("scope":"read","created":"2026-12-02T14:30:00.000000Z"},{"id":"44",)"
            R"("name":"dse_Mm2c","label":"","scope":"trade",)"
            R"("created":"2026-12-02T14:30:00.000000Z",)"
            R"("last_used":"2026-12-02T14:30:01.000000Z"}]})");
  desk.send(get("/api/v1/credentials/fix", ""));
  EXPECT_EQ(desk.got().status, "401 Unauthorized");

  // Revoked by its id, if it is one the path lists: the account's credentials are asked
  // for first, and what is not among them (another account's, the session the request
  // came with, a FIX credential under the tokens' path) is not found and nothing is revoked.
  const auto the_accounts = [&] {
    desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
      wire::CredentialPage page;
      page.credentials(
          {credential_info(31, wire::CredentialKind::API_TOKEN, "dse_Aa1b", "session"),
           credential_info(41, wire::CredentialKind::FIX_LOGON, "DSE-K7Q2M9XA4T", "my bot"),
           credential_info(42, wire::CredentialKind::API_TOKEN, "dse_Zk3v", "notebook")});
      page.last_page(true);
      body.credentials(page);
    });
  };
  ApiRequest revoke = Desk::request("DELETE", "/api/v1/credentials/tokens");
  revoke.cookie = cookie;
  revoke.query = "id=42";
  desk.asked.clear();
  desk.send(revoke);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().credential_change().action(),
            wire::CredentialAction::LIST_CREDENTIALS);
  the_accounts();
  ASSERT_EQ(desk.asked.size(), 3U);
  EXPECT_EQ(desk.asked[2].body().credential_change().action(),
            wire::CredentialAction::REVOKE_CREDENTIAL);
  EXPECT_EQ(desk.asked[2].body().credential_change().credential_id(), 42U);
  EXPECT_EQ(desk.asked[2].body().credential_change().account_id(), kAccount);
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) { body.credentials({}); });
  EXPECT_EQ(desk.got().body, R"({"v":1})");
  for (const auto& [path, id] : std::initializer_list<std::pair<const char*, const char*>>{
           {"/api/v1/credentials/tokens", "id=31"},
           {"/api/v1/credentials/tokens", "id=41"},
           {"/api/v1/credentials/tokens", "id=77"},
           {"/api/v1/credentials/fix", "id=42"},
           {"/api/v1/credentials/fix", "id=31"}}) {
    ApiRequest other = Desk::request("DELETE", path);
    other.cookie = cookie;
    other.query = id;
    desk.asked.clear();
    desk.send(other);
    desk.credential_is(true);
    the_accounts();
    EXPECT_EQ(desk.got().status, "404 Not Found") << path << "?" << id;
    EXPECT_EQ(desk.asked.size(), 2U) << "nothing was asked to be revoked: " << path << "?" << id;
  }
  // The data service has the last word (it was revoked meanwhile).
  desk.send(revoke);
  desk.credential_is(true);
  the_accounts();
  desk.reply(wire::RpcStatus::RPC_NOT_FOUND,
             [](wire::RpcReplyBody& body) { body.credentials({}); });
  EXPECT_EQ(desk.got().status, "404 Not Found");
  for (const char* query : {"", "id=", "id=0", "id=forty"}) {
    revoke.query = query;
    desk.send(revoke);
    EXPECT_EQ(desk.got().status, "400 Bad Request") << query;
  }
  // And the methods a path has are said.
  desk.send(Desk::request("PUT", "/api/v1/credentials/fix"));
  EXPECT_EQ(desk.got().status, "405 Method Not Allowed");
  EXPECT_EQ(desk.got().headers.front().second, "GET, POST, DELETE");
}

// --- sign-in with GitHub (§ Web API) -----------------------------------------------------

/// GitHub, as the test answers for it: the requests it was sent, each answered when the
/// test says.
struct Github : Fetch {
  void fetch(FetchRequest request, FetchDone done) override {
    asked.push_back(std::move(request));
    waiting.push_back(std::move(done));
  }
  /// Answers the request that has waited longest.
  void answer(int status, std::string body) {
    ASSERT_FALSE(waiting.empty());
    const FetchDone done = std::move(waiting.front());
    waiting.erase(waiting.begin());
    done(FetchResult{.status = status, .body = std::move(body)});
  }
  void fail() {
    ASSERT_FALSE(waiting.empty());
    const FetchDone done = std::move(waiting.front());
    waiting.erase(waiting.begin());
    done(std::unexpected(std::string{"github.example.com: no answer in time"}));
  }

  std::vector<FetchRequest> asked;
  std::vector<FetchDone> waiting;
};

/// The web API with a GitHub OAuth app, and what the browser of one person keeps.
struct SignIn {
  SignIn()
      : api({.session_secret = std::string{kSecret},
             .allowed_origins = {std::string{kOrigin}},
             .github_client_id = "FAKECLIENTID",
             .github_client_secret = "FAKECLIENTSECRET",
             .github_url = "https://github.example.com",
             .github_api_url = "https://api.github.example.com"},
            desk, &github) {}

  void send(const ApiRequest& request) {
    answer.reset();
    api.handle(request, [this](ApiResponse response) { answer = std::move(response); }, now);
  }
  [[nodiscard]] const ApiResponse& got() const {
    static const ApiResponse kNone{.status = "no answer", .body = {}, .headers = {}};
    EXPECT_TRUE(answer.has_value());
    return answer ? *answer : kNone;
  }
  /// The value of the answer's header `name`; of `Set-Cookie`, the one that sets `cookie`.
  [[nodiscard]] std::string header(std::string_view name, std::string_view cookie = {}) const {
    for (const auto& [header_name, value] : got().headers) {
      if (header_name == name && value.starts_with(cookie)) {
        return value;
      }
    }
    return {};
  }
  /// A member of a URL's query or of a form body.
  [[nodiscard]] static std::string member(std::string_view text, std::string_view name) {
    const auto query = text.find('?');
    return query_value(query == std::string_view::npos ? text : text.substr(query + 1), name)
        .value_or("");
  }

  /// The browser is sent to GitHub. Returns the `state` it was sent with, and keeps the cookie.
  std::string start() {
    send(get("/api/v1/auth/github", ""));
    EXPECT_EQ(got().status, "302 Found");
    const std::string set = header("Set-Cookie", "dse_oauth=");
    oauth_cookie = set.substr(0, set.find(';'));
    return member(header("Location"), "state");
  }
  /// GitHub sends the browser back; GitHub is then asked for the token and the user.
  void come_back(const std::string& state, const std::string& cookies) {
    send(get("/api/v1/auth/github/callback", "code=FAKECODE&state=" + state, cookies));
  }
  void github_says(std::uint64_t id, const std::string& login) {
    github.answer(200,
                  R"({"access_token":"gho_FAKEACCESSTOKEN","token_type":"bearer","scope":""})");
    github.answer(200, R"({"login":")" + login + R"(","id":)" + std::to_string(id) +
                           R"(,"avatar_url":"https://avatars.example.com/u/1","name":"Mona"})");
  }
  /// The data service's answer to the question asked last.
  void reply(wire::RpcStatus status, const std::function<void(wire::RpcReplyBody&)>& fill) {
    wire::ServiceReply reply;
    reply.correlation_id(desk.last);
    reply.status(status);
    fill(reply.body());
    EXPECT_TRUE(api.on_reply(reply, now));
  }
  void account_is(std::uint64_t account_id, bool existed = false) {
    reply(wire::RpcStatus::RPC_OK, [&](wire::RpcReplyBody& body) {
      wire::AccountChangeReply made;
      made.account_id(account_id);
      made.existed(existed);
      body.account_change(made);
    });
  }
  void kept() {
    reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) { body.credentials({}); });
  }
  void credential_of(std::uint64_t account_id, std::uint64_t credential_id = kCredential) {
    reply(wire::RpcStatus::RPC_OK, [&](wire::RpcReplyBody& body) {
      wire::CredentialCheckReply checked;
      checked.valid(true);
      checked.account_id(account_id);
      checked.credential_id(credential_id);
      checked.scope(wire::TokenScope::SCOPE_TRADE);
      body.credential_check(checked);
    });
  }
  void account_of_kind(std::uint64_t account_id, wire::AccountKind kind) {
    reply(wire::RpcStatus::RPC_OK, [&](wire::RpcReplyBody& body) {
      wire::AccountPage page;
      page.account_id(account_id);
      page.kind(kind);
      page.display_name(kind == wire::AccountKind::GUEST ? "swift-otter-4821" : "octocat");
      page.cash(1'000'000'000);
      page.last_page(true);
      body.account(page);
    });
  }

  struct Asked : fix::Asker {
    std::uint64_t ask(wire::ServiceRequest request) override {
      asked.push_back(std::move(request));
      return last = 500 + asked.size();
    }
    std::vector<wire::ServiceRequest> asked;
    std::uint64_t last = 0;
  };

  Asked desk;
  Github github;
  std::optional<ApiResponse> answer;
  std::string oauth_cookie;
  std::int64_t now = 1'800'000'000 * kSecond;
  WebApi api;
};

constexpr std::uint64_t kGuest = 1'000'007;
constexpr std::uint64_t kOctocat = 1'000'900;

TEST(ApiWeb, SignInWithGitHubSendsTheBrowserThereWithAStateAndAPkceChallenge) {
  SignIn page;
  const std::string state = page.start();
  const std::string location = page.header("Location");
  EXPECT_THAT(location, StartsWith("https://github.example.com/login/oauth/authorize?"));
  EXPECT_EQ(SignIn::member(location, "client_id"), "FAKECLIENTID");
  EXPECT_EQ(SignIn::member(location, "redirect_uri"),
            "https://exchange.example.com/api/v1/auth/github/callback");
  EXPECT_EQ(SignIn::member(location, "code_challenge_method"), "S256");
  EXPECT_EQ(state.size(), 22U) << "16 random bytes";
  EXPECT_EQ(SignIn::member(location, "code_challenge").size(), 43U) << "a SHA-256";
  EXPECT_THAT(location, ::testing::Not(HasSubstr("scope="))) << "nothing beyond the public profile";
  EXPECT_THAT(location, ::testing::Not(HasSubstr("FAKECLIENTSECRET")));
  // What only this browser has: the state and the verifier, signed, for ten minutes.
  const std::string set = page.header("Set-Cookie");
  EXPECT_THAT(set, StartsWith("dse_oauth=" + state + "."));
  EXPECT_THAT(set, HasSubstr("; Path=/api/v1/auth; HttpOnly; Secure; SameSite=Lax; Max-Age=600"));
  // The next one is sent with another.
  EXPECT_NE(page.start(), state);

  // Without an OAuth app there is no sign-in.
  Desk plain;
  plain.send(get("/api/v1/auth/github", ""));
  EXPECT_EQ(plain.got().status, "404 Not Found");
  plain.send(get("/api/v1/auth/github/callback", "code=x&state=y"));
  EXPECT_EQ(plain.got().status, "404 Not Found");
}

TEST(ApiWeb, TheCodeIsExchangedWithTheVerifierAndWhoSignedInGetsAnAccountAndASession) {
  SignIn page;
  const std::string state = page.start();
  const std::string challenge = SignIn::member(page.header("Location"), "code_challenge");
  page.come_back(state, page.oauth_cookie);
  EXPECT_FALSE(page.answer.has_value());
  ASSERT_EQ(page.github.asked.size(), 1U);
  const FetchRequest& exchange = page.github.asked[0];
  EXPECT_EQ(exchange.method, "POST");
  EXPECT_EQ(exchange.url, "https://github.example.com/login/oauth/access_token");
  EXPECT_EQ(SignIn::member(exchange.body, "client_id"), "FAKECLIENTID");
  EXPECT_EQ(SignIn::member(exchange.body, "client_secret"), "FAKECLIENTSECRET");
  EXPECT_EQ(SignIn::member(exchange.body, "code"), "FAKECODE");
  EXPECT_EQ(SignIn::member(exchange.body, "redirect_uri"),
            "https://exchange.example.com/api/v1/auth/github/callback");
  // The verifier is the one whose SHA-256 the browser carried to GitHub (RFC 7636).
  const std::string verifier = SignIn::member(exchange.body, "code_verifier");
  EXPECT_EQ(verifier.size(), 43U);
  EXPECT_THAT(page.oauth_cookie, HasSubstr("." + verifier + "."));
  EXPECT_NE(verifier, challenge);

  page.github_says(583231, "octocat");
  ASSERT_EQ(page.github.asked.size(), 2U);
  EXPECT_EQ(page.github.asked[1].url, "https://api.github.example.com/user");
  EXPECT_EQ(page.github.asked[1].headers[1],
            (std::pair<std::string, std::string>{"Authorization", "Bearer gho_FAKEACCESSTOKEN"}));
  // No guest here: the data service is asked for the GitHub user's account, or a new one.
  ASSERT_EQ(page.desk.asked.size(), 1U);
  const wire::AccountChangeRequest& change = page.desk.asked[0].body().account_change();
  EXPECT_EQ(change.action(), wire::AccountAction::SIGN_IN_GITHUB);
  EXPECT_EQ(change.github_id(), 583231U);
  EXPECT_STREQ(change.github_login().c_str(), "octocat");
  EXPECT_EQ(change.account_id(), 0U);
  page.account_is(kOctocat);
  ASSERT_EQ(page.desk.asked.size(), 2U);
  EXPECT_EQ(page.desk.asked[1].body().credential_change().account_id(), kOctocat);
  page.kept();
  // Back to the terminal, with a session and without what the sign-in kept.
  EXPECT_EQ(page.got().status, "302 Found");
  EXPECT_EQ(page.header("Location"), "/?auth=github");
  EXPECT_THAT(page.header("Set-Cookie", "dse_session="), HasSubstr("Max-Age=7776000"));
  EXPECT_THAT(page.header("Set-Cookie", "dse_oauth="), StartsWith("dse_oauth=; "));
  EXPECT_THAT(page.header("Set-Cookie", "dse_guest="), StartsWith("dse_guest=; "));
  EXPECT_THAT(page.got().body, ::testing::Not(HasSubstr("gho_")));
}

TEST(ApiWeb, ACallbackThatIsNotThisBrowsersSignInIsRefusedAndGitHubIsNotAsked) {
  SignIn page;
  const std::string state = page.start();
  SignIn other;
  const std::string others_state = other.start();
  const auto refused = [&](const std::string& query, const std::string& cookies) {
    page.send(get("/api/v1/auth/github/callback", query, cookies));
    EXPECT_EQ(page.got().status, "302 Found") << query;
    EXPECT_EQ(page.header("Location"), "/?auth=failed") << query;
    EXPECT_THAT(page.header("Set-Cookie", "dse_oauth="), StartsWith("dse_oauth=; ")) << query;
  };
  // No state, another's, one made up; no code; no cookie, one with a changed verifier, and
  // one that another secret signed.
  refused("code=FAKECODE", page.oauth_cookie);
  refused("code=FAKECODE&state=" + others_state, page.oauth_cookie);
  refused("code=FAKECODE&state=AAAAAAAAAAAAAAAAAAAAAA", page.oauth_cookie);
  refused("state=" + state, page.oauth_cookie);
  refused("code=&state=" + state, page.oauth_cookie);
  refused("code=FAKECODE&state=" + state, "");
  std::string changed = page.oauth_cookie;
  changed[changed.find('.') + 3] = changed[changed.find('.') + 3] == 'A' ? 'B' : 'A';
  refused("code=FAKECODE&state=" + state, changed);
  refused("code=FAKECODE&state=" + state,
          "dse_oauth=" + state + ".FAKEVERIFIERFAKEVERIFIERFAKEVERIFIERFAKEVER.AAAA");
  EXPECT_THAT(page.github.asked, IsEmpty());
  EXPECT_THAT(page.desk.asked, IsEmpty());
}

TEST(ApiWeb, WhenGitHubRefusesOrIsNotThereTheSignInFailsAndNoAccountIsMade) {
  for (int way = 0; way < 6; ++way) {
    SignIn page;
    page.come_back(page.start(), page.oauth_cookie);
    switch (way) {
      case 0:
        page.github.fail();
        break;
      case 1:  // GitHub's own way of refusing a code: 200, with an error.
        page.github.answer(200, R"({"error":"bad_verification_code"})");
        break;
      case 2:
        page.github.answer(500, "oops");
        break;
      case 3:
        page.github.answer(200, R"({"access_token":"gho_FAKE"})");
        page.github.answer(401, R"({"message":"Bad credentials"})");
        break;
      case 4:  // a login that could not be one
        page.github.answer(200, R"({"access_token":"gho_FAKE"})");
        page.github.answer(200, R"({"login":"<script>","id":7})");
        break;
      default:
        page.github.answer(200, R"({"access_token":"gho_FAKE"})");
        page.github.answer(200, R"({"login":"octocat"})");
        break;
    }
    EXPECT_EQ(page.header("Location"), "/?auth=failed") << way;
    EXPECT_THAT(page.desk.asked, IsEmpty()) << way;
  }
}

TEST(ApiWeb, AGuestThatSignsInIsMadeTheGitHubUsersAccountWhenTheyHaveNone) {
  SignIn page;
  const std::string session = "dse_session=" + sign_session("dse_FAKEGUESTTOKEN", kSecret);
  page.come_back(page.start(), page.oauth_cookie + "; " + session);
  page.github_says(583231, "octocat");
  // Whose the session is, and that it is a guest's.
  ASSERT_EQ(page.desk.asked.size(), 1U);
  EXPECT_STREQ(page.desk.asked[0].body().credential_check().secret().c_str(), "dse_FAKEGUESTTOKEN");
  page.credential_of(kGuest);
  page.account_of_kind(kGuest, wire::AccountKind::GUEST);
  ASSERT_EQ(page.desk.asked.size(), 3U);
  EXPECT_EQ(page.desk.asked[2].body().account_change().account_id(), kGuest);
  // The data service made the guest theirs: nothing to merge.
  page.account_is(kGuest);
  page.kept();
  EXPECT_EQ(page.header("Location"), "/?auth=github");
  EXPECT_THAT(page.header("Set-Cookie", "dse_guest="), StartsWith("dse_guest=; "));

  // A session that is a GitHub account's already is no guest to bring along.
  SignIn again;
  again.come_back(again.start(), again.oauth_cookie + "; " + session);
  again.github_says(583231, "octocat");
  again.credential_of(kOctocat);
  again.account_of_kind(kOctocat, wire::AccountKind::GITHUB);
  EXPECT_EQ(again.desk.asked.back().body().account_change().account_id(), 0U);
}

TEST(ApiWeb, AGuestThatSignsInToAnAccountThatWasThereIsKeptUntilItIsSaidWhatBecomesOfIt) {
  SignIn page;
  const std::string guest_value = sign_session("dse_FAKEGUESTTOKEN", kSecret);
  page.come_back(page.start(), page.oauth_cookie + "; dse_session=" + guest_value);
  page.github_says(583231, "octocat");
  page.credential_of(kGuest);
  page.account_of_kind(kGuest, wire::AccountKind::GUEST);
  page.account_is(kOctocat, true);
  page.kept();
  EXPECT_EQ(page.header("Location"), "/?auth=merge");
  const std::string session = page.header("Set-Cookie", "dse_session=");
  const std::string guest = page.header("Set-Cookie", "dse_guest=");
  EXPECT_THAT(guest, StartsWith("dse_guest=" + guest_value + "; Path=/api/v1/auth; HttpOnly"));
  EXPECT_THAT(guest, HasSubstr("Max-Age=3600"));
  EXPECT_THAT(session, ::testing::Not(HasSubstr(guest_value)));

  // The choice: the GitHub account has what both had.
  page.desk.asked.clear();
  ApiRequest merge = Desk::request("POST", "/api/v1/auth/merge");
  merge.cookie = session.substr(0, session.find(';')) + "; " + guest.substr(0, guest.find(';'));
  merge.body = R"({"keep":"both"})";
  page.send(merge);
  page.credential_of(kOctocat);
  page.credential_of(kGuest, 77);
  ASSERT_EQ(page.desk.asked.size(), 3U);
  const wire::AccountChangeRequest& change = page.desk.asked[2].body().account_change();
  EXPECT_EQ(change.action(), wire::AccountAction::MERGE);
  EXPECT_EQ(change.account_id(), kGuest);
  EXPECT_EQ(change.other_account_id(), kOctocat);
  EXPECT_EQ(change.keep(), wire::MergeKeep::KEEP_BOTH);
  page.account_is(kOctocat);
  // The guest's session is revoked, and the account that goes on is answered with.
  ASSERT_EQ(page.desk.asked.size(), 5U);
  EXPECT_EQ(page.desk.asked[3].body().credential_change().action(),
            wire::CredentialAction::REVOKE_CREDENTIAL);
  EXPECT_EQ(page.desk.asked[3].body().credential_change().credential_id(), 77U);
  EXPECT_EQ(page.desk.asked[4].body().account_load().account_id(), kOctocat);
  page.account_of_kind(kOctocat, wire::AccountKind::GITHUB);
  EXPECT_EQ(page.got().status, "200 OK");
  EXPECT_THAT(page.got().body, HasSubstr(R"("name":"octocat","kind":"github")"));
  EXPECT_THAT(page.header("Set-Cookie", "dse_guest="), StartsWith("dse_guest=; "));
}

TEST(ApiWeb, AMergeSaysWhatIsKeptAndNeedsBothSessionsFromTheExchangesOwnPage) {
  SignIn page;
  const std::string session = "dse_session=" + sign_session("dse_FAKEGITHUBTOKEN", kSecret);
  const std::string guest = "dse_guest=" + sign_session("dse_FAKEGUESTTOKEN", kSecret);
  ApiRequest merge = Desk::request("POST", "/api/v1/auth/merge");
  merge.cookie = session + "; " + guest;
  for (const auto& [keep, wanted] : std::vector<std::pair<std::string, wire::MergeKeep>>{
           {"guest", wire::MergeKeep::KEEP_GUEST}, {"github", wire::MergeKeep::KEEP_GITHUB}}) {
    merge.body = R"({"keep":")" + keep + "\"}";
    page.send(merge);
    page.credential_of(kOctocat);
    page.credential_of(kGuest);
    EXPECT_EQ(page.desk.asked.back().body().account_change().keep(), wanted);
  }
  page.desk.asked.clear();
  for (const char* body : {"", "{}", R"({"keep":"neither"})", R"({"keep":1})"}) {
    merge.body = body;
    page.send(merge);
    EXPECT_EQ(page.got().status, "400 Bad Request") << body;
  }
  merge.body = R"({"keep":"both"})";
  merge.cookie = guest;
  page.send(merge);
  EXPECT_EQ(page.got().status, "401 Unauthorized");
  merge.cookie = session;
  page.send(merge);
  EXPECT_EQ(page.got().status, "409 Conflict");
  EXPECT_EQ(page.got().body, R"({"v":1,"type":"error","error":"nothing to merge"})");
  merge.cookie = session + "; dse_guest=dse_FAKEGUESTTOKEN.AAAA";
  page.send(merge);
  EXPECT_EQ(page.got().status, "409 Conflict") << "a guest cookie that was made up";
  merge.cookie = session + "; " + guest;
  merge.origin = "https://evil.example.com";
  page.send(merge);
  EXPECT_EQ(page.got().status, "403 Forbidden");
  EXPECT_THAT(page.desk.asked, IsEmpty());
  // A guest that the data service will not merge (it is one no more): nothing to merge.
  merge.origin = kOrigin;
  page.send(merge);
  page.credential_of(kOctocat);
  page.credential_of(kGuest);
  page.reply(wire::RpcStatus::RPC_INVALID,
             [](wire::RpcReplyBody& body) { body.account_change({}); });
  EXPECT_EQ(page.got().status, "409 Conflict");
}

// --- Turnstile on guest creation (§ Security) ---------------------------------------------

TEST(ApiWeb, WithTurnstileAGuestIsMadeOnlyForAVisitorCloudflareSaysItPassed) {
  struct Gate {
    Gate()
        : api({.session_secret = std::string{kSecret},
               .allowed_origins = {std::string{kOrigin}},
               .turnstile_secret = "FAKETURNSTILESECRET",
               .turnstile_url = "https://turnstile.example.com"},
              desk, &cloudflare) {}
    void guest(std::string body) {
      ApiRequest request = Desk::request("POST", "/api/v1/auth/guest");
      request.body = std::move(body);
      answer.reset();
      api.handle(request, [this](ApiResponse response) { answer = std::move(response); }, now);
    }
    /// The answer that was given; a test that reads it when none was fails here.
    [[nodiscard]] const ApiResponse& got() const {
      static const ApiResponse kNone{.status = "no answer", .body = {}, .headers = {}};
      EXPECT_TRUE(answer.has_value());
      return answer ? *answer : kNone;
    }
    SignIn::Asked desk;
    Github cloudflare;
    std::optional<ApiResponse> answer;
    std::int64_t now = 1'800'000'000 * kSecond;
    WebApi api;
  };
  Gate gate;
  // Without a token Cloudflare is not asked, and nobody is made.
  for (const char* body : {"", "{}", R"({"turnstile":""})", R"({"turnstile":7})", "nonsense"}) {
    gate.guest(body);
    EXPECT_EQ(gate.got().status, "403 Forbidden") << body;
    EXPECT_EQ(gate.got().body, R"({"v":1,"type":"error","error":"verification needed"})");
  }
  EXPECT_THAT(gate.cloudflare.asked, IsEmpty());

  gate.guest(R"({"turnstile":"FAKE.TOKEN+of/the widget"})");
  EXPECT_FALSE(gate.answer.has_value());
  ASSERT_EQ(gate.cloudflare.asked.size(), 1U);
  const FetchRequest& verify = gate.cloudflare.asked[0];
  EXPECT_EQ(verify.method, "POST");
  EXPECT_EQ(verify.url, "https://turnstile.example.com/turnstile/v0/siteverify");
  EXPECT_EQ(verify.body,
            "secret=FAKETURNSTILESECRET&response=FAKE.TOKEN%2Bof%2Fthe%20widget"
            "&remoteip=198.51.100.7");
  // Cloudflare says no.
  gate.cloudflare.answer(200, R"({"success":false,"error-codes":["invalid-input-response"]})");
  EXPECT_EQ(gate.got().status, "403 Forbidden");
  EXPECT_EQ(gate.got().body, R"({"v":1,"type":"error","error":"verification failed"})");
  EXPECT_THAT(gate.desk.asked, IsEmpty());
  // Cloudflare cannot be asked: nobody is let in on that account.
  gate.guest(R"({"turnstile":"FAKETOKEN"})");
  gate.cloudflare.fail();
  EXPECT_EQ(gate.got().status, "503 Service Unavailable");
  gate.guest(R"({"turnstile":"FAKETOKEN"})");
  gate.cloudflare.answer(500, "oops");
  EXPECT_EQ(gate.got().status, "503 Service Unavailable");
  EXPECT_THAT(gate.desk.asked, IsEmpty());
  // Cloudflare says yes: the guest is made as without it.
  gate.guest(R"({"turnstile":"FAKETOKEN"})");
  gate.cloudflare.answer(200, R"({"success":true,"hostname":"exchange.example.com"})");
  ASSERT_EQ(gate.desk.asked.size(), 1U);
  EXPECT_EQ(gate.desk.asked[0].body().account_change().action(), wire::AccountAction::CREATE_GUEST);
}

// --- the account's settings, and what a reset does first (§ Market rules and § Data service) -------------

TEST(ApiWeb, TheAccountsSelfTradeSettingIsChangedByItsOwnerAndSaidWithTheAccount) {
  Desk desk;
  const std::string cookie = desk.guest();
  desk.asked.clear();
  ApiRequest request = Desk::request("PATCH", "/api/v1/account/settings");
  request.cookie = cookie;
  request.body = R"({"self_trade":"decrement_and_cancel"})";
  desk.send(request);
  desk.credential_is(true);
  ASSERT_EQ(desk.asked.size(), 2U);
  const wire::AccountChangeRequest& change = desk.asked[1].body().account_change();
  EXPECT_EQ(change.action(), wire::AccountAction::SET_SELF_TRADE_PREVENTION);
  EXPECT_EQ(change.account_id(), kAccount);
  EXPECT_EQ(change.self_trade_prevention(), wire::SelfTradePrevention::DECREMENT_AND_CANCEL);
  desk.account_made();
  // The account as it is now, a GitHub user's here: with the setting, and their picture.
  desk.reply(wire::RpcStatus::RPC_OK, [](wire::RpcReplyBody& body) {
    wire::AccountPage page;
    page.account_id(kAccount);
    page.kind(wire::AccountKind::GITHUB);
    page.display_name("octocat");
    page.github_id(583231);
    page.self_trade_prevention(wire::SelfTradePrevention::DECREMENT_AND_CANCEL);
    page.cash(1'000'000'000);
    page.last_page(true);
    body.account(page);
  });
  EXPECT_EQ(desk.got().status, "200 OK");
  EXPECT_EQ(desk.got().body,
            R"({"v":1,"account":{"id":"1000007","name":"octocat","kind":"github",)"
            R"("avatar":"https://avatars.githubusercontent.com/u/583231?v=4"},)"
            R"("cash":"100000.00","positions":[],"self_trade":"decrement_and_cancel"})");

  // "The account's own" is no setting; nor is a mode there is not, or nothing.
  desk.asked.clear();
  for (const char* body : {R"({"self_trade":"account"})", R"({"self_trade":"sometimes"})", "{}", "",
                           R"({"self_trade":2})"}) {
    request.body = body;
    desk.send(request);
    EXPECT_EQ(desk.got().status, "400 Bad Request") << body;
  }
  EXPECT_THAT(desk.asked, IsEmpty());
  // And it is the owner's to change: not another site's page, not a token that reads.
  request.body = R"({"self_trade":"cancel_both"})";
  request.origin = "https://evil.example.com";
  desk.send(request);
  EXPECT_EQ(desk.got().status, "403 Forbidden");
  request.cookie.clear();
  request.origin.clear();
  request.authorization = kBearer;
  desk.send(request);
  whose(desk, wire::TokenScope::SCOPE_READ);
  EXPECT_EQ(desk.got().status, "403 Forbidden");
}

/// Stands in for the gateway's sessions: the accounts it was asked to sweep, each answered
/// when the test says.
struct Sweeps : OrderSweep {
  void cancel_all(std::uint64_t account_id, std::function<void(bool)> done) override {
    accounts.push_back(account_id);
    waiting.push_back(std::move(done));
  }
  std::vector<std::uint64_t> accounts;
  std::vector<std::function<void(bool)>> waiting;
};

TEST(ApiWeb, AResetCancelsTheAccountsOpenOrdersBeforeItAsksForTheReset) {
  SignIn::Asked desk;
  Sweeps sweeps;
  WebApi api({.session_secret = std::string{kSecret}, .allowed_origins = {std::string{kOrigin}}},
             desk, nullptr, &sweeps);
  const std::int64_t now = 1'800'000'000 * kSecond;
  std::optional<ApiResponse> answer;
  const auto reset = [&] {
    ApiRequest request = Desk::request("POST", "/api/v1/account/reset");
    request.origin.clear();
    request.authorization = kBearer;
    answer.reset();
    api.handle(request, [&](ApiResponse response) { answer = std::move(response); }, now);
    // Whose the token is.
    wire::ServiceReply reply;
    reply.correlation_id(desk.last);
    wire::CredentialCheckReply checked;
    checked.valid(true);
    checked.account_id(kAccount);
    checked.scope(wire::TokenScope::SCOPE_TRADE);
    reply.body().credential_check(checked);
    EXPECT_TRUE(api.on_reply(reply, now));
  };
  reset();
  // The orders first: the data service is not asked for the reset until they are gone.
  ASSERT_EQ(sweeps.accounts, std::vector<std::uint64_t>{kAccount});
  ASSERT_EQ(desk.asked.size(), 1U);
  EXPECT_FALSE(answer.has_value());
  sweeps.waiting[0](true);
  ASSERT_EQ(desk.asked.size(), 2U);
  EXPECT_EQ(desk.asked[1].body().account_change().action(), wire::AccountAction::RESET);
  EXPECT_EQ(desk.asked[1].body().account_change().account_id(), kAccount);

  // Orders that could not be cancelled: no reset, and the owner is told to try again.
  reset();
  sweeps.waiting[1](false);
  ASSERT_TRUE(answer.has_value());
  EXPECT_EQ(answer.value_or(ApiResponse{}).status, "503 Service Unavailable");
  EXPECT_EQ(desk.asked.size(), 3U) << "only whose the token is was asked";
}

}  // namespace
}  // namespace dse::gateway::api

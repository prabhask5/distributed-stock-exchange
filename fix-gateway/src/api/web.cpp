#include "dse/gateway/api/web.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <deque>
#include <functional>
#include <map>
#include <unordered_map>
#include <utility>

#include "dse/common/log.hpp"
#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/rate_limit.hpp"
#include "dse/gateway/source_address.hpp"

namespace dse::gateway::api {

/// What GitHub answers a code with, and what it says of who signed in: the
/// members that are read. Not in the unnamed namespace: glaze reflects on
/// types that have linkage.
namespace detail {
struct TokenAnswer {
  std::optional<std::string> access_token;
};
struct GithubUser {
  std::uint64_t id = 0;
  std::string login;
};
/// What Turnstile says of a token.
struct TurnstileAnswer {
  bool success = false;
};
}  // namespace detail

namespace {

using detail::GithubUser;
using detail::TokenAnswer;

constexpr std::string_view kTokenPrefix = "dse_";
constexpr std::int64_t kHour = 3'600'000'000'000;
/// The label of the API token that a session is.
constexpr std::string_view kSessionLabel = "session";

/// Bytes as URL-safe base64 without padding.
[[nodiscard]] std::string base64(std::span<const unsigned char> bytes) {
  std::string text(
      sodium_base64_ENCODED_LEN(bytes.size(), sodium_base64_VARIANT_URLSAFE_NO_PADDING), '\0');
  sodium_bin2base64(text.data(), text.size(), bytes.data(), bytes.size(),
                    sodium_base64_VARIANT_URLSAFE_NO_PADDING);
  text.resize(text.find('\0'));
  return text;
}

[[nodiscard]] std::string mac_of(std::string_view token, std::string_view secret) {
  // The key of the HMAC is the secret's hash, whatever its length.
  std::array<unsigned char, crypto_auth_hmacsha256_KEYBYTES> key{};
  // NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast): libsodium takes bytes
  crypto_hash_sha256(key.data(), reinterpret_cast<const unsigned char*>(secret.data()),
                     secret.size());
  std::array<unsigned char, crypto_auth_hmacsha256_BYTES> mac{};
  crypto_auth_hmacsha256(mac.data(), reinterpret_cast<const unsigned char*>(token.data()),
                         token.size(), key.data());
  // NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast)
  return base64(mac);
}

[[nodiscard]] ApiResponse error(std::string_view status, std::string_view text) {
  return {.status = std::string{status},
          .body = std::string{R"({"v":1,"type":"error","error":")"} + std::string{text} + "\"}",
          .headers = {}};
}

[[nodiscard]] std::string_view kind_text(wire::AccountKind kind) {
  switch (kind) {
    case wire::AccountKind::GUEST:
      return "guest";
    case wire::AccountKind::GITHUB:
      return "github";
    case wire::AccountKind::BOT:
      return "bot";
  }
  return "guest";
}

[[nodiscard]] SelfTrade self_trade_of(wire::SelfTradePrevention mode) {
  switch (mode) {
    case wire::SelfTradePrevention::CANCEL_OLDEST:
      return SelfTrade::cancel_oldest;
    case wire::SelfTradePrevention::CANCEL_BOTH:
      return SelfTrade::cancel_both;
    case wire::SelfTradePrevention::DECREMENT_AND_CANCEL:
      return SelfTrade::decrement_and_cancel;
    case wire::SelfTradePrevention::ACCOUNT_DEFAULT:
    case wire::SelfTradePrevention::CANCEL_NEWEST:
      break;
  }
  // What the engine does for an account that has chosen nothing.
  return SelfTrade::cancel_newest;
}

[[nodiscard]] wire::SelfTradePrevention self_trade_to_wire(SelfTrade mode) {
  switch (mode) {
    case SelfTrade::cancel_oldest:
      return wire::SelfTradePrevention::CANCEL_OLDEST;
    case SelfTrade::cancel_both:
      return wire::SelfTradePrevention::CANCEL_BOTH;
    case SelfTrade::decrement_and_cancel:
      return wire::SelfTradePrevention::DECREMENT_AND_CANCEL;
    case SelfTrade::account:
    case SelfTrade::cancel_newest:
      break;
  }
  return wire::SelfTradePrevention::CANCEL_NEWEST;
}

/// `Set-Cookie` for a cookie of the sign-in's own, which only its endpoints are sent.
[[nodiscard]] std::string auth_cookie(std::string_view name, std::string_view value,
                                      std::int64_t seconds) {
  return std::string{name} + "=" + std::string{value} +
         "; Path=/api/v1/auth; HttpOnly; Secure; SameSite=Lax; Max-Age=" + std::to_string(seconds);
}

/// `bytes` random bytes as text a URL takes as it is.
[[nodiscard]] std::string random_text(std::size_t bytes) {
  std::array<unsigned char, 32> random{};
  bytes = std::min(bytes, random.size());
  randombytes_buf(random.data(), bytes);
  return base64(std::span{random}.first(bytes));
}

/// PKCE (RFC 7636), method S256: the SHA-256 of the verifier.
[[nodiscard]] std::string challenge_of(std::string_view verifier) {
  std::array<unsigned char, crypto_hash_sha256_BYTES> hash{};
  // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
  crypto_hash_sha256(hash.data(), reinterpret_cast<const unsigned char*>(verifier.data()),
                     verifier.size());
  return base64(hash);
}

/// `text` with its HMAC under the secret, and the text of such a value that the secret signed.
[[nodiscard]] std::string signed_text(std::string_view text, std::string_view secret) {
  return std::string{text} + "." + mac_of(text, secret);
}
[[nodiscard]] std::optional<std::string> verified_text(std::string_view value,
                                                       std::string_view secret) {
  const auto dot = value.rfind('.');
  if (dot == std::string_view::npos) {
    return std::nullopt;
  }
  const std::string expected = mac_of(value.substr(0, dot), secret);
  const std::string_view given = value.substr(dot + 1);
  if (given.size() != expected.size() ||
      sodium_memcmp(given.data(), expected.data(), expected.size()) != 0) {
    return std::nullopt;
  }
  return std::string{value.substr(0, dot)};
}

/// A redirect of the browser, with `headers` besides.
[[nodiscard]] ApiResponse redirect(std::string location,
                                   std::vector<std::pair<std::string, std::string>> headers) {
  headers.emplace_back("Location", std::move(location));
  return {.status = "302 Found", .body = R"({"v":1})", .headers = std::move(headers)};
}

/// A GitHub login: 1 to 39 letters, digits and hyphens.
[[nodiscard]] bool is_login(std::string_view login) {
  constexpr std::size_t kLongest = 39;
  return !login.empty() && login.size() <= kLongest && std::ranges::all_of(login, [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

/// Whether the page a request came from was itself sent without TLS. A browser does not keep a
/// `Secure` cookie for such a page (Safari not even for `localhost`): its account would be gone
/// with the next page.
[[nodiscard]] bool from_plain_page(const ApiRequest& request) {
  return request.origin.starts_with("http://");
}

/// `Set-Cookie` for the session, or to take it away.
[[nodiscard]] std::string set_cookie(std::string_view value, std::int64_t seconds,
                                     bool plain = false) {
  return std::string{kSessionCookie} + "=" + std::string{value} + "; Path=/; HttpOnly; " +
         (plain ? "" : "Secure; ") + "SameSite=Lax; Max-Age=" + std::to_string(seconds);
}

}  // namespace

std::string new_session_token() {
  std::array<unsigned char, 32> random{};
  randombytes_buf(random.data(), random.size());
  return std::string{kTokenPrefix} + base64(random);
}

std::string sign_session(std::string_view token, std::string_view secret) {
  return std::string{token} + "." + mac_of(token, secret);
}

std::optional<std::string> verify_session(std::string_view cookie_value, std::string_view secret) {
  const auto dot = cookie_value.rfind('.');
  if (dot == std::string_view::npos || !cookie_value.starts_with(kTokenPrefix)) {
    return std::nullopt;
  }
  const std::string_view token = cookie_value.substr(0, dot);
  const std::string_view given = cookie_value.substr(dot + 1);
  const std::string expected = mac_of(token, secret);
  // In constant time: how much of a guess was right is not to be told by how long it took.
  if (given.size() != expected.size() ||
      sodium_memcmp(given.data(), expected.data(), expected.size()) != 0) {
    return std::nullopt;
  }
  return std::string{token};
}

std::optional<std::string_view> cookie(std::string_view header, std::string_view name) {
  while (!header.empty()) {
    const auto end = header.find(';');
    std::string_view pair = header.substr(0, end);
    header = end == std::string_view::npos ? std::string_view{} : header.substr(end + 1);
    while (pair.starts_with(' ')) {
      pair.remove_prefix(1);
    }
    if (pair.size() > name.size() && pair.starts_with(name) && pair[name.size()] == '=') {
      return pair.substr(name.size() + 1);
    }
  }
  return std::nullopt;
}

std::string write(const AccountView& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const Credentials& body) { return glz::write_json(body).value_or(std::string{}); }
std::string write(const NewCredential& body) {
  return glz::write_json(body).value_or(std::string{});
}

struct WebApi::State {
  /// What is done with the data service's answer to a question, or with its absence.
  using Then = std::function<void(const wire::ServiceReply*)>;
  struct Question {
    Then then;
    std::int64_t deadline = 0;
  };

  State(WebOptions given, fix::Asker& to, Fetch* with, OrderSweep* orders)
      : options(std::move(given)),
        proxies(options.trusted_proxies),
        asker(&to),
        fetch(with),
        sweep(orders) {}

  void ask(wire::ServiceRequest request, Then then) {
    const std::uint64_t id = asker->ask(std::move(request));
    questions.emplace(id, Question{.then = std::move(then), .deadline = now + options.patience});
  }

  /// Where the request comes from: what a trusted proxy says, or the connection.
  [[nodiscard]] std::string source(const ApiRequest& request) const {
    return proxies.visitor(request.address, request.forwarded_for);
  }

  /// § Web API, CSRF: a request that changes something is JSON from an origin that is allowed.
  [[nodiscard]] std::optional<ApiResponse> forged(const ApiRequest& request) const {
    if (!request.content_type.starts_with("application/json")) {
      return error("415 Unsupported Media Type", "the body must be application/json");
    }
    if (!origin_allowed(options.allowed_origins, request.origin, request.host)) {
      return error("403 Forbidden", "origin not allowed");
    }
    return std::nullopt;
  }

  /// Counts one more guest for `key` in the hour; false when that is one too many.
  [[nodiscard]] bool may_make(std::map<std::string, std::deque<std::int64_t>, std::less<>>& made,
                              const std::string& key, std::uint32_t most) const {
    // One that has made none is not written down: a flood would fill the memory with addresses.
    const auto found = made.find(key);
    if (found == made.end()) {
      return most > 0;
    }
    std::deque<std::int64_t>& times = found->second;
    while (!times.empty() && now - times.front() >= kHour) {
      times.pop_front();
    }
    return times.size() < most;
  }

  /// The secret a request shows: a session cookie this exchange signed, or a bearer token.
  [[nodiscard]] std::optional<std::string> credential(const ApiRequest& request) const {
    constexpr std::string_view kBearer = "Bearer ";
    if (request.authorization.starts_with(kBearer)) {
      return request.authorization.substr(kBearer.size());
    }
    if (const auto value = cookie(request.cookie, kSessionCookie)) {
      return verify_session(*value, options.session_secret);
    }
    return std::nullopt;
  }

  /// Finds whose `secret` is, then goes on with the account and the credential's id.
  void identify(const std::string& secret, const ApiRespond& respond,
                std::function<void(std::uint64_t account, std::uint64_t credential)> then) {
    identify_fully(secret, respond,
                   [then = std::move(then)](const wire::CredentialCheckReply& whose) {
                     then(whose.account_id(), whose.credential_id());
                   });
  }

  /// The same, with all the data service said of the credential.
  void identify_fully(const std::string& secret, const ApiRespond& respond,
                      std::function<void(const wire::CredentialCheckReply&)> then) {
    if (secret.size() >
        std::remove_cvref_t<decltype(wire::CredentialCheckRequest{}.secret())>::max_size) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    wire::CredentialCheckRequest check;
    check.kind(wire::CredentialKind::API_TOKEN);
    check.secret(secret.c_str());
    wire::ServiceRequest request;
    request.body().credential_check(check);
    ask(std::move(request), [respond, then = std::move(then)](const wire::ServiceReply* reply) {
      if (reply == nullptr) {
        respond(error("503 Service Unavailable", "exchange busy"));
      } else if (reply->status() != wire::RpcStatus::RPC_OK ||
                 !reply->body().credential_check().valid()) {
        respond(error("401 Unauthorized", "not signed in"));
      } else {
        then(reply->body().credential_check());
      }
    });
  }

  /// Loads the account and answers with it, with `headers` besides.
  void answer_with_account(std::uint64_t account_id, const ApiRespond& respond,
                           std::vector<std::pair<std::string, std::string>> headers) {
    wire::AccountLoadRequest load;
    load.account_id(account_id);
    wire::ServiceRequest request;
    request.body().account_load(load);
    ask(std::move(request),
        [this, respond, headers = std::move(headers)](const wire::ServiceReply* reply) mutable {
          if (reply == nullptr) {
            respond(error("503 Service Unavailable", "exchange busy"));
            return;
          }
          if (reply->status() != wire::RpcStatus::RPC_OK) {
            respond(error("401 Unauthorized", "not signed in"));
            return;
          }
          const wire::AccountPage& page = reply->body().account();
          AccountView view{
              .v = kVersion,
              .account = {.id = std::to_string(page.account_id()),
                          .name = page.display_name().c_str(),
                          .kind = std::string{kind_text(page.kind())},
                          .avatar = page.github_id() != 0
                                        ? std::optional{"https://avatars.githubusercontent.com/u/" +
                                                        std::to_string(page.github_id()) + "?v=4"}
                                        : std::nullopt},
              .cash = price_text(page.cash()),
              .positions = {},
              .self_trade = self_trade_of(page.self_trade_prevention()),
              .owner = is_owner(page) ? std::optional{true} : std::nullopt};
          for (const wire::Position& position : page.positions()) {
            view.positions.push_back(
                {.symbol = position.symbol().c_str(),
                 .quantity = position.quantity(),
                 .reserved = 0,
                 .average_cost = average_cost(position.quantity(), position.cost())});
          }
          respond({.status = "200 OK", .body = write(view), .headers = std::move(headers)});
        });
  }

  /// The refusal of one more guest, if there have been too many of the address, of its network or
  /// of everybody (§ Security).
  [[nodiscard]] std::optional<ApiResponse> too_many_guests(const std::string& address,
                                                           const std::string& network) {
    std::optional<ApiResponse> refused;
    if (!may_make(by_address, address, options.guests_per_address) ||
        !may_make(by_network, network, options.guests_per_network)) {
      refused = error("429 Too Many Requests", "too many guest accounts from here");
      refused->headers.emplace_back("Retry-After", "3600");
    } else if (!may_make(in_all, "", options.guests_in_all)) {
      refused = error("429 Too Many Requests", "too many new guest accounts, try again later");
      // When the first of them is an hour old there is room for one.
      const std::int64_t left = in_all.begin()->second.front() + kHour - now;
      refused->headers.emplace_back("Retry-After", std::to_string((left / 1'000'000'000) + 1));
    }
    return refused;
  }

  void guest(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    const std::string visitor = source(request);
    const std::string address = limit_key(visitor);
    const std::string network = network_key(visitor);
    if (auto refused = too_many_guests(address, network)) {
      respond(std::move(*refused));
      return;
    }
    const bool plain = from_plain_page(request);
    if (options.turnstile_secret.empty()) {
      make_guest(address, network, plain, respond);
      return;
    }
    // § Security: only for a visitor Turnstile's widget has passed. The token is the widget's
    // word for that, and Cloudflare says whether it is one it gave, once.
    GuestRequest asked;
    constexpr glz::opts kRead{.null_terminated = false, .error_on_unknown_keys = false};
    constexpr std::size_t kLongestToken = 2048;
    if (fetch == nullptr || request.body.empty() || glz::read<kRead>(asked, request.body) ||
        !asked.turnstile || asked.turnstile->empty() || asked.turnstile->size() > kLongestToken) {
      respond(error("403 Forbidden", "verification needed"));
      return;
    }
    FetchRequest verify;
    verify.method = "POST";
    verify.url = options.turnstile_url + "/turnstile/v0/siteverify";
    verify.headers = {{"Content-Type", "application/x-www-form-urlencoded"}};
    verify.body = "secret=" + url_encoded(options.turnstile_secret) +
                  "&response=" + url_encoded(*asked.turnstile) +
                  "&remoteip=" + url_encoded(visitor);
    fetch->fetch(std::move(verify), [this, address, network, plain, respond](
                                        const std::expected<FetchResult, std::string>& answer) {
      detail::TurnstileAnswer said;
      constexpr glz::opts kLoose{.null_terminated = false, .error_on_unknown_keys = false};
      constexpr int kOk = 200;
      if (!answer || answer->status != kOk || glz::read<kLoose>(said, answer->body)) {
        // Cloudflare cannot be asked: nobody is let in on that account.
        respond(error("503 Service Unavailable", "verification unavailable"));
      } else if (!said.success) {
        respond(error("403 Forbidden", "verification failed"));
      } else if (auto refused = too_many_guests(address, network)) {
        // Others were let in while Cloudflare was asked.
        respond(std::move(*refused));
      } else {
        make_guest(address, network, plain, respond);
      }
    });
  }

  void make_guest(const std::string& address, const std::string& network, bool plain,
                  const ApiRespond& respond) {
    by_address[address].push_back(now);
    by_network[network].push_back(now);
    in_all[""].push_back(now);

    wire::AccountChangeRequest create;
    create.action(wire::AccountAction::CREATE_GUEST);
    create.request_key(random_key());
    wire::ServiceRequest request_guest;
    request_guest.body().account_change(create);
    ask(std::move(request_guest), [this, plain, respond](const wire::ServiceReply* made) {
      if (made == nullptr || made->status() != wire::RpcStatus::RPC_OK) {
        respond(error("503 Service Unavailable", "exchange busy"));
        return;
      }
      const std::uint64_t account_id = made->body().account_change().account_id();
      start_session(account_id, [this, plain, respond,
                                 account_id](const std::string* cookie_value) {
        if (cookie_value == nullptr) {
          respond(error("503 Service Unavailable", "exchange busy"));
          return;
        }
        answer_with_account(account_id, respond,
                            {{"Set-Cookie", set_cookie(*cookie_value, kSessionSeconds, plain)}});
      });
    });
  }

  /// A session of the account: a token of its own, which the data service
  /// keeps the hash of. `then` is given the session cookie's value, or
  /// nothing when the data service did not keep it.
  void start_session(std::uint64_t account_id, std::function<void(const std::string*)> then) {
    const std::string token = new_session_token();
    wire::CredentialChangeRequest session;
    session.action(wire::CredentialAction::CREATE_API_TOKEN);
    session.request_key(random_key());
    session.account_id(account_id);
    session.secret(token.c_str());
    session.label(std::string{kSessionLabel}.c_str());
    session.scope(wire::TokenScope::SCOPE_TRADE);
    wire::ServiceRequest request_session;
    request_session.body().credential_change(session);
    ask(std::move(request_session),
        [this, token, then = std::move(then)](const wire::ServiceReply* kept) {
          if (kept == nullptr || kept->status() != wire::RpcStatus::RPC_OK) {
            then(nullptr);
            return;
          }
          const std::string value = sign_session(token, options.session_secret);
          then(&value);
        });
  }

  // --- sign-in with GitHub (§ Web API): OAuth with `state` and PKCE ---------------------

  [[nodiscard]] bool github_set_up() const {
    return fetch != nullptr && !options.github_client_id.empty() &&
           !options.allowed_origins.empty();
  }
  /// Where GitHub sends the browser back to: at the exchange's own origin.
  [[nodiscard]] std::string callback_url() const {
    return options.allowed_origins.front() + "/api/v1/auth/github/callback";
  }

  /// Sends the browser to GitHub, with a `state` that only this browser has
  /// and the challenge of a verifier that only it and this exchange have.
  // Not const: a route's handler, like the others (the table has one type for them).
  // NOLINTNEXTLINE(readability-make-member-function-const)
  void github(const ApiRequest& /*request*/, const ApiRespond& respond) {
    if (!github_set_up()) {
      respond(error("404 Not Found", "GitHub sign-in is not set up"));
      return;
    }
    constexpr std::size_t kStateBytes = 16;
    constexpr std::size_t kVerifierBytes = 32;
    constexpr std::int64_t kTenMinutes = 600;
    const std::string state = random_text(kStateBytes);
    const std::string verifier = random_text(kVerifierBytes);
    respond(redirect(
        options.github_url +
            "/login/oauth/authorize?client_id=" + url_encoded(options.github_client_id) +
            "&redirect_uri=" + url_encoded(callback_url()) + "&state=" + state +
            "&code_challenge=" + challenge_of(verifier) + "&code_challenge_method=S256",
        {{"Set-Cookie",
          auth_cookie(kOauthCookie, signed_text(state + "." + verifier, options.session_secret),
                      kTenMinutes)}}));
  }

  /// Back to the terminal, where the sign-in is said to have failed. Why goes
  /// to the log, for whoever runs the exchange; nothing of a secret is in it.
  static void sign_in_failed(const ApiRespond& respond, std::string_view why) {
    // There is no logger where this is tested without a process around it.
    if (quill::Logger* const logger = log::logger(); logger != nullptr) {
      LOG_WARNING(logger, "sign-in with GitHub failed: {}", why);
    }
    respond(redirect("/?auth=failed", {{"Set-Cookie", auth_cookie(kOauthCookie, "", 0)}}));
  }

  /// What came of a request to GitHub, for the log: why there was no answer, or its status.
  [[nodiscard]] static std::string said(const std::expected<FetchResult, std::string>& answer) {
    return answer ? "status " + std::to_string(answer->status) : answer.error();
  }

  /// GitHub has sent the browser back with a code: it is exchanged for who
  /// signed in, if the browser is the one that was sent there.
  void github_callback(const ApiRequest& request, const ApiRespond& respond) {
    if (!github_set_up()) {
      respond(error("404 Not Found", "GitHub sign-in is not set up"));
      return;
    }
    const auto code = query_value(request.query, "code");
    const auto state = query_value(request.query, "state");
    const auto kept_cookie = cookie(request.cookie, kOauthCookie);
    const auto kept = kept_cookie ? verified_text(*kept_cookie, options.session_secret)
                                  : std::optional<std::string>{};
    if (!code || code->empty() || !state || !kept) {
      sign_in_failed(respond, "the callback is not of a sign-in this browser began");
      return;
    }
    const std::string& ours = *kept;
    const auto dot = ours.find('.');
    if (dot == std::string::npos || state->size() != dot ||
        sodium_memcmp(state->data(), ours.data(), dot) != 0) {
      sign_in_failed(respond, "the callback's state is not this browser's");
      return;
    }
    const std::string verifier = ours.substr(dot + 1);
    FetchRequest exchange;
    exchange.method = "POST";
    exchange.url = options.github_url + "/login/oauth/access_token";
    exchange.headers = {{"Accept", "application/json"},
                        {"Content-Type", "application/x-www-form-urlencoded"}};
    exchange.body = "client_id=" + url_encoded(options.github_client_id) +
                    "&client_secret=" + url_encoded(options.github_client_secret) +
                    "&code=" + url_encoded(*code) + "&redirect_uri=" + url_encoded(callback_url()) +
                    "&code_verifier=" + verifier;
    fetch->fetch(
        std::move(exchange),
        [this, respond,
         session =
             std::string{cookie(request.cookie, kSessionCookie).value_or(std::string_view{})}](
            const std::expected<FetchResult, std::string>& answer) {
          constexpr glz::opts kRead{.null_terminated = false, .error_on_unknown_keys = false};
          TokenAnswer token;
          constexpr int kOk = 200;
          if (!answer || answer->status != kOk || glz::read<kRead>(token, answer->body) ||
              !token.access_token || token.access_token->empty()) {
            sign_in_failed(respond, "GitHub gave no token for the code: " + said(answer));
            return;
          }
          who_signed_in(*token.access_token, session, respond);
        });
  }

  void who_signed_in(const std::string& access_token, const std::string& session,
                     const ApiRespond& respond) {
    FetchRequest user;
    user.url = options.github_api_url + "/user";
    user.headers = {{"Accept", "application/vnd.github+json"},
                    {"Authorization", "Bearer " + access_token}};
    fetch->fetch(std::move(user), [this, respond,
                                   session](const std::expected<FetchResult, std::string>& answer) {
      constexpr glz::opts kRead{.null_terminated = false, .error_on_unknown_keys = false};
      GithubUser who;
      constexpr int kOk = 200;
      if (!answer || answer->status != kOk || glz::read<kRead>(who, answer->body) || who.id == 0 ||
          !is_login(who.login)) {
        sign_in_failed(respond, "GitHub did not say who signed in: " + said(answer));
        return;
      }
      // The guest this browser is, if it is one: the data service makes it the GitHub
      // user's account when they have none.
      const auto secret = verify_session(session, options.session_secret);
      if (!secret) {
        sign_in(who, 0, {}, respond);
        return;
      }
      identify(
          *secret,
          [this, who, respond](const ApiResponse& /*nobody*/) { sign_in(who, 0, {}, respond); },
          [this, who, session, respond](std::uint64_t account_id, std::uint64_t /*credential*/) {
            wire::AccountLoadRequest load;
            load.account_id(account_id);
            wire::ServiceRequest asked;
            asked.body().account_load(load);
            ask(std::move(asked), [this, who, session, respond,
                                   account_id](const wire::ServiceReply* reply) {
              const bool guest = reply != nullptr && reply->status() == wire::RpcStatus::RPC_OK &&
                                 reply->body()._d() == wire::RpcKind::ACCOUNT_LOAD &&
                                 reply->body().account().kind() == wire::AccountKind::GUEST;
              sign_in(who, guest ? account_id : 0, guest ? session : std::string{}, respond);
            });
          });
    });
  }

  /// The GitHub user's account, a session of it, and the browser sent back
  /// to the terminal. A guest that the user's account did not take over is
  /// kept beside the session until it is said what becomes of it.
  void sign_in(const GithubUser& who, std::uint64_t guest_id, const std::string& guest_session,
               const ApiRespond& respond) {
    wire::AccountChangeRequest change;
    change.action(wire::AccountAction::SIGN_IN_GITHUB);
    change.request_key(random_key());
    change.account_id(guest_id);
    change.github_id(who.id);
    change.github_login(who.login.c_str());
    wire::ServiceRequest asked;
    asked.body().account_change(change);
    ask(std::move(asked),
        [this, respond, guest_id, guest_session](const wire::ServiceReply* reply) {
          if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK ||
              reply->body()._d() != wire::RpcKind::ACCOUNT_CHANGE) {
            sign_in_failed(respond, "the data service gave no account");
            return;
          }
          const std::uint64_t account_id = reply->body().account_change().account_id();
          start_session(
              account_id, [respond, guest_session, merge = guest_id != 0 && guest_id != account_id](
                              const std::string* cookie_value) {
                if (cookie_value == nullptr) {
                  sign_in_failed(respond, "the data service kept no session");
                  return;
                }
                constexpr std::int64_t kHourSeconds = 3600;
                respond(redirect(
                    merge ? "/?auth=merge" : "/?auth=github",
                    {{"Set-Cookie", set_cookie(*cookie_value, kSessionSeconds)},
                     {"Set-Cookie", auth_cookie(kOauthCookie, "", 0)},
                     {"Set-Cookie", merge ? auth_cookie(kGuestCookie, guest_session, kHourSeconds)
                                          : auth_cookie(kGuestCookie, "", 0)}}));
              });
        });
  }

  /// What becomes of the guest account a browser had when it signed in to a
  /// GitHub account that was there already.
  void merge(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    MergeRequest wanted;
    constexpr glz::opts kRead{
        .null_terminated = false, .error_on_unknown_keys = false, .error_on_missing_keys = true};
    if (glz::read<kRead>(wanted, request.body) ||
        (wanted.keep != "guest" && wanted.keep != "github" && wanted.keep != "both")) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    const wire::MergeKeep keep = wanted.keep == "guest"    ? wire::MergeKeep::KEEP_GUEST
                                 : wanted.keep == "github" ? wire::MergeKeep::KEEP_GITHUB
                                                           : wire::MergeKeep::KEEP_BOTH;
    const auto session = credential(request);
    if (!session) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    const auto guest_cookie = cookie(request.cookie, kGuestCookie);
    const auto guest = guest_cookie ? verify_session(*guest_cookie, options.session_secret)
                                    : std::optional<std::string>{};
    if (!guest) {
      respond(error("409 Conflict", "nothing to merge"));
      return;
    }
    identify(*session, respond,
             [this, respond, keep, guest = *guest](std::uint64_t github_id,
                                                   std::uint64_t /*credential*/) {
               identify(
                   guest, [respond](const ApiResponse& /*nobody*/) { respond(nothing_to_merge()); },
                   [this, respond, keep, github_id](std::uint64_t guest_id,
                                                    std::uint64_t guest_credential) {
                     merge_into(github_id, guest_id, guest_credential, keep, respond);
                   });
             });
  }

  /// There is no guest to merge (any more): said so, and the cookie that named one goes.
  [[nodiscard]] static ApiResponse nothing_to_merge() {
    ApiResponse gone = error("409 Conflict", "nothing to merge");
    gone.headers.emplace_back("Set-Cookie", auth_cookie(kGuestCookie, "", 0));
    return gone;
  }

  void merge_into(std::uint64_t github_id, std::uint64_t guest_id, std::uint64_t guest_credential,
                  wire::MergeKeep keep, const ApiRespond& respond) {
    wire::AccountChangeRequest change;
    change.action(wire::AccountAction::MERGE);
    change.request_key(random_key());
    change.account_id(guest_id);
    change.other_account_id(github_id);
    change.keep(keep);
    wire::ServiceRequest asked;
    asked.body().account_change(change);
    ask(std::move(asked), [this, respond, github_id, guest_id,
                           guest_credential](const wire::ServiceReply* reply) {
      if (reply == nullptr) {
        respond(error("503 Service Unavailable", "exchange busy"));
        return;
      }
      if (reply->status() != wire::RpcStatus::RPC_OK) {
        respond(nothing_to_merge());
        return;
      }
      // The guest's session is good for nothing now: its account is closed. It is revoked
      // all the same, and whether that is answered changes nothing.
      wire::CredentialChangeRequest revoke;
      revoke.action(wire::CredentialAction::REVOKE_CREDENTIAL);
      revoke.request_key(random_key());
      revoke.account_id(guest_id);
      revoke.credential_id(guest_credential);
      wire::ServiceRequest ended;
      ended.body().credential_change(revoke);
      ask(std::move(ended), [](const wire::ServiceReply* /*reply*/) {});
      answer_with_account(github_id, respond, {{"Set-Cookie", auth_cookie(kGuestCookie, "", 0)}});
    });
  }

  void account(const ApiRequest& request, const ApiRespond& respond) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    // A browser's session slides (§ Web API): each time it says who it is, its cookie is
    // given its ninety days again, as the data service gives the session its own.
    std::vector<std::pair<std::string, std::string>> headers;
    if (const auto value = cookie(request.cookie, kSessionCookie);
        value && !request.authorization.starts_with("Bearer ")) {
      headers.emplace_back("Set-Cookie", set_cookie(*value, kSessionSeconds));
    }
    identify(*secret, respond,
             [this, respond, headers = std::move(headers)](std::uint64_t account_id,
                                                           std::uint64_t /*credential*/) {
               answer_with_account(account_id, respond, headers);
             });
  }

  void logout(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    // Whoever it was, the browser's cookie goes.
    ApiResponse done{.status = "200 OK",
                     .body = R"({"v":1})",
                     .headers = {{"Set-Cookie", set_cookie("", 0, from_plain_page(request))}}};
    const auto secret = credential(request);
    if (!secret) {
      respond(std::move(done));
      return;
    }
    identify(
        *secret, [respond, done](const ApiResponse& /*refused*/) { respond(done); },
        [this, respond, done](std::uint64_t account_id, std::uint64_t credential_id) {
          wire::CredentialChangeRequest revoke;
          revoke.action(wire::CredentialAction::REVOKE_CREDENTIAL);
          revoke.request_key(random_key());
          revoke.account_id(account_id);
          revoke.credential_id(credential_id);
          wire::ServiceRequest ended;
          ended.body().credential_change(revoke);
          ask(std::move(ended), [respond, done](const wire::ServiceReply* reply) {
            if (reply == nullptr) {
              respond(error("503 Service Unavailable", "exchange busy"));
            } else {
              respond(done);
            }
          });
        });
  }

  // --- history (§ Web API): each a page of what the data service keeps -----------------

  /// Asks one question and answers with the body `make` writes from its
  /// answer. What the data service calls invalid is the request's fault.
  void page(wire::ServiceRequest request, const ApiRespond& respond, wire::RpcKind kind,
            std::function<std::string(const wire::RpcReplyBody&)> make) {
    ask(std::move(request),
        [respond, kind, make = std::move(make)](const wire::ServiceReply* reply) {
          const bool answered = reply != nullptr && reply->status() == wire::RpcStatus::RPC_OK &&
                                reply->body()._d() == kind;
          if (reply != nullptr && reply->status() == wire::RpcStatus::RPC_INVALID) {
            respond(error("400 Bad Request", "bad request"));
          } else if (!answered) {
            respond(error("503 Service Unavailable", "exchange busy"));
          } else {
            respond({.status = "200 OK", .body = make(reply->body()), .headers = {}});
          }
        });
  }

  /// The symbol a request is about; none when it has none that could be one.
  [[nodiscard]] static std::optional<std::string> symbol_of(const ApiRequest& request,
                                                            bool needed) {
    auto symbol = query_value(request.query, "symbol");
    if (!symbol) {
      return needed ? std::nullopt : std::optional{std::string{}};
    }
    constexpr std::size_t kLongest = 8;
    if (symbol->empty() || symbol->size() > kLongest) {
      return std::nullopt;
    }
    return symbol;
  }

  /// `before`: the `next` of the page before, which is a number; 0 without one.
  [[nodiscard]] static std::optional<std::uint64_t> cursor_of(const ApiRequest& request) {
    const auto text = query_value(request.query, "before");
    if (!text) {
      return 0;
    }
    std::uint64_t cursor = 0;
    const char* const end = text->data() + text->size();
    const auto parsed = std::from_chars(text->data(), end, cursor);
    if (parsed.ec != std::errc{} || parsed.ptr != end || cursor == 0) {
      return std::nullopt;
    }
    return cursor;
  }

  /// A time of the query, in Unix nanoseconds; 0 without one, none when it is no time.
  [[nodiscard]] static std::optional<std::int64_t> time_of(const ApiRequest& request,
                                                           std::string_view name) {
    const auto text = query_value(request.query, name);
    return text ? read_time(*text) : std::optional<std::int64_t>{0};
  }

  void candles(const ApiRequest& request, const ApiRespond& respond) {
    const auto symbol = symbol_of(request, true);
    const auto cursor = cursor_of(request);
    const auto from = time_of(request, "from");
    const auto to = time_of(request, "to");
    std::uint32_t interval = 60;
    bool readable = symbol && cursor && from && to;
    if (const auto text = query_value(request.query, "interval")) {
      const char* const end = text->data() + text->size();
      const auto parsed = std::from_chars(text->data(), end, interval);
      readable = readable && parsed.ec == std::errc{} && parsed.ptr == end;
    }
    // A day's candle is the day's figures (§ Data service, "day statistics"), not a row of candles.
    constexpr std::uint32_t kDay = 86'400;
    constexpr std::array<std::uint32_t, 5> kIntervals{1, 60, 300, 3600, kDay};
    if (!readable || std::ranges::find(kIntervals, interval) == kIntervals.end()) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    wire::HistoryRequest history;
    history.kind(interval == kDay ? wire::HistoryKind::DAY_STATS : wire::HistoryKind::CANDLES);
    history.symbol(symbol->c_str());
    history.interval_seconds(interval);
    history.from_time(*from);
    history.to_time(*to);
    history.cursor(*cursor);
    wire::ServiceRequest asked;
    asked.body().history(history);
    page(std::move(asked), respond, wire::RpcKind::HISTORY,
         [symbol = *symbol, interval](const wire::RpcReplyBody& body) {
           return write(candles_of(symbol, interval, body.history()));
         });
  }

  void trades(const ApiRequest& request, const ApiRespond& respond) {
    const auto symbol = symbol_of(request, true);
    const auto cursor = cursor_of(request);
    if (!symbol || !cursor) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    wire::HistoryRequest history;
    history.kind(wire::HistoryKind::TRADES);
    history.symbol(symbol->c_str());
    history.cursor(*cursor);
    wire::ServiceRequest asked;
    asked.body().history(history);
    page(std::move(asked), respond, wire::RpcKind::HISTORY,
         [symbol = *symbol](const wire::RpcReplyBody& body) {
           return write(trades_of(symbol, body.history()));
         });
  }

  void leaderboard(const ApiRequest& request, const ApiRespond& respond) {
    const std::string period = query_value(request.query, "period").value_or("day");
    constexpr std::array kPeriods{std::pair{"day", wire::LeaderboardPeriod::PERIOD_DAY},
                                  std::pair{"week", wire::LeaderboardPeriod::PERIOD_WEEK},
                                  std::pair{"month", wire::LeaderboardPeriod::PERIOD_MONTH},
                                  std::pair{"all", wire::LeaderboardPeriod::PERIOD_ALL}};
    const auto* const named =
        std::ranges::find_if(kPeriods, [&](const auto& one) { return period == one.first; });
    if (named == kPeriods.end()) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    const wire::LeaderboardPeriod which = named->second;
    const auto board = [this, respond, which](std::uint64_t account_id) {
      wire::LeaderboardRequest leaderboard;
      leaderboard.period(which);
      leaderboard.account_id(account_id);
      wire::ServiceRequest asked;
      asked.body().leaderboard(leaderboard);
      page(std::move(asked), respond, wire::RpcKind::LEADERBOARD,
           [which](const wire::RpcReplyBody& body) {
             return write(leaderboard_of(which, body.leaderboard()));
           });
    };
    // Anyone may read it; who is signed in is told their own place besides.
    const auto secret = credential(request);
    if (!secret) {
      board(0);
      return;
    }
    // A credential that is nobody's reads the board as anyone does. But when the data
    // service did not say whose it is, it is not asked a second thing: the answer is that it
    // is busy, now, and not after waiting for it twice.
    identify(
        *secret,
        [board, respond](const ApiResponse& refused) {
          if (refused.status.starts_with("503")) {
            respond(refused);
          } else {
            board(0);
          }
        },
        [board](std::uint64_t account_id, std::uint64_t /*credential*/) { board(account_id); });
  }

  void firm_results(const ApiRequest& request, const ApiRespond& respond) {
    if (firms != nullptr && !firms->settled(now)) {
      respond(error("503 Service Unavailable", "exchange busy"));
      return;
    }
    const auto answer = [this, respond](std::uint64_t account_id) {
      respond({.status = "200 OK",
               .body = write(firms != nullptr ? firms->results(account_id) : FirmResults{}),
               .headers = {}});
    };
    // Anyone may read it, as the leaderboard; who is signed in is told their own besides.
    const auto secret = credential(request);
    if (!secret) {
      answer(0);
      return;
    }
    identify(
        *secret,
        [answer, respond](const ApiResponse& refused) {
          if (refused.status.starts_with("503")) {
            respond(refused);
          } else {
            answer(0);
          }
        },
        [answer](std::uint64_t account_id, std::uint64_t /*credential*/) { answer(account_id); });
  }

  static void answer(const ApiRespond& respond, std::string body) {
    respond({.status = "200 OK", .body = std::move(body), .headers = {}});
  }

  // A route's handler is a member like the others, whatever it does.
  // NOLINTNEXTLINE(readability-make-member-function-const)
  void trader(const ApiRequest& request, const ApiRespond& respond) {
    const auto page = world != nullptr
                          ? world->trader(query_value(request.query, "id").value_or(std::string{}))
                          : std::nullopt;
    if (!page) {
      respond(error("404 Not Found", "no such trader"));
      return;
    }
    answer(respond, write(*page));
  }

  // A route's handler is a member like the others, whatever it does.
  // NOLINTNEXTLINE(readability-make-member-function-const)
  void movers(const ApiRequest& request, const ApiRespond& respond) {
    const auto symbol = symbol_of(request, true);
    const std::string text = query_value(request.query, "seconds").value_or("60");
    constexpr std::uint32_t kLongest = 300;
    std::uint32_t seconds = 0;
    const auto read_as = std::from_chars(text.data(), text.data() + text.size(), seconds);
    if (!symbol || read_as.ec != std::errc{} || read_as.ptr != text.data() + text.size() ||
        seconds == 0 || seconds > kLongest) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    answer(respond, write(world != nullptr ? world->movers(*symbol, seconds, now)
                                           : Movers{.symbol = *symbol, .seconds = seconds}));
  }

  // NOLINTNEXTLINE(readability-make-member-function-const)
  void races(const ApiRequest& request, const ApiRespond& respond) {
    const auto symbol = symbol_of(request, false);
    if (!symbol) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    answer(respond, write(world != nullptr ? world->races(*symbol) : Races{}));
  }

  void account_history(const ApiRequest& request, const ApiRespond& respond) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    identify(*secret, respond, [this, respond](std::uint64_t account_id, std::uint64_t /*id*/) {
      const auto history = world != nullptr ? world->account(account_id) : std::nullopt;
      // One that has not traded yet has made nothing.
      answer(respond, write(history.value_or(AccountHistory{
                          .worth = {},
                          .made = {.day = "0.00", .week = "0.00", .month = "0.00", .all = "0.00"},
                          .history = {}})));
    });
  }

  /// Whether the account is the owner's (`DSE_OWNER`): the GitHub account of that login.
  [[nodiscard]] bool is_owner(const wire::AccountPage& page) const {
    const std::string_view name = page.display_name().c_str();
    return !options.owner.empty() && page.kind() == wire::AccountKind::GITHUB &&
           std::ranges::equal(name, options.owner, [](char a, char b) {
             const auto lower = [](char c) {
               return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
             };
             return lower(a) == lower(b);
           });
  }

  /// Goes on if the request is the owner's; anybody else is told that there is nothing here.
  void as_owner(const ApiRequest& request, const ApiRespond& respond, std::function<void()> then) {
    const auto secret = credential(request);
    if (!secret || options.owner.empty()) {
      respond(error("404 Not Found", "not found"));
      return;
    }
    identify(*secret, respond,
             [this, respond, then = std::move(then)](std::uint64_t account_id,
                                                     std::uint64_t /*credential*/) {
               wire::AccountLoadRequest load;
               load.account_id(account_id);
               wire::ServiceRequest asked;
               asked.body().account_load(load);
               ask(std::move(asked), [this, respond, then](const wire::ServiceReply* reply) {
                 if (reply == nullptr) {
                   respond(error("503 Service Unavailable", "exchange busy"));
                 } else if (reply->status() != wire::RpcStatus::RPC_OK ||
                            !is_owner(reply->body().account())) {
                   respond(error("404 Not Found", "not found"));
                 } else {
                   then();
                 }
               });
             });
  }

  void stories(const ApiRequest& request, const ApiRespond& respond) {
    as_owner(request, respond, [respond] { answer(respond, write(World::stories())); });
  }

  void let_out(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    const auto asked = read_headline_request(request.body);
    if (!asked) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    as_owner(request, respond, [this, respond, asked = *asked] {
      const auto headline = world != nullptr ? world->let_out(asked, random_key()) : std::nullopt;
      if (!headline || !tell_headline) {
        respond(error("404 Not Found", "no such story"));
        return;
      }
      tell_headline(*headline);
      respond({.status = "200 OK", .body = "{\"v\":1}", .headers = {}});
    });
  }

  void orders(const ApiRequest& request, const ApiRespond& respond) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    const auto symbol = symbol_of(request, false);
    const auto cursor = cursor_of(request);
    const std::string status = query_value(request.query, "status").value_or("open");
    if (!symbol || !cursor || (status != "open" && status != "all")) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    identify(*secret, respond,
             [this, respond, symbol = *symbol, cursor = *cursor, open = status == "open"](
                 std::uint64_t account_id, std::uint64_t /*credential*/) {
               wire::OrderStatusRequest order_status;
               order_status.account_id(account_id);
               order_status.open_only(open);
               order_status.cursor(cursor);
               wire::ServiceRequest asked;
               asked.body().order_status(order_status);
               page(std::move(asked), respond, wire::RpcKind::ORDER_STATUS,
                    [symbol](const wire::RpcReplyBody& body) {
                      return write(orders_of(body.order_status(), symbol));
                    });
             });
  }

  void executions(const ApiRequest& request, const ApiRespond& respond) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    const auto cursor = cursor_of(request);
    if (!cursor) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    identify(
        *secret, respond,
        [this, respond, cursor = *cursor](std::uint64_t account_id, std::uint64_t /*credential*/) {
          wire::HistoryRequest history;
          history.kind(wire::HistoryKind::EXECUTIONS);
          history.account_id(account_id);
          history.cursor(cursor);
          wire::ServiceRequest asked;
          asked.body().history(history);
          page(std::move(asked), respond, wire::RpcKind::HISTORY,
               [](const wire::RpcReplyBody& body) { return write(executions_of(body.history())); });
        });
  }

  // --- what changes the account: reset, and credentials ---------

  /// Whose a request that changes the account is: a session of the
  /// exchange's own pages (§ Web API, CSRF), or a token that may trade.
  void owner(const ApiRequest& request, const ApiRespond& respond,
             std::function<void(std::uint64_t account)> then) {
    const bool token = request.authorization.starts_with("Bearer ");
    if (!token) {
      // A browser's cookie: only from the exchange's own pages.
      if (auto refused = forged(request)) {
        respond(std::move(*refused));
        return;
      }
    }
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    identify_fully(*secret, respond,
                   [respond, then = std::move(then)](const wire::CredentialCheckReply& whose) {
                     if (whose.scope() != wire::TokenScope::SCOPE_TRADE) {
                       respond(error("403 Forbidden", "the token may read, not trade"));
                     } else {
                       then(whose.account_id());
                     }
                   });
  }

  void reset(const ApiRequest& request, const ApiRespond& respond) {
    owner(request, respond, [this, respond](std::uint64_t account_id) {
      if (sweep == nullptr) {
        reset_now(account_id, respond);
        return;
      }
      // § Data service: its open orders are cancelled first, so that none of them trades what the
      // reset has taken away.
      sweep->cancel_all(account_id, [this, respond, account_id](bool cancelled) {
        if (!cancelled) {
          respond(error("503 Service Unavailable", "exchange busy"));
        } else {
          reset_now(account_id, respond);
        }
      });
    });
  }

  void settings(const ApiRequest& request, const ApiRespond& respond) {
    AccountSettings wanted;
    constexpr glz::opts kRead{
        .null_terminated = false, .error_on_unknown_keys = false, .error_on_missing_keys = true};
    if (glz::read<kRead>(wanted, request.body) || wanted.self_trade == SelfTrade::account) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    owner(request, respond, [this, respond, mode = wanted.self_trade](std::uint64_t account_id) {
      wire::AccountChangeRequest change;
      change.action(wire::AccountAction::SET_SELF_TRADE_PREVENTION);
      change.request_key(random_key());
      change.account_id(account_id);
      change.self_trade_prevention(self_trade_to_wire(mode));
      wire::ServiceRequest asked;
      asked.body().account_change(change);
      ask(std::move(asked), [this, respond, account_id](const wire::ServiceReply* reply) {
        if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK) {
          respond(error("503 Service Unavailable", "exchange busy"));
        } else {
          answer_with_account(account_id, respond, {});
        }
      });
    });
  }

  void reset_now(std::uint64_t account_id, const ApiRespond& respond) {
    wire::AccountChangeRequest change;
    change.action(wire::AccountAction::RESET);
    change.request_key(random_key());
    change.account_id(account_id);
    wire::ServiceRequest asked;
    asked.body().account_change(change);
    ask(std::move(asked), [this, respond, account_id](const wire::ServiceReply* reply) {
      if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK) {
        respond(error("503 Service Unavailable", "exchange busy"));
      } else {
        answer_with_account(account_id, respond, {});
      }
    });
  }

  [[nodiscard]] static CredentialRow row_of(const wire::CredentialInfo& info) {
    const bool fix = info.kind() == wire::CredentialKind::FIX_LOGON;
    return {.id = std::to_string(info.credential_id()),
            .name = info.identity().c_str(),
            .label = info.label().c_str(),
            .scope = fix ? std::nullopt
                         : std::optional{std::string{
                               info.scope() == wire::TokenScope::SCOPE_READ ? "read" : "trade"}},
            .cancel_on_disconnect = fix ? std::optional{info.cancel_on_disconnect()} : std::nullopt,
            .created = time_text(info.created_at()),
            .last_used = info.last_used_at() > 0 ? std::optional{time_text(info.last_used_at())}
                                                 : std::nullopt};
  }

  /// The account's credentials of `kind` after `after`, a page at a time, onto `so_far`;
  /// `then` is given all of them.
  using Listed = std::function<void(Credentials)>;
  void list_from(std::uint64_t account_id, wire::CredentialKind kind, std::uint64_t after,
                 Credentials so_far, int pages, const ApiRespond& respond, Listed then) {
    wire::CredentialChangeRequest list;
    list.action(wire::CredentialAction::LIST_CREDENTIALS);
    list.request_key(random_key());
    list.account_id(account_id);
    list.credential_id(after);
    wire::ServiceRequest asked;
    asked.body().credential_change(list);
    ask(std::move(asked), [this, respond, account_id, kind, pages, so_far = std::move(so_far),
                           then = std::move(then)](const wire::ServiceReply* reply) mutable {
      if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK ||
          reply->body()._d() != wire::RpcKind::CREDENTIAL_CHANGE) {
        respond(error("503 Service Unavailable", "exchange busy"));
        return;
      }
      const wire::CredentialPage& page = reply->body().credentials();
      std::uint64_t last = 0;
      for (const wire::CredentialInfo& info : page.credentials()) {
        last = info.credential_id();
        // A session is an API token too (§ Web API); it is ended by logging out, not here.
        const bool session = info.kind() == wire::CredentialKind::API_TOKEN &&
                             std::string_view{info.label().c_str()} == kSessionLabel;
        if (info.kind() == kind && !info.revoked() && !session) {
          so_far.credentials.push_back(row_of(info));
        }
      }
      // An account has twenty that are not revoked, and those it revoked: a few pages.
      constexpr int kMostPages = 16;
      if (page.last_page() || last == 0 || pages + 1 >= kMostPages) {
        then(std::move(so_far));
      } else {
        list_from(account_id, kind, last, std::move(so_far), pages + 1, respond, std::move(then));
      }
    });
  }

  void list(const ApiRequest& request, const ApiRespond& respond, wire::CredentialKind kind) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    identify(*secret, respond,
             [this, respond, kind](std::uint64_t account_id, std::uint64_t /*credential*/) {
               list_from(account_id, kind, 0, Credentials{.v = kVersion, .credentials = {}}, 0,
                         respond, [respond](const Credentials& all) {
                           respond({.status = "200 OK", .body = write(all), .headers = {}});
                         });
             });
  }

  void make(const ApiRequest& request, const ApiRespond& respond, wire::CredentialKind kind) {
    CredentialRequest wanted;
    constexpr glz::opts kRead{.null_terminated = false, .error_on_unknown_keys = false};
    if (!request.body.empty() && glz::read<kRead>(wanted, request.body)) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    const std::string label = wanted.label.value_or(std::string{});
    const std::string scope = wanted.scope.value_or("trade");
    constexpr std::size_t kLongestLabel = 64;
    if (label.size() > kLongestLabel ||
        !std::ranges::all_of(label, [](char c) { return c >= ' ' && c <= '~'; }) ||
        label == kSessionLabel || (scope != "read" && scope != "trade")) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    owner(
        request, respond,
        [this, respond, kind, label, read_only = scope == "read",
         cancel = wanted.cancel_on_disconnect.value_or(true)](std::uint64_t account_id) {
          const bool fix = kind == wire::CredentialKind::FIX_LOGON;
          // The secret is made here, shown once in the answer, and kept nowhere: the
          // data service has its hash.
          std::array<unsigned char, 32> random{};
          randombytes_buf(random.data(), random.size());
          const std::string secret = fix ? base64(random) : new_session_token();
          wire::CredentialChangeRequest create;
          create.action(fix ? wire::CredentialAction::CREATE_FIX_CREDENTIAL
                            : wire::CredentialAction::CREATE_API_TOKEN);
          create.request_key(random_key());
          create.account_id(account_id);
          create.secret(secret.c_str());
          create.label(label.c_str());
          create.scope(read_only ? wire::TokenScope::SCOPE_READ : wire::TokenScope::SCOPE_TRADE);
          create.cancel_on_disconnect(cancel);
          wire::ServiceRequest asked;
          asked.body().credential_change(create);
          ask(std::move(asked), [respond, secret](const wire::ServiceReply* reply) {
            if (reply != nullptr && reply->status() == wire::RpcStatus::RPC_INVALID) {
              // § Data service: an account has at most twenty that are not revoked.
              respond(error("409 Conflict", "too many credentials"));
            } else if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK ||
                       reply->body()._d() != wire::RpcKind::CREDENTIAL_CHANGE ||
                       reply->body().credentials().credentials().empty()) {
              respond(error("503 Service Unavailable", "exchange busy"));
            } else {
              respond({.status = "201 Created",
                       .body = write(NewCredential{
                           .v = kVersion,
                           .credential = row_of(reply->body().credentials().credentials().front()),
                           .secret = secret}),
                       .headers = {}});
            }
          });
        });
  }

  /// Revokes one of the credentials the kind's list has: what a path does not list it does
  /// not revoke either (a token under `/credentials/fix`, or the session a request came
  /// with, which is ended by logging out). The data service revokes by id and account.
  void revoke(const ApiRequest& request, const ApiRespond& respond, wire::CredentialKind kind) {
    std::uint64_t id = 0;
    const std::string text = query_value(request.query, "id").value_or(std::string{});
    const char* const end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    owner(request, respond, [this, respond, id, kind](std::uint64_t account_id) {
      list_from(account_id, kind, 0, Credentials{.v = kVersion, .credentials = {}}, 0, respond,
                [this, respond, id, account_id](const Credentials& all) {
                  const std::string wanted = std::to_string(id);
                  if (std::ranges::none_of(all.credentials, [&](const CredentialRow& row) {
                        return row.id == wanted;
                      })) {
                    respond(error("404 Not Found", "not found"));
                    return;
                  }
                  revoke_listed(account_id, id, respond);
                });
    });
  }

  void revoke_listed(std::uint64_t account_id, std::uint64_t id, const ApiRespond& respond) {
    {
      wire::CredentialChangeRequest change;
      change.action(wire::CredentialAction::REVOKE_CREDENTIAL);
      change.request_key(random_key());
      change.account_id(account_id);
      change.credential_id(id);
      wire::ServiceRequest asked;
      asked.body().credential_change(change);
      ask(std::move(asked), [respond](const wire::ServiceReply* reply) {
        if (reply == nullptr) {
          respond(error("503 Service Unavailable", "exchange busy"));
        } else if (reply->status() != wire::RpcStatus::RPC_OK) {
          respond(error("404 Not Found", "not found"));
        } else {
          respond({.status = "200 OK", .body = R"({"v":1})", .headers = {}});
        }
      });
    }
  }

  void fix_revoke(const ApiRequest& request, const ApiRespond& respond) {
    revoke(request, respond, wire::CredentialKind::FIX_LOGON);
  }
  void token_revoke(const ApiRequest& request, const ApiRespond& respond) {
    revoke(request, respond, wire::CredentialKind::API_TOKEN);
  }
  void fix_list(const ApiRequest& request, const ApiRespond& respond) {
    list(request, respond, wire::CredentialKind::FIX_LOGON);
  }
  void fix_make(const ApiRequest& request, const ApiRespond& respond) {
    make(request, respond, wire::CredentialKind::FIX_LOGON);
  }
  void token_list(const ApiRequest& request, const ApiRespond& respond) {
    list(request, respond, wire::CredentialKind::API_TOKEN);
  }
  void token_make(const ApiRequest& request, const ApiRespond& respond) {
    make(request, respond, wire::CredentialKind::API_TOKEN);
  }

  /// § Security: how fast one address may ask what the core must answer.
  [[nodiscard]] bool within_rate(const std::string& address) {
    const auto found =
        rates
            .try_emplace(address,
                         Rate{.limiter = RateLimiter(
                                  RateLimit{.per_second = options.requests_per_second,
                                            .burst = std::int64_t{2} * options.requests_per_second},
                                  now)})
            .first;
    found->second.seen = now;
    return found->second.limiter.message(now) == RateLimiter::Verdict::allowed;
  }

  /// Addresses that have asked nothing for five seconds are forgotten (all they may send at once
  /// has come back to them after two, so nothing is lost, and a flood from many addresses does not
  /// fill the memory), and those that have made no guest for an hour.
  void forget_idle() {
    constexpr std::int64_t kAWhile = 5'000'000'000;
    if (now - swept_at < kAWhile) {
      return;
    }
    swept_at = now;
    std::erase_if(rates, [&](const auto& entry) { return now - entry.second.seen >= kAWhile; });
    for (auto* made : {&by_address, &by_network, &in_all}) {
      std::erase_if(*made, [&](const auto& entry) {
        return entry.second.empty() || now - entry.second.back() >= kHour;
      });
    }
  }

  [[nodiscard]] static std::uint64_t random_key() {
    std::uint64_t key = 0;
    randombytes_buf(&key, sizeof key);
    return key | 1U;
  }

  WebOptions options;
  SourceAddress proxies;
  fix::Asker* asker;
  Fetch* fetch;
  OrderSweep* sweep;
  const FirmBook* firms = nullptr;
  const World* world = nullptr;
  std::function<void(const wire::Headline&)> tell_headline;
  std::int64_t now = 0;
  std::unordered_map<std::uint64_t, Question> questions;
  struct Rate {
    RateLimiter limiter;
    std::int64_t seen = 0;
  };
  std::unordered_map<std::string, Rate> rates;
  std::int64_t swept_at = 0;
  /// When guests were made, by `limit_key` and by `network_key`, within the last hour.
  std::map<std::string, std::deque<std::int64_t>, std::less<>> by_address;
  std::map<std::string, std::deque<std::int64_t>, std::less<>> by_network;
  /// … and all of them, under one key.
  std::map<std::string, std::deque<std::int64_t>, std::less<>> in_all;
};

WebApi::WebApi(WebOptions options, fix::Asker& asker, Fetch* fetch, OrderSweep* sweep)
    : state_(std::make_unique<State>(std::move(options), asker, fetch, sweep)) {
  [[maybe_unused]] const int ready = sodium_init();
}

WebApi::~WebApi() = default;

void WebApi::shows(const FirmBook& firms) noexcept { state_->firms = &firms; }

void WebApi::shows(const World& world, std::function<void(const wire::Headline&)> tell) {
  state_->world = &world;
  state_->tell_headline = std::move(tell);
}

void WebApi::handle(const ApiRequest& request, const ApiRespond& respond, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  constexpr std::string_view kPrefix = "/api/v1";
  const std::string_view path = request.path.starts_with(kPrefix)
                                    ? std::string_view{request.path}.substr(kPrefix.size())
                                    : std::string_view{};
  struct Route {
    std::string_view path;
    std::string_view method;
    void (State::*handler)(const ApiRequest&, const ApiRespond&);
  };
  static constexpr std::array kRoutes{
      Route{.path = "/auth/guest", .method = "POST", .handler = &State::guest},
      Route{.path = "/auth/logout", .method = "POST", .handler = &State::logout},
      Route{.path = "/auth/github", .method = "GET", .handler = &State::github},
      Route{.path = "/auth/github/callback", .method = "GET", .handler = &State::github_callback},
      Route{.path = "/auth/merge", .method = "POST", .handler = &State::merge},
      Route{.path = "/account", .method = "GET", .handler = &State::account},
      Route{.path = "/candles", .method = "GET", .handler = &State::candles},
      Route{.path = "/trades", .method = "GET", .handler = &State::trades},
      Route{.path = "/leaderboard", .method = "GET", .handler = &State::leaderboard},
      Route{.path = "/firms/results", .method = "GET", .handler = &State::firm_results},
      Route{.path = "/traders/one", .method = "GET", .handler = &State::trader},
      Route{.path = "/movers", .method = "GET", .handler = &State::movers},
      Route{.path = "/races", .method = "GET", .handler = &State::races},
      Route{.path = "/stories", .method = "GET", .handler = &State::stories},
      Route{.path = "/headlines", .method = "POST", .handler = &State::let_out},
      Route{.path = "/account/history", .method = "GET", .handler = &State::account_history},
      Route{.path = "/orders", .method = "GET", .handler = &State::orders},
      Route{.path = "/executions", .method = "GET", .handler = &State::executions},
      Route{.path = "/account/reset", .method = "POST", .handler = &State::reset},
      Route{.path = "/account/settings", .method = "PATCH", .handler = &State::settings},
      Route{.path = "/credentials/fix", .method = "GET", .handler = &State::fix_list},
      Route{.path = "/credentials/fix", .method = "POST", .handler = &State::fix_make},
      Route{.path = "/credentials/fix", .method = "DELETE", .handler = &State::fix_revoke},
      Route{.path = "/credentials/tokens", .method = "GET", .handler = &State::token_list},
      Route{.path = "/credentials/tokens", .method = "POST", .handler = &State::token_make},
      Route{.path = "/credentials/tokens", .method = "DELETE", .handler = &State::token_revoke},
  };
  // The methods the path has, and the route of this request's among them.
  std::string allowed;
  const Route* route = nullptr;
  for (const Route& candidate : kRoutes) {
    if (candidate.path == path) {
      allowed += (allowed.empty() ? "" : ", ") + std::string{candidate.method};
      if (candidate.method == request.method) {
        route = &candidate;
      }
    }
  }
  if (allowed.empty()) {
    respond(error("404 Not Found", "not found"));
  } else if (route == nullptr) {
    ApiResponse refused = error("405 Method Not Allowed", "method not allowed");
    refused.headers.emplace_back("Allow", std::move(allowed));
    respond(std::move(refused));
  } else if (!state.within_rate(limit_key(state.source(request)))) {
    ApiResponse refused = error("429 Too Many Requests", "too many requests");
    refused.headers.emplace_back("Retry-After", "1");
    respond(std::move(refused));
  } else {
    (state.*(route->handler))(request, respond);
  }
}

bool WebApi::on_reply(const wire::ServiceReply& reply, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  const auto found = state.questions.find(reply.correlation_id());
  if (found == state.questions.end()) {
    return false;
  }
  const State::Then then = std::move(found->second.then);
  state.questions.erase(found);
  then(&reply);
  return true;
}

void WebApi::tick(std::int64_t now) {
  State& state = *state_;
  state.now = now;
  std::vector<State::Then> given_up;
  for (auto question = state.questions.begin(); question != state.questions.end();) {
    if (now >= question->second.deadline) {
      given_up.push_back(std::move(question->second.then));
      question = state.questions.erase(question);
    } else {
      ++question;
    }
  }
  for (const State::Then& then : given_up) {
    then(nullptr);
  }
  state.forget_idle();
}

std::size_t WebApi::waiting() const noexcept { return state_->questions.size(); }

}  // namespace dse::gateway::api

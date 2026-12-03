#include "dse/gateway/api/web.hpp"

#include <sodium.h>

#include <algorithm>
#include <array>
#include <deque>
#include <functional>
#include <map>
#include <unordered_map>
#include <utility>

#include "dse/gateway/api/reference.hpp"

namespace dse::gateway::api {
namespace {

constexpr std::string_view kTokenPrefix = "dse_";
constexpr std::int64_t kHour = 3'600'000'000'000;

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

/// `Set-Cookie` for the session, or to take it away.
[[nodiscard]] std::string set_cookie(std::string_view value, std::int64_t seconds) {
  return std::string{kSessionCookie} + "=" + std::string{value} +
         "; Path=/; HttpOnly; Secure; SameSite=Lax; Max-Age=" + std::to_string(seconds);
}

/// The first three parts of an IPv4 address: its /24. Another address is its own network.
[[nodiscard]] std::string network_of(std::string_view address) {
  std::size_t dots = 0;
  for (std::size_t i = 0; i < address.size(); ++i) {
    if (address[i] == '.' && ++dots == 3) {
      return std::string{address.substr(0, i)};
    }
  }
  return std::string{address};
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

struct WebApi::State {
  /// What is done with the data service's answer to a question, or with its absence.
  using Then = std::function<void(const wire::ServiceReply*)>;
  struct Question {
    Then then;
    std::int64_t deadline = 0;
  };

  State(WebOptions given, fix::Asker& to) : options(std::move(given)), asker(&to) {}

  void ask(wire::ServiceRequest request, Then then) {
    const std::uint64_t id = asker->ask(std::move(request));
    questions.emplace(id, Question{.then = std::move(then), .deadline = now + options.patience});
  }

  /// Where the request comes from: what a trusted proxy says, or the connection.
  [[nodiscard]] std::string source(const ApiRequest& request) const {
    if (!request.forwarded_for.empty() &&
        std::ranges::find(options.trusted_proxies, request.address) !=
            options.trusted_proxies.end()) {
      // The last address is the one the proxy itself saw.
      std::string_view said = request.forwarded_for;
      if (const auto comma = said.rfind(','); comma != std::string_view::npos) {
        said.remove_prefix(comma + 1);
      }
      while (said.starts_with(' ')) {
        said.remove_prefix(1);
      }
      return std::string{said};
    }
    return request.address;
  }

  /// Spec 08, CSRF: a request that changes something is JSON from an origin that is allowed.
  [[nodiscard]] std::optional<ApiResponse> forged(const ApiRequest& request) const {
    if (!request.content_type.starts_with("application/json")) {
      return error("415 Unsupported Media Type", "the body must be application/json");
    }
    if (std::ranges::find(options.allowed_origins, request.origin) ==
        options.allowed_origins.end()) {
      return error("403 Forbidden", "origin not allowed");
    }
    return std::nullopt;
  }

  /// Counts one more guest for `key` in the hour; false when that is one too many.
  [[nodiscard]] bool may_make(std::map<std::string, std::deque<std::int64_t>, std::less<>>& made,
                              const std::string& key, std::uint32_t most) const {
    std::deque<std::int64_t>& times = made[key];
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
        then(reply->body().credential_check().account_id(),
             reply->body().credential_check().credential_id());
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
        [respond, headers = std::move(headers)](const wire::ServiceReply* reply) mutable {
          if (reply == nullptr) {
            respond(error("503 Service Unavailable", "exchange busy"));
            return;
          }
          if (reply->status() != wire::RpcStatus::RPC_OK) {
            respond(error("401 Unauthorized", "not signed in"));
            return;
          }
          const wire::AccountPage& page = reply->body().account();
          AccountView view{.v = kVersion,
                           .account = {.id = std::to_string(page.account_id()),
                                       .name = page.display_name().c_str(),
                                       .kind = std::string{kind_text(page.kind())}},
                           .cash = price_text(page.cash()),
                           .positions = {}};
          for (const wire::Position& position : page.positions()) {
            view.positions.push_back({.symbol = position.symbol().c_str(),
                                      .quantity = position.quantity(),
                                      .reserved = 0,
                                      .average_cost = std::nullopt});
          }
          respond({.status = "200 OK", .body = write(view), .headers = std::move(headers)});
        });
  }

  void guest(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    const std::string address = source(request);
    const std::string network = network_of(address);
    if (!may_make(by_address, address, options.guests_per_address) ||
        !may_make(by_network, network, options.guests_per_network)) {
      ApiResponse refused = error("429 Too Many Requests", "too many guest accounts from here");
      refused.headers.emplace_back("Retry-After", "3600");
      respond(std::move(refused));
      return;
    }
    by_address[address].push_back(now);
    by_network[network].push_back(now);

    wire::AccountChangeRequest create;
    create.action(wire::AccountAction::CREATE_GUEST);
    create.request_key(random_key());
    wire::ServiceRequest request_guest;
    request_guest.body().account_change(create);
    ask(std::move(request_guest), [this, respond](const wire::ServiceReply* made) {
      if (made == nullptr || made->status() != wire::RpcStatus::RPC_OK) {
        respond(error("503 Service Unavailable", "exchange busy"));
        return;
      }
      const std::uint64_t account_id = made->body().account_change().account_id();
      // The session: a token of the account's, which the data service keeps the hash of.
      const std::string token = new_session_token();
      wire::CredentialChangeRequest session;
      session.action(wire::CredentialAction::CREATE_API_TOKEN);
      session.request_key(random_key());
      session.account_id(account_id);
      session.secret(token.c_str());
      session.label("session");
      session.scope(wire::TokenScope::SCOPE_TRADE);
      wire::ServiceRequest request_session;
      request_session.body().credential_change(session);
      ask(std::move(request_session), [this, respond, account_id,
                                       token](const wire::ServiceReply* kept) {
        if (kept == nullptr || kept->status() != wire::RpcStatus::RPC_OK) {
          respond(error("503 Service Unavailable", "exchange busy"));
          return;
        }
        answer_with_account(account_id, respond,
                            {{"Set-Cookie", set_cookie(sign_session(token, options.session_secret),
                                                       kSessionSeconds)}});
      });
    });
  }

  void account(const ApiRequest& request, const ApiRespond& respond) {
    const auto secret = credential(request);
    if (!secret) {
      respond(error("401 Unauthorized", "not signed in"));
      return;
    }
    identify(*secret, respond,
             [this, respond](std::uint64_t account_id, std::uint64_t /*credential*/) {
               answer_with_account(account_id, respond, {});
             });
  }

  void logout(const ApiRequest& request, const ApiRespond& respond) {
    if (auto refused = forged(request)) {
      respond(std::move(*refused));
      return;
    }
    // Whoever it was, the browser's cookie goes.
    ApiResponse done{
        .status = "200 OK", .body = R"({"v":1})", .headers = {{"Set-Cookie", set_cookie("", 0)}}};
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

  [[nodiscard]] static std::uint64_t random_key() {
    std::uint64_t key = 0;
    randombytes_buf(&key, sizeof key);
    return key | 1U;
  }

  WebOptions options;
  fix::Asker* asker;
  std::int64_t now = 0;
  std::unordered_map<std::uint64_t, Question> questions;
  /// When guests were made, by address and by /24, within the last hour.
  std::map<std::string, std::deque<std::int64_t>, std::less<>> by_address;
  std::map<std::string, std::deque<std::int64_t>, std::less<>> by_network;
};

WebApi::WebApi(WebOptions options, fix::Asker& asker)
    : state_(std::make_unique<State>(std::move(options), asker)) {
  [[maybe_unused]] const int ready = sodium_init();
}

WebApi::~WebApi() = default;

void WebApi::handle(const ApiRequest& request, const ApiRespond& respond, std::int64_t now) {
  State& state = *state_;
  state.now = now;
  constexpr std::string_view kPrefix = "/api/v1";
  const std::string_view path = request.path.starts_with(kPrefix)
                                    ? std::string_view{request.path}.substr(kPrefix.size())
                                    : std::string_view{};
  if (path == "/auth/guest" && request.method == "POST") {
    state.guest(request, respond);
  } else if (path == "/account" && request.method == "GET") {
    state.account(request, respond);
  } else if (path == "/auth/logout" && request.method == "POST") {
    state.logout(request, respond);
  } else if (path == "/auth/guest" || path == "/account" || path == "/auth/logout") {
    ApiResponse refused = error("405 Method Not Allowed", "method not allowed");
    refused.headers.emplace_back("Allow", path == "/account" ? "GET" : "POST");
    respond(std::move(refused));
  } else {
    respond(error("404 Not Found", "not found"));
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
}

std::size_t WebApi::waiting() const noexcept { return state_->questions.size(); }

}  // namespace dse::gateway::api

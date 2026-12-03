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

#include "dse/gateway/api/history.hpp"
#include "dse/gateway/api/reference.hpp"
#include "dse/gateway/rate_limit.hpp"

namespace dse::gateway::api {
namespace {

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
      session.label(std::string{kSessionLabel}.c_str());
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

  // --- history (spec 08): each a page of what the data service keeps -----------------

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
    constexpr std::array<std::uint32_t, 4> kIntervals{1, 60, 300, 3600};
    if (!readable || std::ranges::find(kIntervals, interval) == kIntervals.end()) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    wire::HistoryRequest history;
    history.kind(wire::HistoryKind::CANDLES);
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
    if (period != "day" && period != "all") {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    const wire::LeaderboardPeriod which =
        period == "day" ? wire::LeaderboardPeriod::PERIOD_DAY : wire::LeaderboardPeriod::PERIOD_ALL;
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
    identify(
        *secret, [board](const ApiResponse& /*nobody*/) { board(0); },
        [board](std::uint64_t account_id, std::uint64_t /*credential*/) { board(account_id); });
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

  // --- what changes the account: reset, and the Developers page's credentials ---------

  /// Whose a request that changes the account is: a session of the
  /// exchange's own pages (spec 08, CSRF), or a token that may trade.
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

  /// The account's credentials of `kind` after `after`, a page at a time, onto `so_far`.
  void list_from(std::uint64_t account_id, wire::CredentialKind kind, std::uint64_t after,
                 Credentials so_far, int pages, const ApiRespond& respond) {
    wire::CredentialChangeRequest list;
    list.action(wire::CredentialAction::LIST_CREDENTIALS);
    list.request_key(random_key());
    list.account_id(account_id);
    list.credential_id(after);
    wire::ServiceRequest asked;
    asked.body().credential_change(list);
    ask(std::move(asked), [this, respond, account_id, kind, pages,
                           so_far = std::move(so_far)](const wire::ServiceReply* reply) mutable {
      if (reply == nullptr || reply->status() != wire::RpcStatus::RPC_OK ||
          reply->body()._d() != wire::RpcKind::CREDENTIAL_CHANGE) {
        respond(error("503 Service Unavailable", "exchange busy"));
        return;
      }
      const wire::CredentialPage& page = reply->body().credentials();
      std::uint64_t last = 0;
      for (const wire::CredentialInfo& info : page.credentials()) {
        last = info.credential_id();
        // A session is an API token too (spec 08); it is ended by logging out, not here.
        const bool session = info.kind() == wire::CredentialKind::API_TOKEN &&
                             std::string_view{info.label().c_str()} == kSessionLabel;
        if (info.kind() == kind && !info.revoked() && !session) {
          so_far.credentials.push_back(row_of(info));
        }
      }
      // An account has twenty that are not revoked, and those it revoked: a few pages.
      constexpr int kMostPages = 16;
      if (page.last_page() || last == 0 || pages + 1 >= kMostPages) {
        respond({.status = "200 OK", .body = write(so_far), .headers = {}});
      } else {
        list_from(account_id, kind, last, std::move(so_far), pages + 1, respond);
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
                         respond);
             });
  }

  void make(const ApiRequest& request, const ApiRespond& respond, wire::CredentialKind kind) {
    CredentialRequest wanted;
    constexpr glz::opts kRead{.error_on_unknown_keys = false};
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
              // Spec 06: an account has at most twenty that are not revoked.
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

  void revoke(const ApiRequest& request, const ApiRespond& respond) {
    std::uint64_t id = 0;
    const std::string text = query_value(request.query, "id").value_or(std::string{});
    const char* const end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, id);
    if (parsed.ec != std::errc{} || parsed.ptr != end || id == 0) {
      respond(error("400 Bad Request", "bad request"));
      return;
    }
    owner(request, respond, [this, respond, id](std::uint64_t account_id) {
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
    });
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

  /// Spec 13: how fast one address may ask what the core must answer.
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

  /// Addresses that have asked nothing for a minute are forgotten.
  void forget_idle() {
    constexpr std::int64_t kMinute = 60'000'000'000;
    if (now - swept_at < kMinute) {
      return;
    }
    swept_at = now;
    std::erase_if(rates, [&](const auto& entry) { return now - entry.second.seen >= kMinute; });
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
  struct Rate {
    RateLimiter limiter;
    std::int64_t seen = 0;
  };
  std::unordered_map<std::string, Rate> rates;
  std::int64_t swept_at = 0;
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
  struct Route {
    std::string_view path;
    std::string_view method;
    void (State::*handler)(const ApiRequest&, const ApiRespond&);
  };
  static constexpr std::array kRoutes{
      Route{.path = "/auth/guest", .method = "POST", .handler = &State::guest},
      Route{.path = "/auth/logout", .method = "POST", .handler = &State::logout},
      Route{.path = "/account", .method = "GET", .handler = &State::account},
      Route{.path = "/candles", .method = "GET", .handler = &State::candles},
      Route{.path = "/trades", .method = "GET", .handler = &State::trades},
      Route{.path = "/leaderboard", .method = "GET", .handler = &State::leaderboard},
      Route{.path = "/orders", .method = "GET", .handler = &State::orders},
      Route{.path = "/executions", .method = "GET", .handler = &State::executions},
      Route{.path = "/account/reset", .method = "POST", .handler = &State::reset},
      Route{.path = "/credentials/fix", .method = "GET", .handler = &State::fix_list},
      Route{.path = "/credentials/fix", .method = "POST", .handler = &State::fix_make},
      Route{.path = "/credentials/fix", .method = "DELETE", .handler = &State::revoke},
      Route{.path = "/credentials/tokens", .method = "GET", .handler = &State::token_list},
      Route{.path = "/credentials/tokens", .method = "POST", .handler = &State::token_make},
      Route{.path = "/credentials/tokens", .method = "DELETE", .handler = &State::revoke},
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
  } else if (!state.within_rate(state.source(request))) {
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

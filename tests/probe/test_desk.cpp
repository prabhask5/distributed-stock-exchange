// dse-test-desk: makes what a FIX test client needs and the web API will
// make when it exists: a guest account and a FIX credential of it. Configured
// like a service (DSE_DISCOVERY, DSE_DOMAIN_ID).
//
//   dse-test-desk trader <key> <password> [keep]   prints "<account id> <SenderCompID>"
//
// With `keep` the credential's orders are not cancelled when its session ends.
//
// `key` is a number of the caller's choosing, different for each trader.

#include <charconv>
#include <chrono>
#include <cstdio>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "dse/common/config.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"

namespace dse {
namespace {

constexpr std::chrono::seconds kPatience{30};

int fail(std::string_view text) {
  std::fputs(std::format("dse-test-desk: {}\n", text).c_str(), stderr);
  return 1;
}

/// Asks until it is answered or patience runs out.
std::optional<wire::ServiceReply> ask(dds::Writer<wire::ServiceRequest>& requests,
                                      dds::Reader<wire::ServiceReply>& replies,
                                      wire::ServiceRequest request, std::uint64_t key) {
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.requester_id(key);
  request.correlation_id(key);
  std::optional<wire::ServiceReply> answer;
  const auto deadline = std::chrono::steady_clock::now() + kPatience;
  while (!answer && std::chrono::steady_clock::now() < deadline) {
    [[maybe_unused]] const bool written = requests.write(request);
    if (replies.wait(std::chrono::milliseconds(500))) {
      replies.take([&](const wire::ServiceReply& reply) {
        if (reply.requester_id() == key && reply.correlation_id() == key &&
            reply.status() == wire::RpcStatus::RPC_OK) {
          answer = reply;
        }
      });
    }
  }
  return answer;
}

int trader(dds::Participant& participant, std::uint64_t key, const std::string& password,
           bool cancel_on_disconnect) {
  const std::vector<std::string> shard{dds::shard_partition(0)};
  auto requests = participant.writer(dds::kRpcRequests, shard.front());
  auto replies = participant.reader(dds::kRpcReplies, shard);
  if (!requests || !replies) {
    return fail(requests ? replies.error() : requests.error());
  }
  wire::AccountChangeRequest guest;
  guest.action(wire::AccountAction::CREATE_GUEST);
  guest.request_key(key);
  wire::ServiceRequest request;
  request.body().account_change(guest);
  const auto made = ask(*requests, *replies, request, key);
  if (!made) {
    return fail("no account was made");
  }
  const std::uint64_t account = made->body().account_change().account_id();

  wire::CredentialChangeRequest credential;
  credential.action(wire::CredentialAction::CREATE_FIX_CREDENTIAL);
  credential.request_key(key + 1);
  credential.account_id(account);
  credential.secret(password.c_str());
  credential.label("test");
  credential.cancel_on_disconnect(cancel_on_disconnect);
  request.body().credential_change(credential);
  const auto given = ask(*requests, *replies, request, key + 1);
  if (!given || given->body().credentials().credentials().empty()) {
    return fail("no credential was made");
  }
  std::fputs(std::format("{} {}\n", account,
                         given->body().credentials().credentials().front().identity().c_str())
                 .c_str(),
             stdout);
  return 0;
}

int run(int argc, char** argv) {
  const std::vector<std::string_view> arguments(argv + 1, argv + argc);
  std::uint64_t key = 0;
  const bool keep = arguments.size() == 4 && arguments[3] == "keep";
  if ((arguments.size() != 3 && !keep) || arguments[0] != "trader" ||
      std::from_chars(arguments[1].data(), arguments[1].data() + arguments[1].size(), key).ec !=
          std::errc{} ||
      key == 0) {
    std::fputs("usage: dse-test-desk trader <key> <password> [keep]\n", stderr);
    return 2;
  }
  const auto loaded = load_config(Component::fix_gateway, process_environment());
  if (!loaded) {
    for (const std::string& error : loaded.error()) {
      std::fputs(std::format("dse-test-desk: {}\n", error).c_str(), stderr);
    }
    return 2;
  }
  const auto participant = dds::Participant::create(dds::ParticipantOptions::from(loaded->config));
  if (!participant) {
    return fail(participant.error());
  }
  return trader(**participant, key, std::string{arguments[2]}, !keep);
}

}  // namespace
}  // namespace dse

int main(int argc, char** argv) { return dse::run(argc, argv); }

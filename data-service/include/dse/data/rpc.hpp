#pragma once

#include <chrono>
#include <cstdint>
#include <expected>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dse/data/credentials.hpp"
#include "dse/data/store.hpp"
#include "dse/dds/participant.hpp"
#include "dse/wire/rpc.hpp"

/// The data service's answers on `dse.rpc.reply.v1` to what gateways and
/// engines ask on `dse.rpc.request.v1` in its shard's partition (§ Messaging and § Data service).
namespace dse::data {

/// The answer to one request, worked out from the database. The reply has
/// the request's requester and correlation ids and a body of the request's
/// kind, whatever the status: a request asked twice is answered the same
/// twice. A kind of a later version of the contract is `RPC_INVALID`. `now`
/// (Unix nanoseconds) is the time of a change the request makes.
/// `checker` remembers the passwords it has verified; without one each is
/// verified the long way.
[[nodiscard]] wire::ServiceReply answer(Store& store, const wire::ServiceRequest& request,
                                        std::int64_t now = 0, CredentialChecker* checker = nullptr);

/// Whether a request is for a lease, which `answer_leases` takes.
[[nodiscard]] bool is_lease(const wire::ServiceRequest& request);

/// The answers to requests for leases, in their order: the same as `answer` gives to one after the
/// other, with one commit for all of them.
[[nodiscard]] std::vector<wire::ServiceReply> answer_leases(
    Store& store, std::span<const wire::ServiceRequest> requests, std::int64_t now);

class RpcServer {
 public:
  /// `copy` is 0 for the data service that leads, which answers everything; another answers what
  /// is only read and is asked of it by its number (`dds::copy_partition`).
  [[nodiscard]] static std::expected<std::unique_ptr<RpcServer>, std::string> create(
      dds::Participant& participant, Store& store, std::uint32_t shard, std::uint64_t copy = 0);

  RpcServer(const RpcServer&) = delete;
  RpcServer& operator=(const RpcServer&) = delete;
  RpcServer(RpcServer&&) = delete;
  RpcServer& operator=(RpcServer&&) = delete;
  ~RpcServer();

  /// Answers every request that has arrived, but begins no further one after `longest`. Returns
  /// how many.
  std::size_t poll(std::chrono::milliseconds longest = std::chrono::hours(1));

  /// Publishes the account events (`dse.account.v1`) that have not been:
  /// those of the changes just made, and at a start those a crash kept back.
  /// Returns how many there were.
  std::size_t publish_events();
  /// How many requests that may have an event to tell (account changes, leases) have come.
  [[nodiscard]] std::uint64_t account_changes() const noexcept;

  /// Wakes `waker` when a request arrives.
  void wake(dds::Waker& waker);

  /// Waits until a request is there; false after `timeout` without one.
  [[nodiscard]] bool wait(std::chrono::milliseconds timeout);

  /// How many askers, and readers of the answers, are matched now.
  [[nodiscard]] std::int32_t askers() const;
  [[nodiscard]] std::int32_t listeners() const;

  /// Replies the writer did not take.
  [[nodiscard]] std::uint64_t refused_replies() const noexcept;
  /// Requests answered since the start.
  [[nodiscard]] std::uint64_t answered() const noexcept;

 private:
  struct State;
  explicit RpcServer(std::unique_ptr<State> state);

  std::unique_ptr<State> state_;
};

}  // namespace dse::data

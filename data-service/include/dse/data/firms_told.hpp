#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>

#include "dse/data/store.hpp"
#include "dse/dds/participant.hpp"
#include "dse/wire/exec.hpp"

/// What the data service that leads tells the gateways of the simulated traders (§ Data service,
/// "The firms"): each firm's day and how people stand against them, when they have been counted,
/// and what everyone traded, a second at a time, as it is recorded.
namespace dse::data {

class FirmsTold {
 public:
  [[nodiscard]] static std::expected<std::unique_ptr<FirmsTold>, std::string> create(
      dds::Participant& participant);

  FirmsTold(const FirmsTold&) = delete;
  FirmsTold& operator=(const FirmsTold&) = delete;
  FirmsTold(FirmsTold&&) = delete;
  FirmsTold& operator=(FirmsTold&&) = delete;
  ~FirmsTold();

  /// An execution report, as it is recorded. One that is told again after a while away is not of
  /// the floor any more, which is what goes on now.
  void heard(const wire::ExecutionReport& report, std::int64_t now);
  /// Sends what was heard since the last time, once a second.
  void floor(std::int64_t now);
  /// Sends the figures and the results as the database has them.
  void say(Store& store, std::int64_t now);

 private:
  struct State;
  explicit FirmsTold(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::data

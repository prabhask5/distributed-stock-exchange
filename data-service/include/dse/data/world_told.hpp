#pragma once

#include <cstdint>
#include <expected>
#include <memory>
#include <string>

#include "dse/data/seed.hpp"
#include "dse/data/store.hpp"
#include "dse/dds/participant.hpp"
#include "dse/wire/exec.hpp"

/// What the data service that leads does about the world of the exchange (§ News): it keeps the
/// headlines it is asked for and lets them out, tells what is to be known of the companies, pauses
/// the whole market when the index falls, and tells of records and of the day that is over.
namespace dse::data {

class WorldTold {
 public:
  [[nodiscard]] static std::expected<std::unique_ptr<WorldTold>, std::string> create(
      dds::Participant& participant, Store& store, const Seed& reference);

  WorldTold(const WorldTold&) = delete;
  WorldTold& operator=(const WorldTold&) = delete;
  WorldTold(WorldTold&&) = delete;
  WorldTold& operator=(WorldTold&&) = delete;
  ~WorldTold();

  /// An execution report, as it is recorded.
  void heard(const wire::ExecutionReport& report, std::int64_t now);
  /// Called often: takes what was asked, and once a second does the rest.
  void turn(std::int64_t now);
  /// Whether companies have come, left or been split since this was last asked: the reference data
  /// is to be told again.
  [[nodiscard]] bool listing_changed();

 private:
  struct State;
  explicit WorldTold(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace dse::data

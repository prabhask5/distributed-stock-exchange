#pragma once

#include "dse/common/schedule.hpp"
#include "dse/wire/ref.hpp"

namespace dse::dds {

/// A market's trading day as its reference record has it (§ Messaging).
[[nodiscard]] inline trading::Schedule schedule_of(const wire::Schedule& said) {
  trading::Schedule schedule;
  schedule.kind = said.kind() == wire::ScheduleKind::REAL ? trading::ScheduleKind::real
                                                          : trading::ScheduleKind::compressed;
  schedule.closed_seconds = said.closed_seconds();
  schedule.pre_open_seconds = said.pre_open_seconds();
  schedule.continuous_seconds = said.continuous_seconds();
  schedule.closing_call_seconds = said.closing_call_seconds();
  schedule.closing_cutoff_seconds = said.closing_cutoff_seconds();
  for (const std::uint32_t day : said.holidays()) {
    if (schedule.holiday_count < schedule.holidays.size()) {
      schedule.holidays.at(schedule.holiday_count++) = day;
    }
  }
  return schedule;
}

}  // namespace dse::dds

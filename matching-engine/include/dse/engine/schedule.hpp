#pragma once

#include "dse/common/schedule.hpp"

/// The trading day as the engine names it: the schedule is shared with the
/// data service (`dse/common/schedule.hpp`).
namespace dse::engine {

using trading::kNanosecondsPerSecond;
using trading::opening_cross_time;
using trading::Phase;
using trading::phase_at;
using trading::PhaseWindow;
using trading::Schedule;
using trading::ScheduleKind;

}  // namespace dse::engine

#include "dse/gateway/sim/firms.hpp"

#include <array>
#include <format>

namespace dse::gateway::sim {
namespace {

/// The first of each kind, by `SmallKind`.
constexpr std::array<std::string_view, kSmallKinds> kFirstOnes{
    "dipqueen_dot",   "moonshot_milo", "papercut_pete", "patient_pru",
    "lunchbreak_lou", "whispers_wen",  "snarl_forever", "chartline_chidi",
    "pennyjar_jo",    "copycat_cass",  "allin_ali",     "monthly_mags",
};
/// What the others of a kind are called after.
constexpr std::array<std::string_view, kSmallKinds> kAfter{
    "dot", "milo", "pete", "pru", "lou", "wen", "fan", "chidi", "jo", "cass", "ali", "mags",
};
constexpr std::array<std::string_view, 9> kBefore{
    "quiet", "lucky", "salty", "rapid", "sleepy", "brave", "turbo", "sunny", "grumpy",
};

}  // namespace

std::string small_bot(std::size_t index) { return std::format("small-{:03}", index + 1); }

std::string small_name(std::size_t index) {
  const std::size_t kind = index % kSmallKinds;
  const std::size_t which = index / kSmallKinds;
  if (which == 0) {
    return std::string{kFirstOnes.at(kind)};
  }
  return std::format("{}_{}{}", kBefore.at((which - 1) % kBefore.size()), kAfter.at(kind),
                     10 + ((index * 7) % 89));
}

}  // namespace dse::gateway::sim

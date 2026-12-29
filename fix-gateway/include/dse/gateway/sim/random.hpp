#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <random>

namespace dse::gateway::sim {

/// Splits a 64-bit stream into numbers that are the same on every platform: the standard
/// library's distributions are not specified bit for bit, and this must be.
class Random {
 public:
  explicit Random(std::uint64_t seed) : engine_(seed) {}

  /// Uniform in [0, 1).
  double uniform() {
    constexpr int kBits = 53;
    return static_cast<double>(engine_() >> (64 - kBits)) * std::ldexp(1.0, -kBits);
  }
  /// Standard normal, by Box and Muller.
  double normal() {
    if (spare_) {
      spare_ = false;
      return saved_;
    }
    const double u = std::max(uniform(), 1e-300);
    const double v = uniform();
    const double radius = std::sqrt(-2 * std::log(u));
    saved_ = radius * std::sin(2 * std::numbers::pi * v);
    spare_ = true;
    return radius * std::cos(2 * std::numbers::pi * v);
  }
  /// True with probability `p`.
  bool chance(double p) { return uniform() < p; }
  /// Uniform in [low, high).
  double between(double low, double high) { return low + ((high - low) * uniform()); }
  /// Round lots from a heavy-tailed (Pareto, 1.5) distribution, 1 to `most`.
  std::int64_t lots(std::int64_t most) {
    const double u = std::max(uniform(), 1e-9);
    return std::clamp<std::int64_t>(static_cast<std::int64_t>(std::pow(u, -1 / 1.5)), 1, most);
  }

 private:
  std::mt19937_64 engine_;
  double saved_ = 0;
  bool spare_ = false;
};

}  // namespace dse::gateway::sim

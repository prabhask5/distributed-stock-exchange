#include "dse/data/realism.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <functional>
#include <numeric>

namespace dse::data {
namespace {

/// Fewer minutes than this say nothing.
constexpr std::size_t kFewest = 60;

[[nodiscard]] double mean(std::span<const double> values) {
  return values.empty() ? 0
                        : std::accumulate(values.begin(), values.end(), 0.0) /
                              static_cast<double>(values.size());
}

/// How alike two series are, from -1 to 1.
[[nodiscard]] double correlation(std::span<const double> a, std::span<const double> b) {
  const std::size_t n = std::min(a.size(), b.size());
  const double mean_a = mean(a.first(n));
  const double mean_b = mean(b.first(n));
  double both = 0;
  double only_a = 0;
  double only_b = 0;
  for (std::size_t i = 0; i < n; ++i) {
    both += (a[i] - mean_a) * (b[i] - mean_b);
    only_a += (a[i] - mean_a) * (a[i] - mean_a);
    only_b += (b[i] - mean_b) * (b[i] - mean_b);
  }
  return only_a > 0 && only_b > 0 ? both / std::sqrt(only_a * only_b) : 0;
}

/// The same series against itself, `lag` minutes later.
[[nodiscard]] double echo(std::span<const double> values, std::size_t lag) {
  return values.size() > lag ? correlation(values.first(values.size() - lag), values.subspan(lag))
                             : 0;
}

[[nodiscard]] std::vector<double> changes(std::span<const double> closes, std::size_t minutes) {
  std::vector<double> found;
  for (std::size_t i = minutes; i < closes.size(); i += minutes) {
    if (closes[i] > 0 && closes[i - minutes] > 0) {
      found.push_back(std::log(closes[i] / closes[i - minutes]));
    } else {
      found.push_back(0);
    }
  }
  return found;
}

/// How much more often than by chance alone a change is far from the usual: 3 by chance.
[[nodiscard]] double tails(std::span<const double> values) {
  const double middle = mean(values);
  double second = 0;
  double fourth = 0;
  for (const double value : values) {
    const double square = (value - middle) * (value - middle);
    second += square;
    fourth += square * square;
  }
  const auto n = static_cast<double>(values.size());
  return second > 0 ? (fourth / n) / ((second / n) * (second / n)) : 0;
}

[[nodiscard]] double median(std::vector<double> values) {
  if (values.empty()) {
    return 0;
  }
  const auto middle = values.begin() + static_cast<std::ptrdiff_t>(values.size() / 2);
  std::ranges::nth_element(values, middle);
  return *middle;
}

}  // namespace

std::vector<RealismFigure> realism_of(std::span<const SymbolDay> day) {
  std::vector<std::vector<double>> minutes;
  std::vector<std::vector<double>> fives;
  std::vector<double> tail;
  std::vector<double> memory;
  std::vector<double> nerves;
  std::vector<double> with_volume;
  std::vector<double> edges;
  std::vector<double> dollars;
  for (const SymbolDay& symbol : day) {
    if (symbol.fund || symbol.closes.size() < kFewest ||
        symbol.volumes.size() != symbol.closes.size()) {
      continue;
    }
    std::vector<double> one = changes(symbol.closes, 1);
    std::vector<double> sizes(one.size());
    std::ranges::transform(one, sizes.begin(), [](double change) { return std::abs(change); });
    tail.push_back(tails(one));
    memory.push_back(echo(one, 1));
    double calm = 0;
    constexpr std::size_t kLags = 10;
    for (std::size_t lag = 1; lag <= kLags; ++lag) {
      calm += echo(sizes, lag) / static_cast<double>(kLags);
    }
    nerves.push_back(calm);
    with_volume.push_back(correlation(sizes, std::span(symbol.volumes).subspan(1)));
    // The first and the last tenth of the day against its middle.
    const std::span<const double> volumes(symbol.volumes);
    const std::size_t tenth = volumes.size() / 10;
    const double middle = mean(volumes.subspan(tenth * 4, tenth * 2));
    if (middle > 0) {
      edges.push_back((mean(volumes.first(tenth)) + mean(volumes.last(tenth))) / 2 / middle);
    }
    dollars.push_back(symbol.dollars);
    fives.push_back(changes(symbol.closes, 5));
    minutes.push_back(std::move(one));
  }
  if (minutes.size() < 2) {
    return {};
  }
  std::vector<double> together;
  for (std::size_t a = 0; a < fives.size(); ++a) {
    for (std::size_t b = a + 1; b < fives.size(); ++b) {
      together.push_back(correlation(fives[a], fives[b]));
    }
  }
  std::ranges::sort(dollars, std::greater{});
  const double all = std::accumulate(dollars.begin(), dollars.end(), 0.0);
  const std::size_t fifth = std::max<std::size_t>(1, dollars.size() / 5);
  const double most = std::accumulate(
      dollars.begin(), dollars.begin() + static_cast<std::ptrdiff_t>(fifth), 0.0);
  return {
      // Big moves come far more often than by chance.
      {.id = "tails", .value = median(tail), .low = 4, .high = 200},
      // Whether a price rises says nothing of the next minute.
      {.id = "memory", .value = mean(memory), .low = -0.22, .high = 0.2},
      // Wild minutes follow wild minutes.
      {.id = "nerves", .value = mean(nerves), .low = 0.005, .high = 0.5},
      // More trades when the price moves.
      {.id = "volume", .value = mean(with_volume), .low = 0.15, .high = 0.85},
      // Companies rise and fall together, and not in step.
      {.id = "together", .value = mean(together), .low = 0.08, .high = 0.8},
      // The day begins and ends busy.
      {.id = "edges", .value = median(edges), .low = 1.4, .high = 6},
      // A fifth of the companies have most of the money that is traded.
      {.id = "giants", .value = all > 0 ? most / all : 0, .low = 0.45, .high = 0.97},
  };
}

}  // namespace dse::data

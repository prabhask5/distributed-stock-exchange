#include "dse/common/metrics.hpp"

#include <algorithm>
#include <cassert>
#include <format>

namespace dse {

namespace {

[[maybe_unused]] bool valid_metric_name(std::string_view name) {  // used by assertions
  const auto valid_char = [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           c == ':';
  };
  return !name.empty() && (name.front() < '0' || name.front() > '9') &&
         std::ranges::all_of(name, valid_char);
}

std::string escape(std::string_view text, bool quoted) {
  std::string escaped;
  escaped.reserve(text.size());
  for (const char c : text) {
    if (c == '\\') {
      escaped += "\\\\";
    } else if (c == '\n') {
      escaped += "\\n";
    } else if (c == '"' && quoted) {
      escaped += "\\\"";
    } else {
      escaped += c;
    }
  }
  return escaped;
}

std::string render_labels(const MetricLabels& labels) {
  if (labels.empty()) {
    return {};
  }
  std::string text = "{";
  for (const auto& [name, value] : labels) {
    assert(valid_metric_name(name));
    if (text.size() > 1) {
      text += ',';
    }
    text += std::format("{}=\"{}\"", name, escape(value, true));
  }
  text += '}';
  return text;
}

}  // namespace

Counter& MetricsRegistry::counter(std::string_view name, std::string_view help,
                                  const MetricLabels& labels) {
  return add(Kind::counter, name, help, labels).counter;
}

Gauge& MetricsRegistry::gauge(std::string_view name, std::string_view help,
                              const MetricLabels& labels) {
  return add(Kind::gauge, name, help, labels).gauge;
}

MetricsRegistry::Entry& MetricsRegistry::add(Kind kind, std::string_view name,
                                             std::string_view help, const MetricLabels& labels) {
  assert(valid_metric_name(name));
  std::string rendered = render_labels(labels);
  const std::scoped_lock lock(mutex_);
  // Asked for again, by a part of the service that was made anew: it goes on with the same one.
  for (Entry& known : entries_) {
    if (known.kind == kind && known.name == name && known.labels == rendered) {
      return known;
    }
  }
  Entry& entry = entries_.emplace_back();
  entry.kind = kind;
  entry.name = name;
  entry.help = escape(help, false);
  entry.labels = std::move(rendered);
  return entry;
}

std::string MetricsRegistry::render() const {
  const std::scoped_lock lock(mutex_);
  std::string text;
  std::string_view previous_name;
  for (const Entry& entry : entries_) {
    const bool is_counter = entry.kind == Kind::counter;
    if (entry.name != previous_name) {
      text += std::format("# HELP {} {}\n# TYPE {} {}\n", entry.name, entry.help, entry.name,
                          is_counter ? "counter" : "gauge");
      previous_name = entry.name;
    }
    if (is_counter) {
      text += std::format("{}{} {}\n", entry.name, entry.labels, entry.counter.value());
    } else {
      text += std::format("{}{} {}\n", entry.name, entry.labels, entry.gauge.value());
    }
  }
  return text;
}

}  // namespace dse

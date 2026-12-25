#include "dse/engine/outputs.hpp"

#include <algorithm>
#include <bit>

#include "dse/engine/book.hpp"

namespace dse::engine {

Outbox::Outbox(std::uint16_t market_id, std::size_t window, std::size_t gateways)
    : market_id_(market_id),
      reports_(window),
      market_data_(window),
      gateways_(std::bit_ceil(gateways * 2)) {}

Outbox::Gateway* Outbox::gateway(std::uint64_t gateway_id) noexcept {
  const std::size_t mask = gateways_.size() - 1;
  for (std::size_t slot = mix(gateway_id) & mask;; slot = (slot + 1) & mask) {
    Gateway& entry = gateways_[slot];
    if (entry.gateway_id == gateway_id) {
      return &entry;
    }
    if (entry.gateway_id == 0) {
      if (gateway_id == 0 || gateway_count_ * 2 >= gateways_.size()) {
        return &overflow_;
      }
      ++gateway_count_;
      entry.gateway_id = gateway_id;
      entry.stream_seq = begins_after_;
      return &entry;
    }
  }
}

const Outbox::Gateway* Outbox::find_gateway(std::uint64_t gateway_id) const noexcept {
  const std::size_t mask = gateways_.size() - 1;
  for (std::size_t slot = mix(gateway_id) & mask;; slot = (slot + 1) & mask) {
    const Gateway& entry = gateways_[slot];
    if (entry.gateway_id == gateway_id && gateway_id != 0) {
      return &entry;
    }
    if (entry.gateway_id == 0) {
      return nullptr;
    }
  }
}

std::uint64_t Outbox::execution_seq(std::uint64_t gateway_id) const noexcept {
  const Gateway* const found = find_gateway(gateway_id);
  return found != nullptr ? found->stream_seq : 0;
}

std::uint64_t Outbox::newest_of(std::uint64_t gateway_id) const noexcept {
  const Gateway* const found = find_gateway(gateway_id);
  return found != nullptr ? found->newest : 0;
}

const Numbered& Outbox::add(const OutputRecord& output) noexcept {
  const Report* const report = std::get_if<Report>(&output.body);
  Kept& kept = report != nullptr ? reports_ : market_data_;
  Slot& slot = kept.next();
  slot.numbered.market_seq = ++market_seq_;
  slot.numbered.output = output;
  if (report != nullptr) {
    Gateway& stream = *gateway(report->gateway_id);
    slot.numbered.stream_seq = ++stream.stream_seq;
    slot.numbered.report_seq = reports_before_ + kept.written;
    slot.previous = stream.newest;
    stream.newest = kept.written;
  } else {
    slot.numbered.report_seq = 0;
    slot.numbered.stream_seq = ++market_data_seq_;
    slot.previous = kept.written - 1;
  }
  return slot.numbered;
}

void Outbox::save(std::vector<std::byte>& out) const {
  const auto put = [&out](std::uint64_t value) {
    const auto bytes = std::as_bytes(std::span(&value, 1));
    out.insert(out.end(), bytes.begin(), bytes.end());
  };
  put(market_id_);
  put(begins_after_);
  put(market_seq_);
  put(market_data_seq_);
  put(gateway_count_);
  // In the order of their ids, so that the same counters save to the same bytes.
  std::vector<const Gateway*> counted;
  for (const Gateway& entry : gateways_) {
    if (entry.gateway_id != 0) {
      counted.push_back(&entry);
    }
  }
  std::ranges::sort(counted, {}, &Gateway::gateway_id);
  for (const Gateway* entry : counted) {
    put(entry->gateway_id);
    put(entry->stream_seq);
  }
  put(overflow_.stream_seq);
  put(report_seq());
}

bool Outbox::load(std::span<const std::byte>& in) {
  const auto get = [&in](std::uint64_t& value) {
    if (in.size() < sizeof value) {
      return false;
    }
    std::memcpy(&value, in.data(), sizeof value);
    in = in.subspan(sizeof value);
    return true;
  };
  std::uint64_t market_id = 0;
  std::uint64_t count = 0;
  if (market_seq_ != begins_after_ || !get(market_id) || market_id != market_id_ ||
      !get(begins_after_) || !get(market_seq_) || !get(market_data_seq_) || !get(count) ||
      count * 2 > gateways_.size()) {
    return false;
  }
  for (std::uint64_t i = 0; i < count; ++i) {
    std::uint64_t gateway_id = 0;
    std::uint64_t stream_seq = 0;
    if (!get(gateway_id) || gateway_id == 0 || !get(stream_seq)) {
      return false;
    }
    gateway(gateway_id)->stream_seq = stream_seq;
  }
  return get(overflow_.stream_seq) && get(reports_before_);
}

}  // namespace dse::engine

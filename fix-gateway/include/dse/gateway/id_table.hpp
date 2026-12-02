#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace dse::gateway {

/// Values by a 64-bit id that is never 0, in memory taken once: open
/// addressing, at most half full of what it holds. The gateway's orders come
/// and go by the million, and finding one must not allocate.
///
/// A slot whose value has gone keeps its id, so that searches go past it;
/// when those and the live ones fill three quarters, the table is made
/// again in a second array of the same size, which is why it has two.
template <class Value>
class IdTable {
 public:
  /// Room for `capacity` values at a time.
  explicit IdTable(std::size_t capacity)
      : capacity_(std::max<std::size_t>(capacity, 1)),
        slots_(std::bit_ceil(capacity_ * 2)),
        spare_(slots_.size()) {}

  [[nodiscard]] std::size_t size() const noexcept { return live_; }
  [[nodiscard]] bool full() const noexcept { return live_ >= capacity_; }

  [[nodiscard]] Value* find(std::uint64_t id) noexcept {
    Slot* const slot = locate(id);
    return slot != nullptr ? &slot->value : nullptr;
  }
  [[nodiscard]] const Value* find(std::uint64_t id) const noexcept {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): the search changes nothing
    return const_cast<IdTable*>(this)->find(id);
  }

  /// Puts `value` in under `id`, which must not be 0 nor there already.
  /// Nothing when the table is full.
  Value* insert(std::uint64_t id, const Value& value) noexcept {
    if (id == 0 || full()) {
      return nullptr;
    }
    if ((once_used_ + 1) * 4 > slots_.size() * 3) {
      make_again();
    }
    for (std::size_t slot = home(id, slots_.size());; slot = (slot + 1) & (slots_.size() - 1)) {
      Slot& candidate = slots_[slot];
      if (!candidate.live) {
        once_used_ += candidate.id == 0 ? 1 : 0;
        candidate = Slot{.id = id, .live = true, .value = value};
        ++live_;
        return &candidate.value;
      }
    }
  }

  void erase(std::uint64_t id) noexcept {
    if (Slot* const slot = locate(id)) {
      slot->live = false;
      --live_;
    }
  }

  /// Calls `visit(id, value)` for everything held.
  template <class Visit>
  void for_each(Visit visit) const {
    for (const Slot& slot : slots_) {
      if (slot.live) {
        visit(slot.id, slot.value);
      }
    }
  }

 private:
  struct Slot {
    std::uint64_t id = 0;
    bool live = false;
    Value value{};
  };

  [[nodiscard]] static std::size_t home(std::uint64_t id, std::size_t size) noexcept {
    // Ids count up: spread them, so that a run of ids is not a run of slots.
    return static_cast<std::size_t>((id * 0x9E3779B97F4A7C15ULL) >> 32U) & (size - 1);
  }

  [[nodiscard]] Slot* locate(std::uint64_t id) noexcept {
    for (std::size_t slot = home(id, slots_.size()), tries = 0; tries < slots_.size();
         slot = (slot + 1) & (slots_.size() - 1), ++tries) {
      Slot& candidate = slots_[slot];
      if (candidate.id == 0) {
        return nullptr;  // never used: the end of the run
      }
      if (candidate.live && candidate.id == id) {
        return &candidate;
      }
    }
    return nullptr;
  }

  void make_again() noexcept {
    std::ranges::fill(spare_, Slot{});
    for (const Slot& slot : slots_) {
      if (!slot.live) {
        continue;
      }
      std::size_t to = home(slot.id, spare_.size());
      while (spare_[to].live) {
        to = (to + 1) & (spare_.size() - 1);
      }
      spare_[to] = slot;
    }
    slots_.swap(spare_);
    once_used_ = live_;
  }

  std::size_t capacity_;
  std::size_t live_ = 0;
  std::size_t once_used_ = 0;
  std::vector<Slot> slots_;
  std::vector<Slot> spare_;
};

}  // namespace dse::gateway

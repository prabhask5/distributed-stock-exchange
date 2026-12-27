#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace dse::engine {

/// CRC-32C (Castagnoli) of `bytes`, the checksum of journal records and
/// snapshots (§ Matching engine). Uses the processor's CRC instructions when it has
/// them (SSE4.2 on x86-64, the CRC extension on arm64), a table otherwise.
[[nodiscard]] std::uint32_t crc32c(std::span<const std::byte> bytes) noexcept;

/// The table version, whatever the processor has; for tests of the other.
[[nodiscard]] std::uint32_t crc32c_portable(std::span<const std::byte> bytes) noexcept;

}  // namespace dse::engine

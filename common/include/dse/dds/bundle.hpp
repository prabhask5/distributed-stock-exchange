#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

#include "dse/dds/participant.hpp"
#include "dse/dds/wire.hpp"
#include "dse/wire/bundle.hpp"

/// Many messages in one sample (`wire::Bundle`, § Messaging). A sample costs whoever sends it a
/// datagram for each reader, and each reader a thread that wakes, whatever is in it; a message in a
/// bundle costs its bytes.
namespace dse::dds {

/// As many bytes of messages as a bundle holds. DDS cuts one that is longer than a datagram
/// (`DSE_DDS_MAX_MESSAGE`) into several, which is still one sample to write and to wake for.
inline constexpr std::size_t kBundleBytes = 8000;
/// The longest a single message can be.
inline constexpr std::size_t kLongestMessage = 1500;

/// Packs messages of the type `Support` supports and writes them.
template <class Support>
class Bundler {
 public:
  using Message = typename Support::type;

  Bundler() { bundle_.messages().reserve(kBundleBytes); }

  void writes_to(Writer<wire::Bundle> writer) noexcept { writer_ = writer; }
  [[nodiscard]] std::int32_t matched() const { return writer_.matched(); }

  /// Puts `message` in the bundle, after writing the one it does not fit in: a bundle has the
  /// reports of one gateway. Returns how many writes were refused.
  std::uint64_t add(const Message& message) noexcept {
    std::uint64_t gateway_id = 0;
    if constexpr (requires { message.gateway_id(); }) {
      gateway_id = message.gateway_id();
    }
    eprosima::fastdds::rtps::SerializedPayload_t payload;
    payload.data = encoded_.data();
    payload.max_size = static_cast<std::uint32_t>(encoded_.size());
    const bool whole = support_->serialize(
        &message, payload,
        eprosima::fastdds::dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION);
    payload.data = nullptr;  // it is not the payload's to free
    const std::uint32_t length = payload.length;
    if (!whole) {
      return 1;
    }
    std::uint64_t refused = 0;
    auto& messages = bundle_.messages();
    if (!messages.empty() &&
        (messages.size() + kLength + length > kBundleBytes || gateway_id != bundle_.gateway_id())) {
      refused = flush();
    }
    if (messages.empty()) {
      bundle_.market_id(message.market_id());
      if constexpr (requires { message.market_seq(); }) {
        bundle_.market_seq(message.market_seq());
        bundle_.stream_seq(message.stream_seq());
        bundle_.timestamp(message.timestamp());
      }
      bundle_.gateway_id(gateway_id);
    }
    for (std::size_t byte = 0; byte < kLength; ++byte) {
      messages.push_back(static_cast<std::uint8_t>(length >> (8 * byte)));
    }
    messages.insert(messages.end(), encoded_.begin(), encoded_.begin() + length);
    return refused;
  }

  /// Writes what is there. Returns how many writes were refused.
  std::uint64_t flush() noexcept {
    if (bundle_.messages().empty()) {
      return 0;
    }
    const bool written = writer_.write(bundle_);
    bundle_.messages().clear();
    return written ? 0 : 1;
  }

  static constexpr std::size_t kLength = 4;

 private:
  /// Apart, because a type support cannot be moved without allocating.
  std::unique_ptr<Support> support_ = std::make_unique<Support>();
  Writer<wire::Bundle> writer_;
  wire::Bundle bundle_;
  std::array<std::uint8_t, kLongestMessage> encoded_{};
};

/// Reads the messages out of the bundles of one topic.
template <class Support>
class BundleReader {
 public:
  using Message = typename Support::type;

  BundleReader() = default;
  explicit BundleReader(Reader<wire::Bundle> reader) noexcept : reader_(std::move(reader)) {}

  /// Hands every message of every bundle that has arrived to `handler(const Message&)`, in the
  /// order in which they were packed, and returns how many there were. What cannot be read, or is
  /// not `well_formed`, is counted in `malformed()` instead.
  template <class Handler>
  std::size_t take(Handler handler) {
    std::size_t count = 0;
    reader_.take([&](const wire::Bundle& bundle) { count += open(bundle, handler); });
    return count;
  }

  [[nodiscard]] std::uint64_t malformed() const noexcept { return malformed_; }
  [[nodiscard]] const Reader<wire::Bundle>& reader() const noexcept { return reader_; }
  [[nodiscard]] Reader<wire::Bundle>& reader() noexcept { return reader_; }

 private:
  template <class Handler>
  std::size_t open(const wire::Bundle& bundle, Handler& handler) {
    constexpr std::size_t kLength = Bundler<Support>::kLength;
    const auto& messages = bundle.messages();
    std::size_t count = 0;
    std::size_t at = 0;
    while (at < messages.size()) {
      std::size_t length = 0;
      if (messages.size() - at >= kLength) {
        for (std::size_t byte = 0; byte < kLength; ++byte) {
          length |= static_cast<std::size_t>(messages[at + byte]) << (8 * byte);
        }
        at += kLength;
      }
      if (length == 0 || length > messages.size() - at) {
        ++malformed_;  // where the next one begins is not known either
        break;
      }
      eprosima::fastdds::rtps::SerializedPayload_t payload;
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-const-cast): it is only read from
      payload.data = const_cast<std::uint8_t*>(messages.data() + at);
      payload.length = static_cast<std::uint32_t>(length);
      payload.max_size = payload.length;
      const bool whole = support_->deserialize(payload, &message_);
      payload.data = nullptr;  // it is not the payload's to free
      at += length;
      if (!whole || !well_formed(message_)) {
        ++malformed_;
        continue;
      }
      handler(std::as_const(message_));
      ++count;
    }
    return count;
  }

  Reader<wire::Bundle> reader_;
  /// Apart, because a type support cannot be moved without allocating.
  std::unique_ptr<Support> support_ = std::make_unique<Support>();
  Message message_;
  std::uint64_t malformed_ = 0;
};

}  // namespace dse::dds

#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "dse/dds/participant.hpp"

namespace dse::test {

/// A UDP port on loopback that was free a moment ago.
[[nodiscard]] std::uint16_t free_udp_port();

/// A DDS domain that no other test on this machine has while this process lives. A participant's
/// ports follow from its domain, and a participant that was killed leaves its ports to the next one
/// of the domain, with what its peers still send there (ARCHITECTURE.md, outside programs): with
/// two tests in one domain, one of them can then wait for ever for what went to the other. The
/// ports of the domains given out are below those of `free_port` and of the kernel.
[[nodiscard]] std::uint32_t own_domain();

/// Polls `condition` until it holds; false if it does not within `timeout`.
[[nodiscard]] bool eventually(const std::function<bool()>& condition,
                              std::chrono::milliseconds timeout = std::chrono::seconds(20));

/// A private DDS domain on loopback for one test: its own discovery server on
/// a free port, so nothing else on the machine can be discovered or disturbed.
class DdsLoopback {
 public:
  explicit DdsLoopback(DdsTransport transport = DdsTransport::udp);

  [[nodiscard]] const SocketAddress& server_address() const { return address_; }

  /// The options of a participant of this domain; change them before `join`.
  [[nodiscard]] dds::ParticipantOptions options(const std::string& name) const;

  /// A participant of this domain; the test fails if it cannot be made.
  [[nodiscard]] std::unique_ptr<dds::Participant> join(const std::string& name) const;
  [[nodiscard]] static std::unique_ptr<dds::Participant> join(dds::ParticipantOptions options);

  /// Starts a discovery server on `address` (the constructor started one on `server_address()`).
  [[nodiscard]] std::unique_ptr<dds::DiscoveryServer> start_server(
      const SocketAddress& address) const;
  void stop_server() { server_.reset(); }

 private:
  DdsTransport transport_;
  std::uint32_t domain_ = own_domain();
  SocketAddress address_;
  std::unique_ptr<dds::DiscoveryServer> server_;
};

/// Takes from `reader` until it has `count` samples or `timeout` passes.
template <class T>
[[nodiscard]] std::vector<T> collect(dds::Reader<T>& reader, std::size_t count,
                                     std::chrono::milliseconds timeout = std::chrono::seconds(20)) {
  std::vector<T> samples;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (samples.size() < count && std::chrono::steady_clock::now() < deadline) {
    if (reader.wait(std::chrono::milliseconds(50))) {
      reader.take([&](const T& sample) { samples.push_back(sample); });
    }
  }
  return samples;
}

}  // namespace dse::test

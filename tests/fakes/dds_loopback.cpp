#include "dds_loopback.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include <filesystem>
#include <format>
#include <stdexcept>
#include <thread>
#include <vector>

#include <fastdds/LibrarySettings.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>

namespace dse::test {

namespace {

/// A port of the loopback address that no socket of that type has, nor had a moment ago.
std::uint16_t free_port(int type) {
  const int fd = socket(AF_INET, type | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof address;
  if (fd < 0 || bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
      getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    throw std::runtime_error("no free port");
  }
  close(fd);
  return ntohs(address.sin_port);
}

}  // namespace

std::uint16_t free_udp_port() { return free_port(SOCK_DGRAM); }

std::uint32_t own_domain() {
  constexpr std::uint32_t kDomains = 49;  // the last one's ports begin at 7400 + 250 * 49 = 19650
  static std::vector<std::uint32_t> held;
  static auto next = static_cast<std::uint32_t>(::getpid());
  for (std::uint32_t tries = 0; tries < kDomains; ++tries) {
    const std::uint32_t domain = 1 + (next++ % kDomains);
    const auto path =
        std::filesystem::temp_directory_path() / std::format("dse-test-domain-{}", domain);
    // Held until this process ends, and by no program it starts.
    const int fd = ::open(path.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0666);
    if (fd < 0) {
      continue;
    }
    if (::flock(fd, LOCK_EX | LOCK_NB) == 0) {
      held.push_back(domain);
      return domain;
    }
    ::close(fd);
  }
  if (held.empty()) {
    throw std::runtime_error("no DDS domain is free");
  }
  // A process that had them all, a whole test program in one, begins again with its own.
  return held[next++ % held.size()];
}

bool eventually(const std::function<bool()>& condition, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (!condition()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return true;
}

namespace {

/// Fast DDS hands samples between participants of one process directly,
/// without any transport. A test's participants stand for separate processes,
/// so that is turned off: everything they exchange goes over the wire.
void use_the_wire() {
  eprosima::fastdds::LibrarySettings settings;
  settings.intraprocess_delivery = eprosima::fastdds::IntraprocessDeliveryType::INTRAPROCESS_OFF;
  // Refused once a participant exists, which only happens after the first loopback set it.
  eprosima::fastdds::dds::DomainParticipantFactory::get_instance()->set_library_settings(settings);
}

}  // namespace

DdsLoopback::DdsLoopback(DdsTransport transport)
    : transport_(transport),
      address_{.host = "127.0.0.1",
               .port = free_port(transport == DdsTransport::tcp ? SOCK_STREAM : SOCK_DGRAM)} {
  use_the_wire();
  // The port was free a moment ago; a test beside this one may have it by now.
  for (int tries = 0; server_ == nullptr; ++tries) {
    try {
      server_ = start_server(address_);
    } catch (const std::runtime_error&) {
      if (tries == 9) {
        throw;
      }
      address_.port = free_udp_port();
    }
  }
}

dds::ParticipantOptions DdsLoopback::options(const std::string& name) const {
  dds::ParticipantOptions options;
  options.domain_id = domain_;
  options.discovery = {address_};
  options.name = name;
  options.transport = transport_;
  return options;
}

std::unique_ptr<dds::Participant> DdsLoopback::join(const std::string& name) const {
  return join(options(name));
}

std::unique_ptr<dds::Participant> DdsLoopback::join(dds::ParticipantOptions options) {
  auto participant = dds::Participant::create(std::move(options));
  if (!participant) {
    throw std::runtime_error(participant.error());
  }
  return std::move(*participant);
}

std::unique_ptr<dds::DiscoveryServer> DdsLoopback::start_server(
    const SocketAddress& address) const {
  auto server = dds::DiscoveryServer::start(
      {.domain_id = domain_, .listen = address, .name = "discovery", .transport = transport_});
  if (!server) {
    throw std::runtime_error(server.error());
  }
  return std::move(*server);
}

}  // namespace dse::test

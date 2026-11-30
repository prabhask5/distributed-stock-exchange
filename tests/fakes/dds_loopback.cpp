#include "dds_loopback.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <stdexcept>
#include <thread>

#include <fastdds/LibrarySettings.hpp>
#include <fastdds/dds/domain/DomainParticipantFactory.hpp>

namespace dse::test {

std::uint16_t free_udp_port() {
  const int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  socklen_t length = sizeof address;
  if (fd < 0 || bind(fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 ||
      getsockname(fd, reinterpret_cast<sockaddr*>(&address), &length) != 0) {
    throw std::runtime_error("no free UDP port");
  }
  close(fd);
  return ntohs(address.sin_port);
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
    : transport_(transport), address_{.host = "127.0.0.1", .port = free_udp_port()} {
  use_the_wire();
  server_ = start_server(address_);
}

dds::ParticipantOptions DdsLoopback::options(const std::string& name) const {
  dds::ParticipantOptions options;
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
      {.listen = address, .name = "discovery", .transport = transport_});
  if (!server) {
    throw std::runtime_error(server.error());
  }
  return std::move(*server);
}

}  // namespace dse::test

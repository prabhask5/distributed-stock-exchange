#pragma once

#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace dse::test {

/// A WebSocket client with only what the tests need (RFC 6455): the opening
/// handshake, text and close frames out (masked, as a client's must be), and
/// frames in. Blocking, with reads that give up after a while.
class WsClient {
 public:
  WsClient(std::uint16_t port, std::string_view headers = "", std::string_view path = "/api/v1/ws")
      : fd_(::socket(AF_INET, SOCK_STREAM, 0)) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): the sockets API's own cast
    if (fd_ < 0 ||
        ::connect(fd_, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0) {
      return;
    }
    patience(2000);
    const std::string request = "GET " + std::string{path} +
                                " HTTP/1.1\r\nHost: test\r\nUpgrade: websocket\r\n"
                                "Connection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
                                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n" +
                                std::string{headers} + "\r\n";
    ::send(fd_, request.data(), request.size(), MSG_NOSIGNAL);
    // The answer's head, a byte at a time: what follows it is frames.
    while (!head_.ends_with("\r\n\r\n")) {
      char byte = 0;
      if (::recv(fd_, &byte, 1, 0) != 1) {
        break;
      }
      head_ += byte;
    }
    open_ = head_.starts_with("HTTP/1.1 101 ");
  }
  WsClient(const WsClient&) = delete;
  WsClient& operator=(const WsClient&) = delete;
  WsClient(WsClient&&) = delete;
  WsClient& operator=(WsClient&&) = delete;
  ~WsClient() { hang_up(); }

  /// The server answered the handshake with `101`.
  [[nodiscard]] bool open() const { return open_; }
  [[nodiscard]] const std::string& head() const { return head_; }

  /// How long a read waits before it gives up.
  void patience(int milliseconds) const {
    const timeval wait{.tv_sec = milliseconds / 1000,
                       .tv_usec = static_cast<suseconds_t>(milliseconds % 1000) * 1000};
    ::setsockopt(fd_, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
  }

  void say(std::string_view text) const { frame(0x1, text); }
  void say_goodbye() const { frame(0x8, ""); }
  void hang_up() {
    if (fd_ >= 0) {
      ::close(fd_);
      fd_ = -1;
    }
  }

  /// The next text message; nothing when the server closed the connection
  /// (`closed()` then says so) or nothing came in time.
  [[nodiscard]] std::optional<std::string> hear() {
    for (;;) {
      std::string header(2, '\0');
      if (!read(header)) {
        return std::nullopt;
      }
      const auto opcode = static_cast<unsigned char>(header[0]) & 0x0FU;
      std::uint64_t length = static_cast<unsigned char>(header[1]) & 0x7FU;
      if (length == 126 || length == 127) {
        std::string more(length == 126 ? 2 : 8, '\0');
        if (!read(more)) {
          return std::nullopt;
        }
        length = 0;
        for (const char byte : more) {
          length = (length << 8U) | static_cast<unsigned char>(byte);
        }
      }
      std::string payload(length, '\0');
      if (!read(payload)) {
        return std::nullopt;
      }
      if (opcode == 0x8) {
        closed_ = true;
        return std::nullopt;
      }
      if (opcode == 0x1) {
        return payload;
      }
    }
  }
  /// The server sent a close frame.
  [[nodiscard]] bool closed() const { return closed_; }

 private:
  void frame(unsigned char opcode, std::string_view payload) const {
    std::string bytes;
    bytes += static_cast<char>(0x80U | opcode);
    if (payload.size() < 126) {
      bytes += static_cast<char>(0x80U | payload.size());
    } else if (payload.size() <= 0xFFFF) {
      bytes += static_cast<char>(0x80U | 126U);
      bytes += static_cast<char>(payload.size() >> 8U);
      bytes += static_cast<char>(payload.size() & 0xFFU);
    } else {
      bytes += static_cast<char>(0x80U | 127U);
      for (int shift = 56; shift >= 0; shift -= 8) {
        bytes += static_cast<char>((payload.size() >> static_cast<unsigned>(shift)) & 0xFFU);
      }
    }
    // A mask of zeroes is a mask: the payload goes as it is.
    bytes.append(4, '\0');
    bytes.append(payload);
    ::send(fd_, bytes.data(), bytes.size(), MSG_NOSIGNAL);
  }

  [[nodiscard]] bool read(std::string& into) const {
    std::size_t have = 0;
    while (have < into.size()) {
      const ssize_t got = ::recv(fd_, into.data() + have, into.size() - have, 0);
      if (got <= 0) {
        return false;
      }
      have += static_cast<std::size_t>(got);
    }
    return true;
  }

  int fd_;
  std::string head_;
  bool open_ = false;
  bool closed_ = false;
};

}  // namespace dse::test

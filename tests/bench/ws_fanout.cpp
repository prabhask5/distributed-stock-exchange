// dse-ws-fanout: many WebSocket clients of one gateway, each following one book (spec 11),
// and how long a change of the book takes to reach all of them.
//
//   dse-ws-fanout <host:port> <symbol> <clients> <seconds>
//
// Every client connects, subscribes to `book:<symbol>:1` and reads. For each `book.update`
// (they are numbered) the time between the first client reading it and the last is the
// fan-out: what the gateway and the kernel need to get one message to everyone.
//
// Reading ten thousand sockets takes this program as long as writing them takes the
// gateway, so not every client is timed: one in ten is a *watcher*, read the moment its
// socket has something, on threads that do nothing else; the rest are the *crowd*, connected
// and subscribed like the watchers and read five times a second, enough to keep their
// sockets from filling. The watchers connect at the crowd's pace, so that they are spread
// through the order the gateway sends in, and the last connections of all are watchers: the
// spread among them is the spread among everyone to within a tenth. Prints
// `<name> <value> <unit>` lines for scripts/check-budgets.py.

#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/epoll.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <mutex>
#include <print>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

/// Two threads of watchers and two of the crowd; a watcher for every ten clients.
constexpr std::size_t kThreads = 4;
constexpr std::size_t kWatchEvery = 10;

std::int64_t now_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
      .count();
}

/// One message as the clients saw it: when the first had it, when the last, and how many.
struct Seen {
  std::int64_t first = 0;
  std::int64_t last = 0;
  std::size_t clients = 0;
};

/// What every thread adds to, under one lock taken once a batch of messages.
struct Tally {
  std::mutex mutex;
  std::unordered_map<std::uint64_t, Seen> by_seq;
  std::atomic<std::size_t> subscribed{0};
  /// Of those, the watchers and the crowd: the watchers keep to the crowd's pace.
  std::atomic<std::size_t> watching{0};
  std::atomic<std::size_t> crowd{0};
  std::atomic<std::size_t> failed{0};
  std::atomic<bool> measuring{false};
  std::atomic<bool> stopping{false};
};

struct Client {
  int fd = -1;
  enum class Step : std::uint8_t { connecting, upgrading, reading } step = Step::connecting;
  std::string in;
};

/// A client's text frame, masked as a client's must be (with a mask of zeros: the bytes as
/// they are).
std::string frame(std::string_view text) {
  std::string out;
  out.push_back(static_cast<char>(0x81));
  out.push_back(static_cast<char>(0x80U | text.size()));
  out.append(4, '\0');
  out.append(text);
  return out;
}

/// Takes the whole frames out of `in` and gives each text payload to `each`.
template <class Each>
void frames(std::string& in, Each each) {
  std::size_t at = 0;
  while (in.size() - at >= 2) {
    const auto first = static_cast<unsigned char>(in[at]);
    std::size_t length = static_cast<unsigned char>(in[at + 1]) & 0x7FU;
    std::size_t head = 2;
    if (length == 126) {
      if (in.size() - at < 4) {
        break;
      }
      length = (static_cast<std::size_t>(static_cast<unsigned char>(in[at + 2])) << 8U) |
               static_cast<unsigned char>(in[at + 3]);
      head = 4;
    } else if (length == 127) {
      if (in.size() - at < 10) {
        break;
      }
      length = 0;
      for (std::size_t i = 2; i < 10; ++i) {
        length = (length << 8U) | static_cast<unsigned char>(in[at + i]);
      }
      head = 10;
    }
    if (in.size() - at < head + length) {
      break;
    }
    if ((first & 0x0FU) == 0x1U) {
      each(std::string_view{in}.substr(at + head, length));
    }
    at += head + length;
  }
  in.erase(0, at);
}

/// The `seq` of a `book.update`; 0 for any other message.
std::uint64_t update_seq(std::string_view message) {
  if (message.find(R"("type":"book.update")") == std::string_view::npos) {
    return 0;
  }
  const auto at = message.find(R"("seq":)");
  if (at == std::string_view::npos) {
    return 0;
  }
  std::uint64_t seq = 0;
  std::from_chars(message.data() + at + 6, message.data() + message.size(), seq);
  return seq;
}

void run_clients(const sockaddr_in& address, const std::string& host, const std::string& symbol,
                 std::size_t count, bool watch, std::size_t crowd_total, Tally& tally) {
  const int poller = ::epoll_create1(0);
  std::vector<Client> clients(count);
  const std::string upgrade = "GET /api/v1/ws HTTP/1.1\r\nHost: " + host +
                              "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                              "Sec-WebSocket-Version: 13\r\n"
                              "Sec-WebSocket-Key: ZmFrZWZha2VmYWtlZmFrZQ==\r\n\r\n";
  const std::string subscribe =
      frame(R"({"type":"subscribe","v":1,"id":"s","channels":["book:)" + symbol + R"(:1"]})");
  // A few hundred at a time: the listener's queue of connections not yet taken is short.
  std::size_t started = 0;
  std::size_t connecting = 0;
  constexpr std::size_t kAtOnce = 200;
  std::vector<epoll_event> events(1024);
  std::unordered_map<std::uint64_t, Seen> mine;
  // The crowd's sockets, once subscribed: read now and then, not when they have something.
  std::vector<std::size_t> lazy;
  Clock::time_point drained = Clock::now();
  // The last few watchers wait for the whole crowd: they are the last the gateway sends to.
  constexpr std::size_t kLast = 8;
  const auto may_start = [&] {
    if (!watch) {
      return true;
    }
    const std::size_t there = tally.crowd.load(std::memory_order_relaxed);
    if (started + kLast >= count) {
      return there >= crowd_total;
    }
    // As far through its own as the crowd is through its.
    return crowd_total == 0 || started * crowd_total <= (there + kAtOnce) * count;
  };
  while (!tally.stopping.load(std::memory_order_relaxed)) {
    if (!watch && Clock::now() - drained >= std::chrono::milliseconds(200)) {
      drained = Clock::now();
      std::array<char, 65'536> scratch{};
      for (const std::size_t index : lazy) {
        Client& client = clients[index];
        if (client.fd < 0) {
          continue;
        }
        const ssize_t got = ::recv(client.fd, scratch.data(), scratch.size(), 0);
        if (got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
          ::close(std::exchange(client.fd, -1));
          ++tally.failed;
        }
      }
    }
    while (started < count && connecting < kAtOnce && may_start()) {
      Client& client = clients[started];
      client.fd = ::socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
      if (client.fd < 0) {
        // No socket to be had (descriptors): this client is one that failed.
        ++started;
        ++tally.failed;
        continue;
      }
      const int yes = 1;
      ::setsockopt(client.fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
      // Not connected yet (`EINPROGRESS`) is what is expected; anything else shows as an
      // error on the socket when it is polled.
      // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
      if (::connect(client.fd, reinterpret_cast<const sockaddr*>(&address), sizeof address) != 0 &&
          errno != EINPROGRESS) {
        ::close(std::exchange(client.fd, -1));
        ++started;
        ++tally.failed;
        continue;
      }
      epoll_event event{.events = EPOLLOUT, .data = {.u64 = started}};
      ::epoll_ctl(poller, EPOLL_CTL_ADD, client.fd, &event);
      ++started;
      ++connecting;
    }
    const int ready = ::epoll_wait(poller, events.data(), static_cast<int>(events.size()), 50);
    const std::int64_t at = now_ns();
    for (int i = 0; i < ready; ++i) {
      Client& client = clients[events[static_cast<std::size_t>(i)].data.u64];
      if (client.fd < 0) {
        continue;
      }
      if (client.step == Client::Step::connecting) {
        if (::send(client.fd, upgrade.data(), upgrade.size(), MSG_NOSIGNAL) !=
            static_cast<ssize_t>(upgrade.size())) {
          ::close(std::exchange(client.fd, -1));
          ++tally.failed;
          --connecting;
          continue;
        }
        client.step = Client::Step::upgrading;
        epoll_event event{.events = EPOLLIN,
                          .data = {.u64 = events[static_cast<std::size_t>(i)].data.u64}};
        ::epoll_ctl(poller, EPOLL_CTL_MOD, client.fd, &event);
        continue;
      }
      std::array<char, 16'384> buffer{};
      const ssize_t got = ::recv(client.fd, buffer.data(), buffer.size(), 0);
      if (got == 0 || (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
        ::close(std::exchange(client.fd, -1));
        ++tally.failed;
        connecting -= client.step == Client::Step::reading ? 0 : 1;
        continue;
      }
      if (got < 0) {
        continue;
      }
      client.in.append(buffer.data(), static_cast<std::size_t>(got));
      if (client.step == Client::Step::upgrading) {
        const auto end = client.in.find("\r\n\r\n");
        if (end == std::string::npos) {
          continue;
        }
        if (!client.in.starts_with("HTTP/1.1 101") ||
            ::send(client.fd, subscribe.data(), subscribe.size(), MSG_NOSIGNAL) !=
                static_cast<ssize_t>(subscribe.size())) {
          ::close(std::exchange(client.fd, -1));
          ++tally.failed;
          --connecting;
          continue;
        }
        client.in.erase(0, end + 4);
        client.step = Client::Step::reading;
        --connecting;
        ++tally.subscribed;
        ++(watch ? tally.watching : tally.crowd);
        if (!watch) {
          // From here it is read by the clock.
          ::epoll_ctl(poller, EPOLL_CTL_DEL, client.fd, nullptr);
          lazy.push_back(events[static_cast<std::size_t>(i)].data.u64);
          client.in.clear();
          continue;
        }
      }
      frames(client.in, [&](std::string_view message) {
        if (!tally.measuring.load(std::memory_order_relaxed)) {
          return;
        }
        if (const std::uint64_t seq = update_seq(message); seq != 0) {
          Seen& seen = mine[seq];
          seen.first = seen.clients == 0 ? at : std::min(seen.first, at);
          seen.last = std::max(seen.last, at);
          ++seen.clients;
        }
      });
    }
  }
  const std::scoped_lock lock(tally.mutex);
  for (const auto& [seq, seen] : mine) {
    Seen& all = tally.by_seq[seq];
    all.first = all.clients == 0 ? seen.first : std::min(all.first, seen.first);
    all.last = std::max(all.last, seen.last);
    all.clients += seen.clients;
  }
  for (const Client& client : clients) {
    if (client.fd >= 0) {
      ::close(client.fd);
    }
  }
  ::close(poller);
}

int run(int argc, char** argv) {
  if (argc != 5) {
    std::println(stderr, "usage: dse-ws-fanout <host:port> <symbol> <clients> <seconds>");
    return 2;
  }
  const std::string where = argv[1];
  const std::string symbol = argv[2];
  const std::size_t count = std::stoul(argv[3]);
  const long seconds = std::stol(argv[4]);  // NOLINT(google-runtime-int): std::stol's type
  const auto colon = where.rfind(':');
  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_port = htons(static_cast<std::uint16_t>(std::stoul(where.substr(colon + 1))));
  if (::inet_pton(AF_INET, where.substr(0, colon).c_str(), &address.sin_addr) != 1) {
    std::println(stderr, "dse-ws-fanout: {} is not an address", where);
    return 2;
  }
  // A socket a client: more files than a shell usually allows.
  rlimit files{};
  ::getrlimit(RLIMIT_NOFILE, &files);
  files.rlim_cur = files.rlim_max;
  ::setrlimit(RLIMIT_NOFILE, &files);

  Tally tally;
  std::vector<std::thread> threads;
  const std::size_t watchers = std::max<std::size_t>(count / kWatchEvery, 2);
  const std::size_t crowd = count - watchers;
  for (std::size_t i = 0; i < kThreads; ++i) {
    const bool watch = i < kThreads / 2;
    const std::size_t of = watch ? watchers : crowd;
    const std::size_t share = (of / 2) + (i % 2 < of % 2 ? 1 : 0);
    threads.emplace_back(
        [&, share, watch] { run_clients(address, where, symbol, share, watch, crowd, tally); });
  }
  // Until everyone is subscribed (or has failed), then the measuring.
  const auto deadline = Clock::now() + std::chrono::seconds(120);
  while (tally.subscribed + tally.failed < count && Clock::now() < deadline) {
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
  const std::size_t subscribed = tally.subscribed;
  const std::size_t watching = tally.watching;
  std::println(stderr, "dse-ws-fanout: {} of {} clients subscribed, {} of them timed", subscribed,
               count, watching);
  tally.measuring = true;
  std::this_thread::sleep_for(std::chrono::seconds(seconds));
  tally.stopping = true;
  for (std::thread& thread : threads) {
    thread.join();
  }

  // The messages everyone had; the first and the last of the run may have been cut by its
  // edges and are left out with the rest that not everyone had.
  std::vector<std::int64_t> spreads;
  for (const auto& [seq, seen] : tally.by_seq) {
    if (seen.clients == watching) {
      spreads.push_back(seen.last - seen.first);
    }
  }
  std::ranges::sort(spreads);
  const auto at = [&](double part) {
    return spreads.empty()
               ? 0.0
               : static_cast<double>(spreads[std::min(
                     spreads.size() - 1,
                     static_cast<std::size_t>(part * static_cast<double>(spreads.size())))]) /
                     1'000'000.0;
  };
  std::println("gateway.ws.clients {} clients", subscribed);
  std::println("gateway.ws.updates {} updates", spreads.size());
  std::println("gateway.ws.fanout.p50 {:.2f} ms", at(0.50));
  std::println("gateway.ws.fanout.p99 {:.2f} ms", at(0.99));
  return subscribed == count && !spreads.empty() ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    return run(argc, argv);
  } catch (const std::exception&) {
    return 2;
  }
}

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/topics.hpp"
#include "process.hpp"

// Spec 03: a process that is killed and started again hears its peers, whatever it was doing
// when it was killed.
//
// On one host they write to each other through shared memory, and a new process takes over the
// port a killed one had. If the killed one was busy with a message at that moment, nothing in
// the port showed that it was dead: its peers went on writing to what the new process had
// replaced, for good (Fast DDS 3.6.3; deploy/vcpkg-ports/fastdds has the patch). The data
// service then recorded nothing more, about once in twenty kills. Here the reader is flooded,
// so that it is busy at most of the kills.

namespace dse {
namespace {

using test::Process;

constexpr int kKills = 12;

TEST(DdsRecovery, AReaderKilledWhileItReadsHearsItsWriterWhenItIsBack) {
  const std::string discovery = "127.0.0.1:" + std::to_string(test::free_port());
  std::map<std::string, std::string> environment{
      {"DSE_DISCOVERY", discovery},
      {"DSE_DISCOVERY_SERVER", discovery},
      {"DSE_DOMAIN_ID", std::to_string(test::own_domain())}};
  const Process server(DSE_DDS_PROBE_BINARY, {"server"}, environment);
  environment["DSE_DISCOVERY_SERVER"] = "off";
  const Process writer(DSE_DDS_PROBE_BINARY, {"flood"}, environment);

  std::mt19937 random(7);
  std::vector<std::chrono::steady_clock::duration> until_heard;
  for (int life = 0; life <= kKills; ++life) {
    Process reader(DSE_DDS_PROBE_BINARY, {"drink"}, environment);
    const auto started = std::chrono::steady_clock::now();
    const auto deadline = started + std::chrono::seconds(20);
    while (!reader.standard_output().contains("heard") &&
           std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_TRUE(reader.standard_output().contains("heard"))
        << "life " << life << " heard nothing: " << reader.standard_error()
        << writer.standard_error();
    until_heard.push_back(std::chrono::steady_clock::now() - started);
    std::this_thread::sleep_for(std::chrono::milliseconds(random() % 200));
    reader.send_signal(SIGKILL);
    ASSERT_EQ(reader.wait_for_exit(std::chrono::seconds(20)), 128 + SIGKILL);
  }
  // Without the patch most are heard in the end, after the peers have found the port dead: three
  // seconds, where it is a third of one with it.
  const auto middle = until_heard.begin() + kKills / 2;
  std::ranges::nth_element(until_heard, middle);
  EXPECT_LT(*middle, std::chrono::milliseconds(1500));
}

// Spec 03: a process that stood still for longer than its lease is there again, and what its peers
// have of it from before does not hold them up.
//
// Whoever reads it lets go of its writer when the lease ends, and keeps what has come and was not
// taken yet. When the writer is there again it sends what it takes to be unheard, and some of
// that is then there twice. Taking the second of two like that never came back (Fast DDS 3.6.3;
// deploy/vcpkg-ports/fastdds has the patch): a data service that stood still for good.
TEST(DdsRecovery, AReaderOfAWriterThatStoodStillTakesWhatIsThereTwice) {
  const std::string discovery = "127.0.0.1:" + std::to_string(test::free_port());
  const std::uint32_t domain = test::own_domain();
  std::map<std::string, std::string> environment{{"DSE_DISCOVERY", discovery},
                                                 {"DSE_DISCOVERY_SERVER", discovery},
                                                 {"DSE_DOMAIN_ID", std::to_string(domain)}};
  const Process server(DSE_DDS_PROBE_BINARY, {"server"}, environment);
  environment["DSE_DISCOVERY_SERVER"] = "off";
  Process writer(DSE_DDS_PROBE_BINARY, {"flood"}, environment);

  dds::ParticipantOptions options;
  options.domain_id = domain;
  options.discovery = {parse_socket_address(discovery).value()};
  options.name = "reader";
  const auto participant = dds::Participant::create(options).value();
  const std::vector<std::string> partition{dds::market_partition(1)};
  auto reader = participant->reader(dds::kExecutionReports, partition).value();
  std::atomic<std::size_t> heard = 0;
  // The writer never pauses, and on a crowded machine it is faster than this: a take that ends
  // only when nothing is left would go on for ever by itself. More than can be waiting is enough.
  constexpr std::size_t kMost = 20'000;
  const auto take = [&] {
    // A take that never comes back must not hold up the test for ever.
    std::atomic<bool> back{false};
    std::thread watch([&] {
      for (int i = 0; i < 200 && !back; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      if (!back) {
        GTEST_LOG_(FATAL) << "a take has not come back for 20 s, after " << heard << " in all";
      }
    });
    reader.take([&](const wire::ExecutionReport&) { ++heard; }, kMost);
    back = true;
    watch.join();
  };
  for (int freeze = 0; freeze < 3; ++freeze) {
    const std::size_t before = heard;
    ASSERT_TRUE(test::eventually([&] {
      take();
      return heard > before + 1'000;
    })) << writer.standard_error();
    // Busy with something else while the writer stands still.
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    writer.send_signal(SIGSTOP);
    std::this_thread::sleep_for(std::chrono::milliseconds(6'500));
    writer.send_signal(SIGCONT);
    std::this_thread::sleep_for(std::chrono::seconds(2));
    take();
  }
}

// Spec 03: a process that dies together with the discovery server that spoke of it is let go of,
// and does not stay matched for good with every sample kept for it.
//
// Whoever is a server watches the processes that come to it, and a client watches its servers;
// of anybody else both know from a server. Fast DDS 3.6.3 left it at that when the server was
// gone, and a server that had heard of a process from another before the process itself came to
// it never watched it (deploy/vcpkg-ports/fastdds has the patch): a data service kept a gateway
// that was long dead, and stopped answering all of them once 8,192 answers waited for it.
struct Peers {
  std::string first = "127.0.0.1:" + std::to_string(test::free_port());
  std::string second = "127.0.0.1:" + std::to_string(test::free_port());
  std::uint32_t domain = test::own_domain();

  [[nodiscard]] std::map<std::string, std::string> environment(const std::string& discovery,
                                                               const std::string& serve) const {
    return {{"DSE_DISCOVERY", discovery},
            {"DSE_DISCOVERY_SERVER", serve},
            {"DSE_DOMAIN_ID", std::to_string(domain)}};
  }

  /// Someone who lets go of a silent peer after a second.
  [[nodiscard]] dds::ParticipantOptions options() const {
    dds::ParticipantOptions made;
    made.domain_id = domain;
    made.name = "survivor";
    made.lease = std::chrono::seconds(1);
    return made;
  }
};

TEST(DdsRecovery, AServerLetsGoOfWhoDiedWithTheOtherServer) {
  // One that comes to both servers, and one that only ever came to the other.
  for (const bool both : {true, false}) {
    const Peers peers;
    const std::string either = peers.first + "," + peers.second;
    Process other(DSE_DDS_PROBE_BINARY, {"server"}, peers.environment(peers.first, peers.first));
    Process client(DSE_DDS_PROBE_BINARY, {"drink"},
                   peers.environment(both ? either : peers.first, "off"));
    std::this_thread::sleep_for(std::chrono::seconds(1));
    // It stands still for a moment, so that the other server is the first to speak of it.
    client.send_signal(SIGSTOP);

    dds::ParticipantOptions options = peers.options();
    options.discovery = {parse_socket_address(peers.first).value(),
                         parse_socket_address(peers.second).value()};
    options.serve = parse_socket_address(peers.second).value();
    const auto survivor = dds::Participant::create(options).value();
    auto reports = survivor->writer(dds::kExecutionReports, dds::market_partition(1)).value();
    ASSERT_TRUE(test::eventually([&] { return reports.matched() == 1; }))
        << survivor->peers() << " of them, " << survivor->discovery_servers() << " servers";
    client.send_signal(SIGCONT);
    // It has come to this server too after this, if it does.
    std::this_thread::sleep_for(std::chrono::seconds(2));

    client.send_signal(SIGKILL);
    other.send_signal(SIGKILL);
    EXPECT_TRUE(test::eventually([&] { return reports.matched() == 0; }))
        << (both ? "one that came to both" : "one that came to the other") << ", "
        << survivor->peers() << " left";
    EXPECT_EQ(survivor->peers(), 0);
  }
}

TEST(DdsRecovery, AServerKeepsWhoIsStillThereWhenTheOtherServerDies) {
  const Peers peers;
  Process other(DSE_DDS_PROBE_BINARY, {"server"}, peers.environment(peers.first, peers.first));
  const Process client(DSE_DDS_PROBE_BINARY, {"drink"},
                       peers.environment(peers.first + "," + peers.second, "off"));
  std::this_thread::sleep_for(std::chrono::seconds(1));

  dds::ParticipantOptions options = peers.options();
  options.discovery = {parse_socket_address(peers.first).value(),
                       parse_socket_address(peers.second).value()};
  options.serve = parse_socket_address(peers.second).value();
  const auto survivor = dds::Participant::create(options).value();
  auto reports = survivor->writer(dds::kExecutionReports, dds::market_partition(1)).value();
  ASSERT_TRUE(test::eventually([&] { return reports.matched() == 1; }));

  other.send_signal(SIGKILL);
  // Six leases without anybody who speaks of it, and its own.
  for (int i = 0; i < 160; ++i) {
    ASSERT_EQ(reports.matched(), 1) << "let go of after " << i << " tenths of a second";
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
  }
}

TEST(DdsRecovery, AClientLetsGoOfWhoDiedWithTheOnlyServerAndKeepsWhoDidNot) {
  const Peers peers;
  const auto of_a_server = peers.environment(peers.first, peers.first);
  const auto of_a_client = peers.environment(peers.first, "off");
  Process server(DSE_DDS_PROBE_BINARY, {"server"}, of_a_server);
  Process dies(DSE_DDS_PROBE_BINARY, {"drink"}, of_a_client);
  const Process lives(DSE_DDS_PROBE_BINARY, {"drink"}, of_a_client);

  dds::ParticipantOptions options = peers.options();
  options.discovery = {parse_socket_address(peers.first).value()};
  const auto survivor = dds::Participant::create(options).value();
  auto reports = survivor->writer(dds::kExecutionReports, dds::market_partition(1)).value();
  ASSERT_TRUE(test::eventually([&] { return reports.matched() == 2; }));

  dies.send_signal(SIGKILL);
  server.send_signal(SIGKILL);
  // With no server there is nobody to say who is there: nobody is let go of.
  std::this_thread::sleep_for(std::chrono::seconds(9));
  EXPECT_EQ(reports.matched(), 2);

  const Process successor(DSE_DDS_PROBE_BINARY, {"server"}, of_a_server);
  EXPECT_TRUE(test::eventually([&] { return reports.matched() == 1; }));
  // The one that is there was spoken of by the new server, and stays.
  std::this_thread::sleep_for(std::chrono::seconds(9));
  EXPECT_EQ(reports.matched(), 1);
  EXPECT_FALSE(lives.standard_output().contains("heard"));
  EXPECT_TRUE(test::eventually([&] {
    EXPECT_TRUE(reports.write(wire::ExecutionReport{}));
    return lives.standard_output().contains("heard");
  }));
}

}  // namespace
}  // namespace dse

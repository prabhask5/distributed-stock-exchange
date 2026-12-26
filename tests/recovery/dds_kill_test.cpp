#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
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
  std::size_t heard = 0;
  const auto take = [&] {
    // A take that never comes back must not hold up the test for ever.
    std::atomic<bool> back{false};
    std::thread watch([&] {
      for (int i = 0; i < 200 && !back; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
      if (!back) {
        std::fputs("a take has not come back for 20 s\n", stderr);
        std::abort();
      }
    });
    heard += reader.take([](const wire::ExecutionReport&) {});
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

}  // namespace
}  // namespace dse

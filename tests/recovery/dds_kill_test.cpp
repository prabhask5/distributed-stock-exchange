#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <csignal>
#include <map>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "dds_loopback.hpp"
#include "process.hpp"

// Spec 03: a process that is killed and started again hears its peers, whatever it was doing
// when it was killed.
//
// On one host they write to each other through shared memory, and a new process takes over the
// port a killed one had. If the killed one was busy with a message at that moment, nothing in
// the port showed that it was dead: its peers went on writing to what the new process had
// replaced, for good (Fast DDS 3.6.2; deploy/vcpkg-ports/fastdds has the patch). The data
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

}  // namespace
}  // namespace dse

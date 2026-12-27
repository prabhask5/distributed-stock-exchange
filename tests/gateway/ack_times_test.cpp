#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <vector>

#include "dse/gateway/ack_times.hpp"

// § Web API: how long an engine took to acknowledge the gateway's last orders, which the terminal's
// How it works page shows.

namespace dse::gateway {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

TEST(AckTimes, KeepsMicrosecondsAndPassesOverWhatIsNoMeasure) {
  AckTimes times;
  EXPECT_THAT(times.kept(), IsEmpty());
  times.add(74'900);
  times.add(-1);  // the clock was set back
  times.add(AckTimes::kLongest + 1);
  times.add(2'200'000);
  EXPECT_THAT(times.kept(), ElementsAre(74, 2200));
}

TEST(AckTimes, KeepsTheLastOnesOnly) {
  AckTimes times;
  for (std::size_t i = 0; i < AckTimes::kKept; ++i) {
    times.add(1'000'000);
  }
  for (std::size_t i = 0; i < AckTimes::kKept; ++i) {
    times.add(5'000);
  }
  EXPECT_EQ(times.kept().size(), AckTimes::kKept);
  EXPECT_THAT(times.kept(), ::testing::Each(5U));
}

TEST(AckTimes, APercentileIsTheLeastThatSoManyAreNotAbove) {
  std::vector<std::uint32_t> none;
  EXPECT_EQ(percentile(none, 50), 0U);
  std::vector<std::uint32_t> one{7};
  EXPECT_EQ(percentile(one, 50), 7U);
  EXPECT_EQ(percentile(one, 99), 7U);
  std::vector<std::uint32_t> hundred;
  for (std::uint32_t i = 100; i > 0; --i) {
    hundred.push_back(i);
  }
  EXPECT_EQ(percentile(hundred, 50), 50U);
  EXPECT_EQ(percentile(hundred, 99), 99U);
  EXPECT_EQ(percentile(hundred, 100), 100U);
}

}  // namespace
}  // namespace dse::gateway

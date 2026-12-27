#include <gtest/gtest.h>

#include <csignal>
#include <filesystem>
#include <random>
#include <string>
#include <thread>

#include "dse/engine/journal.hpp"
#include "journal_record.hpp"
#include "process.hpp"

// § Matching engine: kill the journal's writer at random moments, in a loop. Each time,
// what the journal holds must be every record the writer said was durable
// (and possibly a few more it had not said yet), each of them intact and the
// right one, with nothing after them.

namespace dse::engine::test {
namespace {

/// The last "durable <n>" line a writer printed; 0 if it printed none.
std::uint64_t last_durable(const std::string& output) {
  std::uint64_t last = 0;
  std::size_t at = 0;
  constexpr std::string_view kWord = "durable ";
  while ((at = output.find(kWord, at)) != std::string::npos) {
    const std::size_t end = output.find('\n', at);
    if (end == std::string::npos) {
      break;  // a line the kill cut short
    }
    last = std::stoull(output.substr(at + kWord.size(), end - at - kWord.size()));
    at = end;
  }
  return last;
}

TEST(JournalRecovery, AfterEveryKillTheJournalHoldsAllThatWasSaidToBeDurable) {
  const std::filesystem::path directory = dse::test::make_temporary_directory() / "journal";
  std::mt19937_64 random(2026);
  // At least this many kills, and as many more as it takes for the journal to
  // run into its second segment: how fast it grows is the disk's business.
  constexpr int kKills = 25;
  constexpr int kMostKills = 400;
  std::uint64_t held_before = 0;

  for (int round = 0; round < kKills || (held_before <= kTortureSegment && round < kMostKills);
       ++round) {
    SCOPED_TRACE(round);
    std::uint64_t said_durable = 0;
    {
      dse::test::Process writer(DSE_JOURNAL_WRITER_BINARY,
                                {directory.string(), std::to_string(round)}, {});
      // Long enough to commit some batches, short enough to be killed mid-flight.
      std::this_thread::sleep_for(std::chrono::milliseconds(20 + (random() % 120)));
      writer.send_signal(SIGKILL);
      ASSERT_EQ(writer.wait_for_exit(std::chrono::seconds(5)), 128 + SIGKILL);
      ASSERT_TRUE(writer.standard_error().empty()) << writer.standard_error();
      said_durable = last_durable(writer.standard_output());
    }

    std::uint64_t held = 0;
    bool right = true;
    const auto journal = Journal::open(
        {.directory = directory, .sync = JournalSync::batch, .segment_records = kTortureSegment}, 0,
        [&](const JournalRecord& record) {
          ++held;
          right = right && record.journal_seq == held && record.market_id == kTortureMarket &&
                  record.input == record_input(held);
        });
    ASSERT_TRUE(journal.has_value()) << journal.error();
    EXPECT_TRUE(right) << "a record is not the one that was written";
    EXPECT_GE(held, said_durable) << "a record said to be durable is gone";
    EXPECT_GE(held, held_before) << "the journal went backwards";
    EXPECT_EQ((*journal)->last_appended(), held);
    held_before = held;
  }
  EXPECT_GT(held_before, kTortureSegment) << "the loop should have crossed a segment boundary";
  std::filesystem::remove_all(directory.parent_path());
}

}  // namespace
}  // namespace dse::engine::test

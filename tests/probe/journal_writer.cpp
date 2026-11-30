// dse-journal-writer: appends to a journal as fast as it can, in batches of
// random size, and after every commit says on standard output which record is
// durable now. The recovery test kills it at random moments and checks what
// the journal holds against what it said.
//
//   dse-journal-writer <directory> <seed>
//
// The record with journal_seq n is always the same input (journal_record.hpp).

#include <charconv>
#include <cstdio>
#include <filesystem>
#include <print>
#include <random>
#include <string_view>

#include "dse/engine/journal.hpp"
#include "journal_record.hpp"

int main(int argc, char** argv) {
  try {
    if (argc != 3) {
      std::println(stderr, "usage: dse-journal-writer <directory> <seed>");
      return 2;
    }
    std::uint64_t seed = 0;
    const std::string_view seed_text = argv[2];
    std::from_chars(seed_text.data(), seed_text.data() + seed_text.size(), seed);

    std::uint64_t found = 0;
    auto journal =
        dse::engine::Journal::open({.directory = argv[1],
                                    .sync = dse::engine::JournalSync::batch,
                                    .segment_records = dse::engine::test::kTortureSegment},
                                   0, [&found](const dse::engine::JournalRecord&) { ++found; });
    if (!journal) {
      std::println(stderr, "{}", journal.error());
      return 1;
    }
    std::println("recovered {}", found);
    std::fflush(stdout);

    std::mt19937_64 random(seed);
    while (true) {
      const std::size_t batch = 1 + (random() % 300);
      for (std::size_t i = 0; i < batch; ++i) {
        const std::uint64_t seq = (*journal)->last_appended() + 1;
        (*journal)->append(dse::engine::test::kTortureMarket, dse::engine::test::record_input(seq));
      }
      if (const auto committed = (*journal)->commit(); !committed) {
        std::println(stderr, "{}", committed.error());
        return 1;
      }
      std::println("durable {}", (*journal)->last_durable());
      std::fflush(stdout);
    }
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    return 1;
  }
}

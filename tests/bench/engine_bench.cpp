// dse-bench-engine: the matching core on the mixed workload of § Performance (add
// 60 %, cancel 30 %, replace 5 %, marketable 5 %), in process, with nothing
// around it. Prints one measurement per line, `<name> <value> <unit>`, which
// tests/bench/run.sh collects and CI holds to
// budgets.toml.
//
// The book is steady: 16 symbols first filled with about 20,000 resting
// orders, then a stream in which the orders added (60 %) leave again by
// cancels (30 %) and by the marketable orders (5 %), each of which takes about
// six of them. The stream is made once by running a market and remembering
// what is open, so that cancels and replaces name live orders; the same stream
// then goes through a fresh market twice: once timed per input, once for
// throughput. The run fails if the engine allocates memory while measured.

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <format>
#include <new>
#include <print>
#include <random>
#include <vector>

#include <hdr/hdr_histogram.h>

#if defined(__x86_64__)
#include <x86intrin.h>
#endif

#include <unistd.h>

#include "dse/engine/journal.hpp"
#include "dse/engine/market.hpp"
#include "dse/engine/sequencer.hpp"

namespace {

std::atomic<std::uint64_t> g_allocations{0};

/// An hour into the continuous trading of the default schedule's first day: orders trade as they
/// meet, and the bands are no longer as wide as they are after the open.
constexpr std::int64_t kOpen = [] {
  constexpr dse::engine::Schedule kDay;
  return (kDay.closed_seconds + kDay.pre_open_seconds + 3600) * std::int64_t{1'000'000'000};
}();

}  // namespace

// Counting replacements of the global allocation functions (§ Matching engine: no
// allocation on the hot path).
void* operator new(std::size_t size) {
  g_allocations.fetch_add(1, std::memory_order_relaxed);
  if (void* const memory = std::malloc(size == 0 ? 1 : size)) {  // NOLINT(*-no-malloc)
    return memory;
  }
  throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }  // NOLINT(*-no-malloc)
void operator delete(void* memory, std::size_t /*size*/) noexcept {
  std::free(memory);  // NOLINT(*-no-malloc)
}

namespace dse::engine {
namespace {

constexpr std::size_t kSymbols = 16;
constexpr std::uint32_t kPoolSize = 1'000'000;
constexpr std::size_t kRestingOrders = 20'000;
constexpr std::size_t kWarmUpInputs = kRestingOrders + 200'000;
constexpr std::size_t kMeasuredInputs = 2'000'000;
constexpr Price kReferencePrice = 500'000;
constexpr Price kTick = 100;

/// Counts what a market puts out, and keeps the last of each so the work of
/// making them is not optimized away.
struct CountingSink {
  std::uint64_t reports = 0;
  std::uint64_t trades = 0;
  std::uint64_t levels = 0;
  Report last_report;
  LevelUpdate last_level;

  void report(const Report& made) {
    ++reports;
    last_report = made;
  }
  void trade(const Trade& /*made*/) { ++trades; }
  void level(const LevelUpdate& made) {
    ++levels;
    last_level = made;
  }
  void statistics(const Statistics& /*made*/) {}
  void phase(const PhaseUpdate& /*made*/) {}
  void indicative(const Indicative& /*made*/) {}
  void halt(const HaltUpdate& /*made*/) {}
  void timer(const TimerRequest& /*made*/) {}
};

/// Remembers the open orders while the stream is made.
struct LearningSink {
  struct Open {
    std::uint64_t client_order_id = 0;
    std::uint64_t account_id = 0;
    Symbol symbol;
    Price price = 0;
    Quantity quantity = 0;
  };
  std::vector<Open> open;

  void report(const Report& made) {
    const bool closed = made.order_status != OrderStatus::open &&
                        made.order_status != OrderStatus::partially_filled;
    if (made.exec_type == ExecType::order_accepted) {
      open.push_back(
          {made.client_order_id, made.account_id, made.symbol, made.price, made.quantity});
    } else if (closed || made.exec_type == ExecType::replaced) {
      // The order's id is what it was accepted or last replaced with.
      const std::uint64_t id = made.exec_type == ExecType::trade    ? made.client_order_id
                               : made.original_client_order_id != 0 ? made.original_client_order_id
                                                                    : made.client_order_id;
      for (std::size_t i = open.size(); i > 0; --i) {
        if (open[i - 1].client_order_id == id) {
          open[i - 1] = open.back();
          open.pop_back();
          break;
        }
      }
      if (made.exec_type == ExecType::replaced) {
        open.push_back(
            {made.client_order_id, made.account_id, made.symbol, made.price, made.quantity});
      }
    }
  }
  void trade(const Trade& /*made*/) {}
  void level(const LevelUpdate& /*made*/) {}
  void statistics(const Statistics& /*made*/) {}
  void phase(const PhaseUpdate& /*made*/) {}
  void indicative(const Indicative& /*made*/) {}
  void halt(const HaltUpdate& /*made*/) {}
  void timer(const TimerRequest& /*made*/) {}
};

std::vector<Instrument> instruments() {
  std::vector<Instrument> made;
  for (std::size_t i = 0; i < kSymbols; ++i) {
    const std::array<char, 4> name{'S', static_cast<char>('A' + i), 'M', '\0'};
    made.push_back(make_instrument(name.data(), kReferencePrice));
  }
  return made;
}

std::vector<Input> make_stream(const std::vector<Instrument>& symbols, std::size_t length) {
  LearningSink sink;
  Market<LearningSink> market({.market_id = 1, .max_orders = kPoolSize}, symbols, sink);
  std::mt19937_64 random(20261130);
  const auto pick = [&](std::uint64_t low, std::uint64_t high) {
    return std::uniform_int_distribution<std::uint64_t>(low, high)(random);
  };
  std::vector<Input> stream;
  stream.reserve(length);
  std::uint64_t next_id = 0;
  for (std::size_t i = 0; i < length; ++i) {
    Input input;
    input.input_seq = i + 1;
    // A microsecond apart.
    input.timestamp = kOpen + (static_cast<std::int64_t>(i) * 1000);
    input.gateway_id = 1;
    input.client_order_id = ++next_id;
    const std::uint64_t roll = i < kRestingOrders ? 1 : pick(1, 100);
    if (roll <= 60 || sink.open.empty()) {
      // A passive order: buyers below the reference price, sellers above it.
      input.kind = InputKind::new_order;
      input.account_id = pick(1, 5000);
      input.symbol = symbols[pick(0, kSymbols - 1)].symbol;
      input.side = pick(0, 1) == 0 ? Side::buy : Side::sell;
      const Price away = static_cast<Price>(pick(1, 40)) * kTick;
      input.price = kReferencePrice + (input.side == Side::buy ? -away : away);
      input.quantity = static_cast<Quantity>(pick(1, 10)) * 100;
    } else if (roll <= 90) {
      const LearningSink::Open& order = sink.open[pick(0, sink.open.size() - 1)];
      input.kind = InputKind::cancel;
      input.account_id = order.account_id;
      input.symbol = order.symbol;
      input.original_client_order_id = order.client_order_id;
    } else if (roll <= 95) {
      const LearningSink::Open& order = sink.open[pick(0, sink.open.size() - 1)];
      input.kind = InputKind::replace;
      input.account_id = order.account_id;
      input.symbol = order.symbol;
      input.original_client_order_id = order.client_order_id;
      // Half keep their place with less quantity, half move a tick.
      const bool smaller = pick(0, 1) == 0 && order.quantity > 100;
      input.quantity = smaller ? order.quantity - 100 : order.quantity;
      input.price = smaller ? order.price : order.price + (pick(0, 1) == 0 ? kTick : -kTick);
    } else {
      // A marketable order: as much as about six resting orders hold, from the best price on.
      input.kind = InputKind::new_order;
      input.account_id = pick(5001, 6000);
      input.symbol = symbols[pick(0, kSymbols - 1)].symbol;
      input.side = pick(0, 1) == 0 ? Side::buy : Side::sell;
      input.price = kReferencePrice + (input.side == Side::buy ? 40 : -40) * kTick;
      input.quantity = static_cast<Quantity>(pick(1, 10)) * 600;
      input.time_in_force = TimeInForce::immediate_or_cancel;
    }
    market.process(input);
    stream.push_back(input);
  }
  return stream;
}

#if defined(__x86_64__)
std::uint64_t ticks() { return __rdtsc(); }
#else
std::uint64_t ticks() {
  timespec now{};
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (static_cast<std::uint64_t>(now.tv_sec) * 1'000'000'000ULL) +
         static_cast<std::uint64_t>(now.tv_nsec);
}
#endif

/// Nanoseconds per tick of `ticks()`, measured against the steady clock.
double calibrate() {
  const auto start = std::chrono::steady_clock::now();
  const std::uint64_t first = ticks();
  while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(50)) {
  }
  const std::uint64_t last = ticks();
  const auto elapsed =
      std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start);
  return elapsed.count() / static_cast<double>(last - first);
}

/// What reading the clock twice costs by itself, in ticks: the median of many
/// back-to-back readings. It is taken off every measurement, because it is
/// time the engine did not spend.
std::uint64_t clock_cost() {
  std::vector<std::uint64_t> costs(10'001);
  for (std::uint64_t& cost : costs) {
    const std::uint64_t start = ticks();
    const std::uint64_t end = ticks();
    cost = end - start;
  }
  std::ranges::nth_element(costs, costs.begin() + 5'000);
  return costs[5'000];
}

/// The smallest step the clock makes, in ticks. Where it is tens of
/// nanoseconds (a virtual machine's 24 MHz counter), no latency is known more
/// finely than that, and check-budgets.py allows for it.
std::uint64_t clock_step() {
  std::uint64_t smallest = ~std::uint64_t{0};
  for (int i = 0; i < 100'000; ++i) {
    const std::uint64_t start = ticks();
    std::uint64_t end = ticks();
    while (end == start) {
      end = ticks();
    }
    smallest = std::min(smallest, end - start);
  }
  return smallest;
}

int run() {
  const std::vector<Instrument> symbols = instruments();
  const std::vector<Input> stream = make_stream(symbols, kWarmUpInputs + kMeasuredInputs);
  const double ns_per_tick = calibrate();
  const std::uint64_t reading_the_clock = clock_cost();
  const double resolution = static_cast<double>(clock_step()) * ns_per_tick;

  // Per input: the time from handing it to the market to having its outputs.
  hdr_histogram* histogram = nullptr;
  hdr_init(1, 10'000'000, 3, &histogram);
  std::uint64_t allocations = 0;
  std::uint64_t outputs = 0;
  {
    CountingSink sink;
    Market<CountingSink> market({.market_id = 1, .max_orders = kPoolSize}, symbols, sink);
    for (std::size_t i = 0; i < kWarmUpInputs; ++i) {
      market.process(stream[i]);
    }
    const std::uint64_t before = g_allocations.load();
    for (std::size_t i = kWarmUpInputs; i < stream.size(); ++i) {
      const std::uint64_t start = ticks();
      market.process(stream[i]);
      const std::uint64_t end = ticks();
      const std::uint64_t spent =
          end - start > reading_the_clock ? end - start - reading_the_clock : 0;
      hdr_record_value(histogram,
                       std::max<std::int64_t>(
                           1, static_cast<std::int64_t>(static_cast<double>(spent) * ns_per_tick)));
    }
    // hdr_record_value does not allocate: what was counted is the engine's.
    allocations = g_allocations.load() - before;
    outputs = sink.reports + sink.trades + sink.levels;
  }

  // Throughput: the same inputs with no clock in the loop.
  double per_second = 0;
  std::uint32_t open_at_end = 0;
  {
    CountingSink sink;
    Market<CountingSink> market({.market_id = 1, .max_orders = kPoolSize}, symbols, sink);
    for (std::size_t i = 0; i < kWarmUpInputs; ++i) {
      market.process(stream[i]);
    }
    const auto start = std::chrono::steady_clock::now();
    for (std::size_t i = kWarmUpInputs; i < stream.size(); ++i) {
      market.process(stream[i]);
    }
    const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
    per_second = static_cast<double>(kMeasuredInputs) / elapsed.count();
    open_at_end = market.open_orders();
    outputs += sink.last_report.exec_id + sink.last_level.order_count;
  }

  // With the journal: the same inputs through a sequencer that commits each
  // batch to disk (fdatasync) before the market sees it, in one thread. Then
  // the journal replayed into a fresh market.
  double journaled_per_second = 0;
  double replayed_per_second = 0;
  {
    // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while this runs
    const char* const chosen = std::getenv("DSE_BENCH_DIR");
    const std::filesystem::path directory =
        (chosen != nullptr ? std::filesystem::path(chosen)
                           : std::filesystem::temp_directory_path()) /
        std::format("dse-bench-journal-{}", ::getpid());
    std::filesystem::remove_all(directory);
    const JournalConfig config{.directory = directory,
                               .sync = JournalSync::batch,
                               .segment_records = std::uint64_t{1} << 20U};
    {
      auto journal = Journal::open(config, 0, [](const JournalRecord&) {}).value();
      CountingSink sink;
      Market<CountingSink> market({.market_id = 1, .max_orders = kPoolSize}, symbols, sink);
      SpscRing<Routed> from_gateway(Journal::kMaxBatch);
      SpscRing<Routed> to_engine(Journal::kMaxBatch);
      TimerQueue timers(1);
      // The sequencer's clock: in the continuous trading of the first day.
      std::int64_t now = kOpen;
      Sequencer sequencer(*journal, {{.market_id = 1, .to_engine = &to_engine}}, {&from_gateway},
                          {}, timers, [&now] { return ++now; });
      const auto pump = [&](std::size_t begin, std::size_t end) {
        std::size_t next = begin;
        Routed routed{.market_id = 1};
        while (next < end || !sequencer.settled()) {
          for (; next < end; ++next) {
            routed.input = stream[next];
            if (!from_gateway.try_push(routed)) {
              break;
            }
          }
          sequencer.poll();
          while (to_engine.try_pop(routed)) {
            market.process(routed.input);
          }
        }
      };
      pump(0, kWarmUpInputs);
      const auto start = std::chrono::steady_clock::now();
      pump(kWarmUpInputs, stream.size());
      const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
      journaled_per_second = static_cast<double>(kMeasuredInputs) / elapsed.count();
      outputs += sink.last_report.exec_id;
      if (!sequencer.error().empty()) {
        std::println(stderr, "{}", sequencer.error());
        return 1;
      }
    }
    {
      CountingSink sink;
      Market<CountingSink> market({.market_id = 1, .max_orders = kPoolSize}, symbols, sink);
      std::uint64_t records = 0;
      const auto start = std::chrono::steady_clock::now();
      const auto journal = Journal::open(config, 0, [&](const JournalRecord& record) {
        market.process(record.input);
        ++records;
      });
      const std::chrono::duration<double> elapsed = std::chrono::steady_clock::now() - start;
      if (!journal || records != stream.size()) {
        std::println(stderr, "replay read {} of {} records", records, stream.size());
        return 1;
      }
      replayed_per_second = static_cast<double>(records) / elapsed.count();
      outputs += sink.last_report.exec_id;
    }
    std::filesystem::remove_all(directory);
  }

  std::println("engine.mixed.p50 {} ns", hdr_value_at_percentile(histogram, 50.0));
  std::println("engine.mixed.p99 {} ns", hdr_value_at_percentile(histogram, 99.0));
  std::println("engine.mixed.p999 {} ns", hdr_value_at_percentile(histogram, 99.9));
  std::println("engine.mixed.max {} ns", hdr_max(histogram));
  std::println("engine.throughput {:.0f} ops/s", per_second);
  std::println("engine.journal.throughput {:.0f} ops/s", journaled_per_second);
  std::println("engine.replay {:.0f} records/s", replayed_per_second);
  std::println("engine.allocations {} count", allocations);
  std::println("clock.resolution {:.0f} ns", resolution);
  std::println(stderr,
               "{} inputs measured, {} outputs, {} orders open at the end; reading the clock "
               "costs {:.0f} ns",
               kMeasuredInputs, outputs, open_at_end,
               static_cast<double>(reading_the_clock) * ns_per_tick);
  hdr_close(histogram);
  return allocations == 0 ? 0 : 1;
}

}  // namespace
}  // namespace dse::engine

int main() {
  try {
    return dse::engine::run();
  } catch (const std::exception& error) {
    std::fputs(error.what(), stderr);
    return 2;
  }
}

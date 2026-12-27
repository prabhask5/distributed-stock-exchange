#include <gtest/gtest.h>
#include <rapidcheck.h>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <thread>
#include <vector>

#include "dds_loopback.hpp"
#include "dse/dds/participant.hpp"
#include "dse/dds/sequence.hpp"

// § Messaging: a cancel published right after its order is never processed before
// it. Every request of a gateway to a market is one stream on one topic, and
// the engine must see each stream complete and in the order it was written,
// whatever the network loses and however the gateways' streams interleave.
//
// The engine follows each stream by its `gateway_seq` (`SequenceTracker`) and
// drops a request it has already seen: Fast DDS hands a reader samples a
// second time when it lost their writer and found it again before they were
// acknowledged (§ Messaging). This test takes the stream the same way. What it
// must never see is a request ahead of one that has not arrived.

namespace dse::dds {
namespace {

constexpr std::size_t kGateways = 2;
// Of the datagrams each gateway sends, so that the stream only arrives whole
// through the reliability protocol's repairs.
constexpr std::uint8_t kDropPercent = 20;

enum class Kind : std::uint8_t { new_order, cancel, replace, mass_cancel };

struct Step {
  std::size_t gateway = 0;
  Kind kind = Kind::new_order;
  /// Which of the gateway's earlier orders a cancel or replace names.
  std::size_t target = 0;
  bool pause_after = false;
};

rc::Gen<Step> step() {
  return rc::gen::build<Step>(
      rc::gen::set(&Step::gateway, rc::gen::inRange<std::size_t>(0, kGateways)),
      rc::gen::set(&Step::kind, rc::gen::element(Kind::new_order, Kind::new_order, Kind::cancel,
                                                 Kind::cancel, Kind::replace, Kind::mass_cancel)),
      rc::gen::set(&Step::target, rc::gen::inRange<std::size_t>(0, 1000)),
      rc::gen::set(&Step::pause_after, rc::gen::weightedElement<bool>({{9, false}, {1, true}})));
}

struct Exchange {
  test::DdsLoopback loopback;
  std::unique_ptr<Participant> engine;
  Reader<wire::OrderRequest> reader;
  std::array<std::unique_ptr<Participant>, kGateways> gateways;
  std::array<Writer<wire::OrderRequest>, kGateways> writers;
  /// Each gateway's stream so far: its next `gateway_seq` and the orders it has sent.
  std::array<std::uint64_t, kGateways> sent{};
  std::array<std::vector<std::uint64_t>, kGateways> orders;
  /// What the engine has seen of each stream, and how many requests came a second time.
  std::array<SequenceTracker, kGateways> streams;
  std::uint64_t repeated = 0;
  std::array<std::set<std::uint64_t>, kGateways> known_orders;
  /// What went wrong first. The streams go on from one run of the property
  /// to the next, so once one has failed the smaller runs tried after it
  /// fail for what it left behind, and theirs is the failure that is printed.
  std::string first_failure;

  void note(const std::string& what) {
    if (first_failure.empty()) {
      first_failure =
          std::format("{} (gateways have sent {} and {}, the engine has seen {} and {})", what,
                      sent[0], sent[1], streams[0].next() - 1, streams[1].next() - 1);
    }
  }

  Exchange() {
    const std::vector<std::string> market{market_partition(1)};
    ParticipantOptions options = loopback.options("engine");
    options.shared_memory = false;
    engine = test::DdsLoopback::join(options);
    reader = engine->reader(kOrders, market).value();
    for (std::size_t i = 0; i < kGateways; ++i) {
      options.name = "gateway";
      options.drop_percent = kDropPercent;
      gateways.at(i) = test::DdsLoopback::join(options);
      writers.at(i) = gateways.at(i)->writer(kOrders, market.front()).value();
    }
    // Both ends: a writer sends nothing to a reader it has not matched yet, and
    // on this network the two ends do not learn of each other at the same moment.
    const auto matched = [&] {
      return reader.matched() == static_cast<int>(kGateways) &&
             std::ranges::all_of(writers, [](const auto& writer) { return writer.matched() == 1; });
    };
    if (!test::eventually(matched)) {
      throw std::runtime_error("the gateways did not match the engine");
    }
  }

  wire::OrderRequest request(const Step& step) {
    const std::size_t gateway = step.gateway;
    const std::uint64_t seq = ++sent.at(gateway);
    wire::OrderRequest made;
    made.protocol_version(wire::PROTOCOL_VERSION);
    made.market_id(1);
    made.gateway_id(gateway);
    made.gateway_seq(seq);
    auto& mine = orders.at(gateway);
    const Kind kind = mine.empty() && step.kind != Kind::mass_cancel ? Kind::new_order : step.kind;
    switch (kind) {
      case Kind::new_order: {
        wire::OrderNew body;
        body.client_order_id(seq);
        made.body().new_order(body);
        mine.push_back(seq);
        break;
      }
      case Kind::cancel: {
        wire::OrderCancel body;
        body.client_order_id(seq);
        // Most often the order just sent: the case the rule is named after.
        body.original_client_order_id(step.target % 2 == 0 ? mine.back()
                                                           : mine.at(step.target % mine.size()));
        made.body().cancel(body);
        break;
      }
      case Kind::replace: {
        wire::OrderReplace body;
        body.client_order_id(seq);
        body.original_client_order_id(mine.at(step.target % mine.size()));
        made.body().replace(body);
        mine.push_back(seq);
        break;
      }
      case Kind::mass_cancel: {
        wire::OrderMassCancel body;
        body.client_order_id(seq);
        made.body().mass_cancel(body);
        break;
      }
    }
    return made;
  }

  /// Checks one request the engine took against what it has seen of the
  /// stream. False for a request it had seen before, which it drops.
  bool arrive(const wire::OrderRequest& request) {
    const auto gateway = static_cast<std::size_t>(request.gateway_id());
    const SequenceTracker::Observation seen = streams.at(gateway).observe(request.gateway_seq());
    if (seen.kind == SequenceTracker::Kind::duplicate) {
      ++repeated;
      return false;
    }
    if (seen.kind == SequenceTracker::Kind::gap) {
      note(std::format("request {} of gateway {} arrived before its requests {} to {}",
                       request.gateway_seq(), gateway, seen.first_missing, seen.last_missing));
    }
    RC_ASSERT(seen.kind == SequenceTracker::Kind::in_order);
    auto& known = known_orders.at(gateway);
    switch (request.body()._d()) {
      case wire::OrderRequestKind::NEW_ORDER:
        known.insert(request.body().new_order().client_order_id());
        break;
      case wire::OrderRequestKind::CANCEL_ORDER:
        RC_ASSERT(known.contains(request.body().cancel().original_client_order_id()));
        break;
      case wire::OrderRequestKind::REPLACE_ORDER:
        RC_ASSERT(known.contains(request.body().replace().original_client_order_id()));
        known.insert(request.body().replace().client_order_id());
        break;
      case wire::OrderRequestKind::MASS_CANCEL:
      case wire::OrderRequestKind::ADMIN:
      case wire::OrderRequestKind::TAKE_ORDERS:
        break;
    }
    return true;
  }
};

// The control: on the same lossy network, a reader that asks for no
// reliability (the periodic snapshot's) does lose samples. Without this the
// property below could hold only because nothing was ever dropped.
TEST(OrderStream, TheNetworkOfTheseTestsLosesDatagrams) {
  const test::DdsLoopback loopback;
  const std::vector<std::string> market{market_partition(1)};
  ParticipantOptions options = loopback.options("gateway");
  options.shared_memory = false;
  const auto reader_side = test::DdsLoopback::join(options);
  options.name = "engine";
  options.drop_percent = kDropPercent;
  const auto writer_side = test::DdsLoopback::join(options);
  auto reader = reader_side->reader(kSnapshots, market).value();
  auto writer = writer_side->writer(kSnapshots, market.front()).value();
  ASSERT_TRUE(test::eventually([&] { return writer.matched() == 1 && reader.matched() == 1; }));

  constexpr std::size_t kSamples = 300;
  std::size_t arrived = 0;
  const auto take = [&] { arrived += reader.take([](const wire::BookSnapshot&) {}); };
  for (std::size_t i = 0; i < kSamples; ++i) {
    ASSERT_TRUE(writer.write(wire::BookSnapshot{}));
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
    take();
  }
  std::this_thread::sleep_for(std::chrono::milliseconds(500));
  take();
  EXPECT_GT(arrived, kSamples / 2);
  EXPECT_LT(arrived, kSamples - (kSamples / 10));
}

TEST(OrderStream, ACancelNeverOvertakesItsOrder) {
  Exchange exchange;
  const bool held =
      rc::check("every gateway's requests reach the engine complete and in the order written", [&] {
        const auto steps = *rc::gen::container<std::vector<Step>>(step());
        std::size_t arrived = 0;
        const auto take = [&] {
          exchange.reader.take(
              [&](const wire::OrderRequest& r) { arrived += exchange.arrive(r) ? 1 : 0; });
        };
        for (const Step& step : steps) {
          const bool written = exchange.writers.at(step.gateway).write(exchange.request(step));
          if (!written) {
            exchange.note(std::format("gateway {}'s writer did not take a request", step.gateway));
          }
          RC_ASSERT(written);
          if (step.pause_after) {
            take();
            std::this_thread::yield();
          }
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (arrived < steps.size()) {
          if (std::chrono::steady_clock::now() >= deadline) {
            exchange.note(
                std::format("only {} of {} requests arrived in 30 s", arrived, steps.size()));
          }
          RC_ASSERT(std::chrono::steady_clock::now() < deadline);
          if (exchange.reader.wait(std::chrono::milliseconds(20))) {
            take();
          }
        }
        RC_ASSERT(arrived == steps.size());
      });
  EXPECT_TRUE(held) << "what failed first: " << exchange.first_failure;
  // The property is empty if nothing was ever lost and repaired on the way.
  EXPECT_GT(exchange.sent[0] + exchange.sent[1], 500U);
  RecordProperty("requests_delivered_twice", std::to_string(exchange.repeated));
}

}  // namespace
}  // namespace dse::dds

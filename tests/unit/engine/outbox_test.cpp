#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <vector>

#include "dse/engine/outputs.hpp"
#include "dse/engine/wire.hpp"

namespace dse::engine {
namespace {

using ::testing::ElementsAre;

OutputRecord report_for(std::uint64_t gateway_id, std::uint64_t exec_id = 0) {
  Report report;
  report.gateway_id = gateway_id;
  report.exec_id = exec_id;
  return {.timestamp = 5, .market_id = 3, .body = report};
}

OutputRecord trade(std::uint64_t trade_id) {
  return {.timestamp = 5, .market_id = 3, .body = Trade{.trade_id = trade_id}};
}

/// The `stream_seq` of what a request for `first..last` is answered with.
std::vector<std::uint64_t> asked(const Outbox& outbox, Stream stream, std::uint64_t gateway_id,
                                 std::uint64_t first, std::uint64_t last, Outbox::Range& range,
                                 std::size_t limit = 100) {
  std::vector<std::uint64_t> seqs;
  range = outbox.range(stream, gateway_id, first, last, limit,
                       [&](const Numbered& numbered) { seqs.push_back(numbered.stream_seq); });
  return seqs;
}

TEST(Outbox, NumbersAllOutputsOfTheMarketTogetherAndEachStreamOnItsOwn) {
  Outbox outbox(3, 64);
  // Gateway 7, gateway 8, a print, gateway 7 again, a level, gateway 8.
  const Numbered a = outbox.add(report_for(7));
  const Numbered b = outbox.add(report_for(8));
  const Numbered c = outbox.add(trade(1));
  const Numbered d = outbox.add(report_for(7));
  const Numbered e = outbox.add({.market_id = 3, .body = LevelUpdate{}});
  const Numbered f = outbox.add(report_for(8));

  EXPECT_THAT((std::vector{a.market_seq, b.market_seq, c.market_seq, d.market_seq, e.market_seq,
                           f.market_seq}),
              ElementsAre(1, 2, 3, 4, 5, 6));
  EXPECT_THAT((std::vector{a.stream_seq, d.stream_seq}), ElementsAre(1, 2)) << "gateway 7";
  EXPECT_THAT((std::vector{b.stream_seq, f.stream_seq}), ElementsAre(1, 2)) << "gateway 8";
  EXPECT_THAT((std::vector{c.stream_seq, e.stream_seq}), ElementsAre(1, 2)) << "market data";
  EXPECT_EQ(a.stream(), Stream::execution_reports);
  EXPECT_EQ(c.stream(), Stream::market_data);
  EXPECT_EQ(outbox.market_seq(), 6U);
  EXPECT_EQ(outbox.market_data_seq(), 2U);
  EXPECT_EQ(outbox.execution_seq(7), 2U);
  EXPECT_EQ(outbox.execution_seq(9), 0U);
  // And the reports of all gateways together, for whoever reads every one.
  EXPECT_THAT((std::vector{a.report_seq, b.report_seq, d.report_seq, f.report_seq}),
              ElementsAre(1, 2, 3, 4));
  EXPECT_THAT((std::vector{c.report_seq, e.report_seq}), ElementsAre(0, 0)) << "market data";
  EXPECT_EQ(outbox.report_seq(), 4U);
}

TEST(Outbox, EveryGatewaysReportsAreGivenBackTogetherByTheirOwnNumber) {
  Outbox outbox(3, 8);
  for (int i = 0; i < 6; ++i) {
    outbox.add(report_for(i % 2 == 0 ? 7 : 8));
    outbox.add(trade(1));
  }
  std::vector<std::pair<std::uint64_t, std::uint64_t>> sent;
  const auto send = [&](const Numbered& numbered) {
    sent.emplace_back(numbered.report_seq, numbered.gateway_id());
  };
  Outbox::Range range = outbox.all_reports(2, 4, 100, send);
  EXPECT_THAT(sent, ElementsAre(std::pair{2U, 8U}, std::pair{3U, 7U}, std::pair{4U, 8U}));
  EXPECT_EQ(range.last_sent, 4U);
  EXPECT_EQ(range.first_available, 0U);

  // Cut at the end of the stream and at the limit; nothing for an empty range.
  sent.clear();
  range = outbox.all_reports(5, 900, 100, send);
  EXPECT_EQ(sent.size(), 2U);
  EXPECT_EQ(range.last_sent, 6U);
  sent.clear();
  range = outbox.all_reports(1, 6, 2, send);
  EXPECT_EQ(sent.size(), 2U);
  EXPECT_EQ(range.last_sent, 2U);
  range = outbox.all_reports(7, 9, 100, send);
  EXPECT_EQ(range.last_sent, 6U);
  EXPECT_EQ(outbox.all_reports(0, 3, 100, send).last_sent, std::uint64_t{0} - 1);

  // The window holds eight reports: after twelve, the first four are gone.
  for (int i = 0; i < 6; ++i) {
    outbox.add(report_for(9));
  }
  sent.clear();
  range = outbox.all_reports(4, 12, 100, send);
  EXPECT_TRUE(sent.empty());
  EXPECT_EQ(range.first_available, 5U);
  range = outbox.all_reports(5, 12, 100, send);
  EXPECT_EQ(sent.size(), 8U);
  EXPECT_EQ(range.first_available, 0U);
}

TEST(Outbox, AGatewayIsGivenBackItsOwnReportsInOrderAndNobodyElses) {
  Outbox outbox(3, 64);
  for (int i = 0; i < 10; ++i) {
    outbox.add(report_for(7));
    outbox.add(report_for(8));
    outbox.add(trade(1));
  }
  Outbox::Range range;
  std::vector<std::uint64_t> exec_ids;
  range = outbox.range(Stream::execution_reports, 7, 4, 6, 100, [&](const Numbered& numbered) {
    EXPECT_EQ(numbered.gateway_id(), 7U);
    exec_ids.push_back(numbered.stream_seq);
  });
  EXPECT_THAT(exec_ids, ElementsAre(4, 5, 6));
  EXPECT_EQ(range.first_available, 0U);
  EXPECT_EQ(range.last_sent, 6U);

  EXPECT_THAT(asked(outbox, Stream::market_data, 0, 9, 10, range), ElementsAre(9, 10));
  EXPECT_EQ(range.last_sent, 10U);
}

TEST(Outbox, ARequestBeyondTheEndIsCutAtTheEndAndAnEmptyOneSendsNothing) {
  Outbox outbox(3, 64);
  for (int i = 0; i < 5; ++i) {
    outbox.add(report_for(7));
  }
  Outbox::Range range;
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, 4, 99, range), ElementsAre(4, 5));
  EXPECT_EQ(range.last_sent, 5U);
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, 6, 99, range), ElementsAre());
  EXPECT_EQ(range.last_sent, 5U) << "nothing after 5 exists yet";
  EXPECT_EQ(range.first_available, 0U);
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 9, 1, 3, range), ElementsAre())
      << "a gateway that has no reports";
  EXPECT_EQ(range.last_sent, 0U);
}

TEST(Outbox, AnswersNoMoreThanTheLimitAndSaysWhereItStopped) {
  Outbox outbox(3, 64);
  for (int i = 0; i < 20; ++i) {
    outbox.add(trade(1));
  }
  Outbox::Range range;
  EXPECT_THAT(asked(outbox, Stream::market_data, 0, 1, 20, range, 3), ElementsAre(1, 2, 3));
  EXPECT_EQ(range.last_sent, 3U);
}

TEST(Outbox, WhatHasLeftTheWindowIsNotSentAndTheOldestKeptIsNamed) {
  Outbox outbox(3, 8);
  // 30 outputs through a window of 8 reports: gateway 7 has every third report.
  for (int i = 0; i < 30; ++i) {
    outbox.add(report_for(i % 3 == 0 ? 7 : 8));
  }
  // Gateway 7 wrote reports 1..10; the window's 8 slots hold the last 8 reports
  // of both gateways: positions 23..30, of which gateway 7 has stream 9 and 10.
  Outbox::Range range;
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, 2, 10, range), ElementsAre());
  EXPECT_EQ(range.first_available, 9U);
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, 9, 10, range), ElementsAre(9, 10));
  EXPECT_EQ(range.first_available, 0U);
}

TEST(Outbox, ItsCountersSurviveASnapshotAndTheOutputsBeforeItAreNoLongerKept) {
  Outbox original(3, 64);
  for (int i = 0; i < 9; ++i) {
    original.add(report_for(i % 2 == 0 ? 7 : 8));
    original.add(trade(1));
  }
  std::vector<std::byte> saved;
  original.save(saved);

  Outbox restored(3, 64);
  std::span<const std::byte> bytes = saved;
  ASSERT_TRUE(restored.load(bytes));
  EXPECT_TRUE(bytes.empty());
  EXPECT_EQ(restored.market_seq(), 18U);
  EXPECT_EQ(restored.market_data_seq(), 9U);
  EXPECT_EQ(restored.execution_seq(7), 5U);
  EXPECT_EQ(restored.execution_seq(8), 4U);
  EXPECT_EQ(restored.report_seq(), 9U);
  // It goes on with the next numbers, and saves to the same bytes.
  const Numbered next = restored.add(report_for(7));
  EXPECT_EQ(next.stream_seq, 6U);
  EXPECT_EQ(next.report_seq, 10U);
  EXPECT_EQ(original.add(report_for(7)).stream_seq, 6U);
  std::vector<std::byte> original_again;
  std::vector<std::byte> restored_again;
  original.save(original_again);
  restored.save(restored_again);
  EXPECT_EQ(original_again, restored_again);

  Outbox::Range range;
  EXPECT_THAT(asked(restored, Stream::execution_reports, 7, 3, 6, range), ElementsAre());
  EXPECT_EQ(range.first_available, 6U) << "only what was put out since the snapshot";
  std::size_t sent = 0;
  range = restored.all_reports(9, 10, 100, [&](const Numbered&) { ++sent; });
  EXPECT_EQ(sent, 0U);
  EXPECT_EQ(range.first_available, 10U) << "of all the reports too";
  range = restored.all_reports(10, 10, 100, [&](const Numbered&) { ++sent; });
  EXPECT_EQ(sent, 1U);

  Outbox other_market(4, 64);
  bytes = saved;
  EXPECT_FALSE(other_market.load(bytes));
}

TEST(RingSink, PutsEveryOutputOnTheRingStampedWithItsInput) {
  SpscRing<OutputRecord> ring(8);
  SpscRing<TimerRequest> timers(8);
  RingSink sink(ring, timers);
  sink.begin(3, 1234);
  sink.report(Report{.exec_id = 1});
  sink.trade(Trade{.trade_id = 2});
  sink.level(LevelUpdate{.quantity = 3});
  sink.statistics(Statistics{.volume = 4});

  OutputRecord record;
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(record.market_id, 3);
  EXPECT_EQ(record.timestamp, 1234);
  EXPECT_EQ(std::get<Report>(record.body).exec_id, 1U);
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(std::get<Trade>(record.body).trade_id, 2U);
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(std::get<LevelUpdate>(record.body).quantity, 3);
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(std::get<Statistics>(record.body).volume, 4);
  EXPECT_FALSE(ring.try_pop(record));

  // A phase and an indicative go the same way; a timer request goes to the sequencer.
  sink.phase(PhaseUpdate{.phase = Phase::pre_open});
  sink.indicative(Indicative{.price = 5, .has_price = true});
  sink.timer(TimerRequest{.due = 99, .timer_id = 7, .market_id = 3});
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(std::get<PhaseUpdate>(record.body).phase, Phase::pre_open);
  ASSERT_TRUE(ring.try_pop(record));
  EXPECT_EQ(std::get<Indicative>(record.body).price, 5);
  EXPECT_FALSE(ring.try_pop(record));
  TimerRequest request;
  ASSERT_TRUE(timers.try_pop(request));
  EXPECT_EQ(request.due, 99);
  EXPECT_FALSE(timers.try_pop(request));
}

// --- the wire types ------------------------------------------------------------

TEST(Wire, ANewOrderFromAGatewayBecomesTheInputItDescribes) {
  wire::OrderNew order;
  order.account_id(11);
  order.client_order_id(12);
  order.symbol("ACME");
  order.side(wire::Side::SELL);
  order.type(wire::OrderType::STOP_LIMIT);
  order.time_in_force(wire::TimeInForce::GOOD_TILL_DATE);
  order.price(100'200);
  order.stop_price(100'100);
  order.quantity(300);
  order.all_or_none(true);
  order.self_trade_prevention(wire::SelfTradePrevention::CANCEL_BOTH);
  order.expire_time(99);
  wire::OrderRequest request;
  request.protocol_version(wire::PROTOCOL_VERSION);
  request.market_id(3);
  request.gateway_id(7);
  request.gateway_seq(40);
  request.body().new_order(order);

  Routed routed;
  ASSERT_TRUE(from_wire(request, routed));
  EXPECT_EQ(routed.market_id, 3);
  Input expected;
  expected.kind = InputKind::new_order;
  expected.gateway_id = 7;
  expected.account_id = 11;
  expected.client_order_id = 12;
  expected.symbol = Symbol("ACME");
  expected.side = Side::sell;
  expected.type = OrderType::stop_limit;
  expected.time_in_force = TimeInForce::good_till_date;
  expected.price = 100'200;
  expected.stop_price = 100'100;
  expected.quantity = 300;
  expected.terms = Terms::all_or_none;
  expected.self_trade_prevention = SelfTradePrevention::cancel_both;
  expected.expire_time = 99;
  EXPECT_EQ(routed.input, expected);
}

TEST(Wire, CancelReplaceAndMassCancelBecomeTheirInputs) {
  wire::OrderRequest request;
  request.market_id(3);
  request.gateway_id(7);
  Routed routed;

  wire::OrderCancel cancel;
  cancel.account_id(11);
  cancel.client_order_id(13);
  cancel.original_client_order_id(12);
  cancel.order_id(900);
  cancel.symbol("ACME");
  request.body().cancel(cancel);
  ASSERT_TRUE(from_wire(request, routed));
  EXPECT_EQ(routed.input.kind, InputKind::cancel);
  EXPECT_EQ(routed.input.client_order_id, 13U);
  EXPECT_EQ(routed.input.original_client_order_id, 12U);
  EXPECT_EQ(routed.input.order_id, 900U);
  EXPECT_EQ(routed.input.symbol, Symbol("ACME"));

  wire::OrderReplace replace;
  replace.account_id(11);
  replace.client_order_id(14);
  replace.original_client_order_id(12);
  replace.symbol("ACME");
  replace.price(100'300);
  replace.stop_price(100'000);
  replace.quantity(250);
  request.body().replace(replace);
  ASSERT_TRUE(from_wire(request, routed));
  EXPECT_EQ(routed.input.kind, InputKind::replace);
  EXPECT_EQ(routed.input.price, 100'300);
  EXPECT_EQ(routed.input.stop_price, 100'000);
  EXPECT_EQ(routed.input.quantity, 250);

  wire::OrderMassCancel mass_cancel;
  mass_cancel.account_id(11);
  mass_cancel.client_order_id(15);
  mass_cancel.scope(wire::MassCancelScope::ALL_ORDERS);
  request.body().mass_cancel(mass_cancel);
  ASSERT_TRUE(from_wire(request, routed));
  EXPECT_EQ(routed.input.kind, InputKind::mass_cancel);
  EXPECT_EQ(routed.input.scope, MassCancelScope::all_orders);
  EXPECT_EQ(routed.input.gateway_id, 7U);
}

TEST(Wire, ARequestWithAValueTheEngineDoesNotKnowIsNotTaken) {
  wire::OrderNew order;
  // A value no enumerator has is the case under test.
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  order.type(static_cast<wire::OrderType>(9));
  wire::OrderRequest request;
  request.body().new_order(order);
  Routed routed;
  EXPECT_FALSE(from_wire(request, routed));

  wire::AdminCommand command;
  // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
  command.action(static_cast<wire::AdminAction>(7));
  request.body().admin(command);
  EXPECT_FALSE(from_wire(request, routed));
}

TEST(Wire, AnOperatorsCommandBecomesAnAdminInput) {
  wire::AdminCommand command;
  command.action(wire::AdminAction::SET_BAND_PERCENT);
  command.symbol("ACME");
  command.account_id(9);
  command.value(250);
  wire::OrderRequest request;
  request.market_id(3);
  request.gateway_id(0);
  request.body().admin(command);
  Routed routed;
  ASSERT_TRUE(from_wire(request, routed));
  EXPECT_EQ(routed.market_id, 3);
  EXPECT_EQ(routed.input.kind, InputKind::admin);
  EXPECT_EQ(routed.input.admin_action, AdminAction::set_band_percent);
  EXPECT_EQ(routed.input.symbol, Symbol("ACME"));
  EXPECT_EQ(routed.input.account_id, 9U);
  EXPECT_EQ(routed.input.quantity, 250);
}

TEST(Wire, AnExecutionReportCarriesEveryFieldAndItsNumbers) {
  Report made;
  made.gateway_id = 7;
  made.account_id = 11;
  made.client_order_id = 12;
  made.original_client_order_id = 10;
  made.order_id = (3ULL << 48U) | 5U;
  made.exec_id = 77;
  made.trade_id = 8;
  made.symbol = Symbol("ACME");
  made.price = 100'200;
  made.stop_price = 100'100;
  made.quantity = 300;
  made.last_price = 100'150;
  made.last_quantity = 100;
  made.cumulative_quantity = 200;
  made.leaves_quantity = 100;
  made.cumulative_notional = 20'030'000;
  made.affected_orders = 2;
  made.exec_type = ExecType::trade;
  made.order_status = OrderStatus::partially_filled;
  made.reject_reason = RejectReason::too_late_to_cancel;
  made.side = Side::sell;
  made.type = OrderType::stop_limit;
  made.time_in_force = TimeInForce::fill_or_kill;
  made.aggressor = true;
  const Numbered numbered{.market_seq = 1000,
                          .stream_seq = 42,
                          .report_seq = 21,
                          .output = {.timestamp = 555, .market_id = 3, .body = made}};

  wire::ExecutionReport report;
  to_wire(numbered, report);
  EXPECT_EQ(report.market_id(), 3);
  EXPECT_EQ(report.market_seq(), 1000U);
  EXPECT_EQ(report.stream_seq(), 42U);
  EXPECT_EQ(report.timestamp(), 555);
  EXPECT_EQ(report.gateway_id(), 7U);
  EXPECT_EQ(report.account_id(), 11U);
  EXPECT_EQ(report.client_order_id(), 12U);
  EXPECT_EQ(report.original_client_order_id(), 10U);
  EXPECT_EQ(report.order_id(), (3ULL << 48U) | 5U);
  EXPECT_EQ(report.exec_id(), 77U);
  EXPECT_EQ(report.trade_id(), 8U);
  EXPECT_EQ(report.symbol(), "ACME");
  EXPECT_EQ(report.price(), 100'200);
  EXPECT_EQ(report.stop_price(), 100'100);
  EXPECT_EQ(report.quantity(), 300);
  EXPECT_EQ(report.last_price(), 100'150);
  EXPECT_EQ(report.last_quantity(), 100);
  EXPECT_EQ(report.cumulative_quantity(), 200);
  EXPECT_EQ(report.leaves_quantity(), 100);
  EXPECT_EQ(report.cumulative_notional(), 20'030'000);
  EXPECT_EQ(report.affected_orders(), 2U);
  EXPECT_EQ(report.report_seq(), 21U);
  EXPECT_EQ(report.exec_type(), wire::ExecType::TRADE);
  EXPECT_EQ(report.order_status(), wire::OrderStatus::PARTIALLY_FILLED);
  EXPECT_EQ(report.reject_reason(), wire::RejectReason::TOO_LATE_TO_CANCEL);
  EXPECT_EQ(report.side(), wire::Side::SELL);
  EXPECT_EQ(report.type(), wire::OrderType::STOP_LIMIT);
  EXPECT_EQ(report.time_in_force(), wire::TimeInForce::FILL_OR_KILL);
  EXPECT_TRUE(report.aggressor());
}

TEST(Wire, EachKindOfMarketDataBecomesItsBranch) {
  wire::MarketDataUpdate update;
  to_wire({.market_seq = 9,
           .stream_seq = 4,
           .output = {.timestamp = 5,
                      .market_id = 3,
                      .body = Trade{.symbol = Symbol("ACME"),
                                    .trade_id = 6,
                                    .price = 100'100,
                                    .quantity = 50,
                                    .aggressor = Side::sell}}},
          update);
  EXPECT_EQ(update.market_seq(), 9U);
  EXPECT_EQ(update.stream_seq(), 4U);
  EXPECT_EQ(update.timestamp(), 5);
  EXPECT_EQ(update.symbol(), "ACME");
  ASSERT_EQ(update.body()._d(), wire::MarketDataKind::TRADE_PRINT);
  EXPECT_EQ(update.body().trade().trade_id(), 6U);
  EXPECT_EQ(update.body().trade().price(), 100'100);
  EXPECT_EQ(update.body().trade().quantity(), 50);
  EXPECT_EQ(update.body().trade().aggressor(), wire::Side::SELL);

  to_wire({.output = {.body = LevelUpdate{.symbol = Symbol("BIG"),
                                          .price = 5'000'000,
                                          .quantity = 700,
                                          .order_count = 3,
                                          .side = Side::sell}}},
          update);
  EXPECT_EQ(update.symbol(), "BIG");
  ASSERT_EQ(update.body()._d(), wire::MarketDataKind::LEVEL);
  EXPECT_EQ(update.body().level().side(), wire::Side::SELL);
  EXPECT_EQ(update.body().level().price(), 5'000'000);
  EXPECT_EQ(update.body().level().quantity(), 700);
  EXPECT_EQ(update.body().level().order_count(), 3U);

  to_wire({.output = {.body = Statistics{.symbol = Symbol("ACME"),
                                         .open = 1,
                                         .high = 4,
                                         .low = 2,
                                         .last = 3,
                                         .volume = 5,
                                         .notional = 6}}},
          update);
  ASSERT_EQ(update.body()._d(), wire::MarketDataKind::STATISTICS);
  EXPECT_EQ(update.body().statistics().open(), 1);
  EXPECT_EQ(update.body().statistics().high(), 4);
  EXPECT_EQ(update.body().statistics().low(), 2);
  EXPECT_EQ(update.body().statistics().last(), 3);
  EXPECT_EQ(update.body().statistics().volume(), 5);
  EXPECT_EQ(update.body().statistics().notional(), 6);
}

// § Matching engine: a market whose journal is lost goes on under numbers nothing has had.
TEST(Outbox, OneThatBeginsAfterAnotherJournalCountsOnInEveryStreamAndSaysWhatIsGone) {
  constexpr std::uint64_t kAfter = std::uint64_t{1} << 32;
  Outbox outbox(3, 64);
  outbox.start_after(kAfter);
  Outbox::Range range;
  EXPECT_THAT(asked(outbox, Stream::market_data, 0, 5, kAfter, range), ElementsAre());
  EXPECT_EQ(range.first_available, kAfter + 1);

  const Numbered first = outbox.add(report_for(7));
  EXPECT_EQ(first.report_seq, kAfter + 1);
  EXPECT_EQ(first.stream_seq, kAfter + 1);
  EXPECT_EQ(first.market_seq, kAfter + 1);
  EXPECT_EQ(outbox.add(trade(1)).stream_seq, kAfter + 1);

  // Gateway 7 had five reports of the journal before; it hears that the next is the first there is.
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, 6, kAfter, range), ElementsAre());
  EXPECT_EQ(range.first_available, kAfter + 1);
  EXPECT_THAT(asked(outbox, Stream::execution_reports, 7, kAfter + 1, kAfter + 1, range),
              ElementsAre(kAfter + 1));

  // A gateway that comes after a snapshot begins there too.
  std::vector<std::byte> saved;
  outbox.save(saved);
  Outbox restored(3, 64);
  std::span<const std::byte> bytes = saved;
  ASSERT_TRUE(restored.load(bytes));
  EXPECT_EQ(restored.add(report_for(8)).stream_seq, kAfter + 1);
  EXPECT_EQ(restored.add(report_for(7)).stream_seq, kAfter + 2);
}

}  // namespace
}  // namespace dse::engine

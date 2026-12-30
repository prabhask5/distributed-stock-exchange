#include <gtest/gtest.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fastdds/dds/core/policy/QosPolicies.hpp>
#include <fastdds/rtps/common/SerializedPayload.hpp>

#include "dse/dds/report_rows.hpp"
#include "dse/wire/accountPubSubTypes.hpp"
#include "dse/wire/copyPubSubTypes.hpp"
#include "dse/wire/enginePubSubTypes.hpp"
#include "dse/wire/execPubSubTypes.hpp"
#include "dse/wire/firmsPubSubTypes.hpp"
#include "dse/wire/mdPubSubTypes.hpp"
#include "dse/wire/newsPubSubTypes.hpp"
#include "dse/wire/nodePubSubTypes.hpp"
#include "dse/wire/ordersPubSubTypes.hpp"
#include "dse/wire/refPubSubTypes.hpp"
#include "dse/wire/relayPubSubTypes.hpp"
#include "dse/wire/retransmitPubSubTypes.hpp"
#include "dse/wire/rpcPubSubTypes.hpp"
#include "dse/wire/snapshotPubSubTypes.hpp"

// § Messaging: every topic type and every union branch survives a round trip, and
// one sample of each is held as golden XCDR1 bytes, as it is on the wire, so that an encoding
// change is visible in review. To accept a deliberate change, run the test with DSE_UPDATE_GOLDEN=1
// and commit the files it rewrites.

namespace dse::wire {
namespace {

constexpr auto kRepresentation =
    eprosima::fastdds::dds::DataRepresentationId_t::XCDR_DATA_REPRESENTATION;

template <class Support, class Value>
std::vector<std::uint8_t> encode(const Value& value) {
  Support support;
  const std::uint32_t size = support.calculate_serialized_size(&value, kRepresentation);
  eprosima::fastdds::rtps::SerializedPayload_t payload(size);
  EXPECT_TRUE(support.serialize(&value, payload, kRepresentation));
  return {payload.data, payload.data + payload.length};
}

template <class Support, class Value>
bool decode(const std::vector<std::uint8_t>& bytes, Value& value) {
  Support support;
  eprosima::fastdds::rtps::SerializedPayload_t payload(static_cast<std::uint32_t>(bytes.size()));
  std::memcpy(payload.data, bytes.data(), bytes.size());
  payload.length = static_cast<std::uint32_t>(bytes.size());
  return support.deserialize(payload, &value);
}

std::string to_hex(const std::vector<std::uint8_t>& bytes) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string text;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    text += digits[bytes[i] >> 4U];
    text += digits[bytes[i] & 0xFU];
    text += (i % 16 == 15 || i + 1 == bytes.size()) ? '\n' : ' ';
  }
  return text;
}

/// Encodes, compares with tests/unit/idl/golden/<name>.hex, decodes, and compares with the sample.
template <class Support, class Value>
void check(const std::string& name, const Value& sample) {
  SCOPED_TRACE(name);
  const std::vector<std::uint8_t> bytes = encode<Support>(sample);
  ASSERT_FALSE(bytes.empty());

  const std::string path = std::string(DSE_SOURCE_DIR "/tests/unit/idl/golden/") + name + ".hex";
  // NOLINTNEXTLINE(concurrency-mt-unsafe): nothing changes the environment while tests run
  if (std::getenv("DSE_UPDATE_GOLDEN") != nullptr) {
    std::ofstream(path, std::ios::binary) << to_hex(bytes);
  }
  std::ifstream stream(path, std::ios::binary);
  ASSERT_TRUE(stream.good()) << "no golden file " << path;
  const std::string golden((std::istreambuf_iterator<char>(stream)),
                           std::istreambuf_iterator<char>());
  EXPECT_EQ(to_hex(bytes), golden) << "the encoding of " << name << " changed";

  Value decoded;
  ASSERT_TRUE(decode<Support>(bytes, decoded));
  EXPECT_TRUE(decoded == sample) << name << " did not survive the round trip";
}

// --- samples -----------------------------------------------------------------

ExecutionReport sample_report() {
  ExecutionReport report;
  report.market_id(2);
  report.market_seq(1001);
  report.stream_seq(501);
  report.timestamp(34'200'000'000'123);
  report.gateway_id(0xA1B2C3D4E5F60718ULL);
  report.account_id(42);
  report.client_order_id(7);
  report.original_client_order_id(6);
  report.order_id((2ULL << 48U) | 99);
  report.exec_id(12345);
  report.exec_type(ExecType::TRADE);
  report.order_status(OrderStatus::PARTIALLY_FILLED);
  report.reject_reason(RejectReason::NONE);
  report.symbol("ACME");
  report.side(Side::SELL);
  report.type(OrderType::LIMIT);
  report.time_in_force(TimeInForce::GOOD_TILL_CANCEL);
  report.price(1'234'500);
  report.stop_price(0);
  report.quantity(300);
  report.last_price(1'234'600);
  report.last_quantity(100);
  report.cumulative_quantity(200);
  report.leaves_quantity(100);
  report.cumulative_notional(246'910'000);
  report.trade_id(777);
  report.aggressor(true);
  report.trade_condition(TradeCondition::OPENING_CROSS);
  report.affected_orders(0);
  report.report_seq(4'000'000'123);
  report.display(OrderDisplay::ICEBERG);
  report.display_quantity(100);
  report.fee(-2'000);
  return report;
}

OrderRequest request_with(const OrderRequestBody& body) {
  OrderRequest request;
  request.protocol_version(PROTOCOL_VERSION);
  request.market_id(2);
  request.gateway_id(0xA1B2C3D4E5F60718ULL);
  request.gateway_seq(17);
  request.body(body);
  return request;
}

MarketDataUpdate update_with(const MarketDataBody& body) {
  MarketDataUpdate update;
  update.market_id(2);
  update.market_seq(1002);
  update.stream_seq(88);
  update.timestamp(34'200'000'000'456);
  update.symbol("ACME");
  update.body(body);
  return update;
}

Statistics sample_statistics() {
  Statistics statistics;
  statistics.previous_close(1'230'000);
  statistics.open(1'231'000);
  statistics.high(1'240'000);
  statistics.low(1'229'900);
  statistics.last(1'234'600);
  statistics.volume(150'000);
  statistics.notional(185'190'000'000);
  statistics.reference_price(1'234'000);
  statistics.lower_band(1'172'300);
  statistics.upper_band(1'295'700);
  statistics.limit_state(true);
  return statistics;
}

LevelChange sample_level(Side side, std::int64_t price) {
  LevelChange level;
  level.side(side);
  level.price(price);
  level.quantity(1'500);
  level.order_count(4);
  return level;
}

RetransmitReply reply_with(const RetransmitBody& body) {
  RetransmitReply reply;
  reply.protocol_version(PROTOCOL_VERSION);
  reply.market_id(2);
  reply.requester_id(0x1122334455667788ULL);
  reply.request_id(9);
  reply.body(body);
  return reply;
}

ServiceRequest rpc_request_with(const RpcRequestBody& body) {
  ServiceRequest request;
  request.protocol_version(PROTOCOL_VERSION);
  request.requester_id(0x1122334455667788ULL);
  request.correlation_id(31);
  request.body(body);
  return request;
}

ServiceReply rpc_reply_with(RpcStatus status, const RpcReplyBody& body) {
  ServiceReply reply;
  reply.protocol_version(PROTOCOL_VERSION);
  reply.requester_id(0x1122334455667788ULL);
  reply.correlation_id(31);
  reply.status(status);
  reply.body(body);
  return reply;
}

Candle sample_candle() {
  Candle candle;
  candle.start_time(1'800'000'000'000'000'000);
  candle.open(1'231'000);
  candle.high(1'240'000);
  candle.low(1'229'900);
  candle.close(1'234'600);
  candle.volume(9'000);
  candle.notional(11'111'400'000);
  return candle;
}

// --- dse.orders.v1 -------------------------------------------------------------

TEST(WireOrders, NewOrder) {
  OrderNew order;
  order.account_id(42);
  order.client_order_id(7);
  order.symbol("ACME");
  order.side(Side::BUY);
  order.type(OrderType::STOP_LIMIT);
  order.time_in_force(TimeInForce::GOOD_TILL_DATE);
  order.price(1'234'500);
  order.stop_price(1'230'000);
  order.quantity(300);
  order.all_or_none(true);
  order.self_trade_prevention(SelfTradePrevention::DECREMENT_AND_CANCEL);
  order.expire_time(57'600'000'000'000);
  order.display(OrderDisplay::ICEBERG);
  order.display_quantity(100);
  OrderRequestBody body;
  body.new_order(order);
  check<OrderRequestPubSubType>("order_request.new", request_with(body));
}

TEST(WireOrders, Cancel) {
  OrderCancel cancel;
  cancel.account_id(42);
  cancel.client_order_id(8);
  cancel.original_client_order_id(7);
  cancel.order_id((2ULL << 48U) | 99);
  cancel.symbol("ACME");
  OrderRequestBody body;
  body.cancel(cancel);
  check<OrderRequestPubSubType>("order_request.cancel", request_with(body));
}

TEST(WireOrders, Replace) {
  OrderReplace replace;
  replace.account_id(42);
  replace.client_order_id(9);
  replace.original_client_order_id(7);
  replace.order_id((2ULL << 48U) | 99);
  replace.symbol("ACME");
  replace.price(1'235'000);
  replace.stop_price(0);
  replace.quantity(200);
  OrderRequestBody body;
  body.replace(replace);
  check<OrderRequestPubSubType>("order_request.replace", request_with(body));
}

TEST(WireOrders, MassCancel) {
  OrderMassCancel mass_cancel;
  mass_cancel.account_id(42);
  mass_cancel.client_order_id(10);
  mass_cancel.scope(MassCancelScope::SYMBOL_ORDERS);
  mass_cancel.symbol("ACME");
  OrderRequestBody body;
  body.mass_cancel(mass_cancel);
  check<OrderRequestPubSubType>("order_request.mass_cancel", request_with(body));
}

TEST(WireOrders, Admin) {
  AdminCommand admin;
  admin.action(AdminAction::SET_BAND_PERCENT);
  admin.symbol("ACME");
  admin.account_id(0);
  admin.value(500);
  OrderRequestBody body;
  body.admin(admin);
  check<OrderRequestPubSubType>("order_request.admin", request_with(body));
}

TEST(WireOrders, SymbolOfMaximumLength) {
  OrderNew order;
  order.symbol("ABCDEFGH");
  OrderRequestBody body;
  body.new_order(order);
  OrderRequest decoded;
  ASSERT_TRUE(
      decode<OrderRequestPubSubType>(encode<OrderRequestPubSubType>(request_with(body)), decoded));
  EXPECT_EQ(std::string(decoded.body().new_order().symbol().c_str()), "ABCDEFGH");
}

// --- dse.exec.v1 ---------------------------------------------------------------

TEST(WireExec, ExecutionReport) {
  check<ExecutionReportPubSubType>("execution_report", sample_report());
}

TEST(WireExec, NegativeAndExtremeIntegersSurvive) {
  ExecutionReport report = sample_report();
  report.price(INT64_MIN);
  report.cumulative_notional(INT64_MAX);
  report.market_seq(UINT64_MAX);
  ExecutionReport decoded;
  ASSERT_TRUE(
      decode<ExecutionReportPubSubType>(encode<ExecutionReportPubSubType>(report), decoded));
  EXPECT_TRUE(decoded == report);
}

// --- dse.md.v1 -----------------------------------------------------------------

TEST(WireMarketData, Level) {
  MarketDataBody body;
  body.level(sample_level(Side::BUY, 1'234'500));
  check<MarketDataUpdatePubSubType>("market_data.level", update_with(body));
}

TEST(WireMarketData, Trade) {
  TradePrint trade;
  trade.trade_id(777);
  trade.price(1'234'600);
  trade.quantity(100);
  trade.aggressor(Side::BUY);
  trade.condition(TradeCondition::REGULAR);
  MarketDataBody body;
  body.trade(trade);
  check<MarketDataUpdatePubSubType>("market_data.trade", update_with(body));
}

TEST(WireMarketData, Statistics) {
  MarketDataBody body;
  body.statistics(sample_statistics());
  check<MarketDataUpdatePubSubType>("market_data.statistics", update_with(body));
}

TEST(WireMarketData, Phase) {
  PhaseChange phase;
  phase.phase(Phase::CLOSING_CALL);
  phase.scheduled_end(57'600'000'000'000);
  MarketDataBody body;
  body.phase(phase);
  MarketDataUpdate update = update_with(body);
  update.symbol("");
  check<MarketDataUpdatePubSubType>("market_data.phase", update);
}

TEST(WireMarketData, Indicative) {
  AuctionIndicative indicative;
  indicative.has_price(true);
  indicative.price(1'234'000);
  indicative.matched_quantity(25'000);
  indicative.imbalance_quantity(1'200);
  indicative.imbalance_side(Side::SELL);
  MarketDataBody body;
  body.indicative(indicative);
  check<MarketDataUpdatePubSubType>("market_data.indicative", update_with(body));
}

TEST(WireMarketData, Halt) {
  HaltChange halt;
  halt.reason(HaltReason::LIMIT_STATE_PAUSE);
  halt.scheduled_reopen(40'000'000'000'000);
  MarketDataBody body;
  body.halt(halt);
  check<MarketDataUpdatePubSubType>("market_data.halt", update_with(body));
}

// --- dse.snapshot.v1 -----------------------------------------------------------

TEST(WireSnapshot, BookSnapshot) {
  BookSnapshot snapshot;
  snapshot.market_id(2);
  snapshot.symbol("ACME");
  snapshot.market_seq(1002);
  snapshot.md_stream_seq(88);
  snapshot.timestamp(34'200'000'000'456);
  snapshot.snapshot_id(5);
  snapshot.chunk(1);
  snapshot.chunk_count(3);
  snapshot.request_id(9);
  snapshot.phase(Phase::CONTINUOUS);
  snapshot.halt_reason(HaltReason::NOT_HALTED);
  snapshot.statistics(sample_statistics());
  snapshot.levels({sample_level(Side::BUY, 1'234'500), sample_level(Side::SELL, 1'234'700)});
  check<BookSnapshotPubSubType>("book_snapshot", snapshot);
}

TEST(WireSnapshot, FullChunkSurvives) {
  BookSnapshot snapshot;
  std::vector<LevelChange> levels;
  levels.reserve(SNAPSHOT_LEVELS_PER_CHUNK);
  for (std::uint32_t i = 0; i < SNAPSHOT_LEVELS_PER_CHUNK; ++i) {
    levels.push_back(sample_level(Side::BUY, 1'000'000 + (100 * static_cast<std::int64_t>(i))));
  }
  snapshot.levels(levels);
  BookSnapshot decoded;
  ASSERT_TRUE(decode<BookSnapshotPubSubType>(encode<BookSnapshotPubSubType>(snapshot), decoded));
  EXPECT_TRUE(decoded == snapshot);
}

// --- dse.retransmit.*.v1 -------------------------------------------------------

TEST(WireRetransmit, Request) {
  RetransmitRequest request;
  request.protocol_version(PROTOCOL_VERSION);
  request.market_id(2);
  request.requester_id(0x1122334455667788ULL);
  request.request_id(9);
  request.stream(StreamKind::MARKET_DATA);
  request.first_seq(80);
  request.last_seq(87);
  request.gateway_id(3);
  check<RetransmitRequestPubSubType>("retransmit_request", request);
}

TEST(WireRetransmit, ReplyRangeDone) {
  RetransmitBody body;
  body.last_seq(87);
  check<RetransmitReplyPubSubType>("retransmit_reply.range_done", reply_with(body));
}

TEST(WireRetransmit, ReplyOutOfWindow) {
  RetransmitBody body;
  body.first_available_seq(85);
  check<RetransmitReplyPubSubType>("retransmit_reply.out_of_window", reply_with(body));
}

TEST(WireRetransmit, ReplyExecutionReport) {
  RetransmitBody body;
  body.report(sample_report());
  check<RetransmitReplyPubSubType>("retransmit_reply.execution_report", reply_with(body));
}

TEST(WireRetransmit, ReplyMarketData) {
  MarketDataBody md;
  md.level(sample_level(Side::SELL, 1'234'700));
  RetransmitBody body;
  body.update(update_with(md));
  check<RetransmitReplyPubSubType>("retransmit_reply.market_data", reply_with(body));
}

// --- dse.engine.v1 -------------------------------------------------------------

TEST(WireEngine, EngineStatus) {
  MarketStatus market;
  market.market_id(2);
  market.phase(Phase::CONTINUOUS);
  market.market_seq(1002);
  market.md_stream_seq(88);
  EngineStatus status;
  status.engine_id(0x0102030405060708ULL);
  status.protocol_version(PROTOCOL_VERSION);
  status.node_name("engine-a");
  status.health(EngineHealth::ENGINE_READY);
  status.markets({market});
  check<EngineStatusPubSubType>("engine_status", status);
}

// --- dse.node.v1 ---------------------------------------------------------------

TEST(WireNode, NodeStatus) {
  NodeStatus status;
  status.node_id(0x0807060504030201ULL);
  status.protocol_version(PROTOCOL_VERSION);
  status.kind(NodeKind::NODE_GATEWAY);
  status.node_name("gateway-a");
  status.health(NodeHealth::NODE_DEGRADED);
  status.messages(123'456'789);
  status.fix_sessions(3);
  status.web_connections(41);
  check<NodeStatusPubSubType>("node_status", status);
}

// --- dse.times.v1 --------------------------------------------------------------

TEST(WireNode, GatewayTimes) {
  AnswerTimes engine;
  engine.engine_id(0x1112131415161718ULL);
  engine.p50_us(4'900);
  engine.p99_us(15'000);
  engine.timed(1'000'000);
  GatewayTimes times;
  times.gateway_id(0x0807060504030201ULL);
  times.engines({engine});
  check<GatewayTimesPubSubType>("gateway_times", times);
}

// --- dse.firms.v1, dse.results.v1, dse.floor.v1 ----------------------------------

TEST(WireNews, Company) {
  Company company;
  company.symbol("QUILO");
  company.shares(21'000'000);
  company.base(482'000);
  company.earned(-1'200);
  company.expected(8'000);
  company.sales(412'000'000);
  company.results_day(62'003);
  company.results_at_bp(6'100);
  company.will_say(8'400);
  company.will_expect(8'600);
  company.dividend(2'500);
  company.dividend_day(62'005);
  company.split_into(4);
  company.split_from(1);
  company.split_day(62'006);
  company.lendable(2'210'400);
  company.lent(310'000);
  company.lending_bp(135);
  company.last_day(62'010);
  company.since_day(61'990);
  check<CompanyPubSubType>("company", company);
}

TEST(WireNews, RaceAndQuoting) {
  RaceRunner runner;
  runner.trader("fund-speed");
  runner.pulls(true);
  runner.nanoseconds(7'400);
  runner.won(true);
  runner.quantity(300);
  RaceRun race;
  race.symbol("QUILO");
  race.at(1'800'000'000'000'000'000);
  race.side(Side::SELL);
  race.price(482'100);
  race.runners({runner});
  check<RaceRunPubSubType>("race", race);
  Quoting quoting;
  quoting.symbol("QUILO");
  quoting.lead("maker-1");
  quoting.present_bp(9'920);
  quoting.at_best_bp(7'140);
  quoting.apart_bp(8);
  quoting.at(1'800'000'000'000'000'000);
  check<QuotingPubSubType>("quoting", quoting);
}

TEST(WireFirms, ClosedFirms) {
  ClosedFirm firm;
  firm.name("fund-leveraged");
  firm.firm_name("Cindervane Capital");
  firm.firm_id("cindervane-capital");
  firm.began(1'700'000'000'000'000'000);
  firm.ended(1'800'000'000'000'000'000);
  firm.made(-552'104'000'000);
  firm.capital(600'000'000'000);
  ClosedFirms closed;
  closed.at(1'800'000'000'000'000'000);
  closed.firms({firm});
  check<ClosedFirmsPubSubType>("closed_firms", closed);
}

TEST(WireFirms, FirmFigures) {
  FirmShares shares;
  shares.symbol("QUILO");
  shares.quantity(-1'800);
  FirmTrade trade;
  trade.symbol("ZEPHA");
  trade.side(Side::SELL);
  trade.quantity(2'400);
  trade.notional(1'157'040'000);
  FirmFigures figures;
  figures.account_id(0x0807060504030201ULL);
  figures.name("maker-1");
  figures.computed_at(1'800'000'000'000'000'000);
  figures.trading_day(125'000);
  figures.all_trades(812'345);
  figures.with_people(1'498);
  figures.trades(402'110);
  figures.shares(51'200'400);
  figures.made(-182'205'000);
  figures.open_orders(144);
  figures.last_minute(30'000'000);
  figures.minutes({840, 912});
  figures.last_day_shares({shares});
  figures.last_day_largest({trade});
  figures.firm_name("Ashlock Markets");
  figures.firm_id("ashlock-markets");
  figures.since(1'700'000'000'000'000'000);
  check<FirmFiguresPubSubType>("firm_figures", figures);
}

TEST(WireFirms, ResultChunk) {
  AgainstFirm against;
  against.firm_account_id(0x1112131415161718ULL);
  against.trades(2);
  against.made(-84'000);
  ResultRow row;
  row.account_id(0x0807060504030201ULL);
  row.display_name("swift-otter-4821");
  row.kind(AccountKind::GITHUB);
  row.firms({against});
  ResultChunk chunk;
  chunk.chunk(1);
  chunk.chunks(2);
  chunk.computed_at(1'800'000'000'000'000'000);
  chunk.rows({row});
  check<ResultChunkPubSubType>("result_chunk", chunk);
}

TEST(WireFirms, FloorSecond) {
  FloorCell cell;
  cell.symbol("QUILO");
  cell.account_id(0x0807060504030201ULL);
  cell.bought(48'200'000);
  cell.sold(24'100'000);
  cell.trades(3);
  FloorSecond second;
  second.second(1'800'000'000);
  second.cells({cell});
  check<FloorSecondPubSubType>("floor_second", second);
}

// --- dse.ref.v1 ----------------------------------------------------------------

TEST(WireReference, Market) {
  Schedule schedule;
  schedule.kind(ScheduleKind::COMPRESSED);
  schedule.closed_seconds(1200);
  schedule.pre_open_seconds(600);
  schedule.continuous_seconds(12'000);
  schedule.closing_call_seconds(600);
  schedule.closing_cutoff_seconds(120);
  schedule.holidays({20'270'101, 20'271'225});
  Market market;
  market.market_id(2);
  market.name("MARKET_B");
  market.schedule(schedule);
  market.max_gtc_days(90);
  ReferenceBody body;
  body.market(market);
  ReferenceRecord record;
  record.kind(ReferenceKind::MARKET_RECORD);
  record.id("2");
  record.revision(1);
  record.body(body);
  check<ReferenceRecordPubSubType>("reference.market", record);
}

TEST(WireReference, Instrument) {
  TickRule sub_dollar;
  sub_dollar.from_price(0);
  sub_dollar.tick(1);
  TickRule dollar;
  dollar.from_price(10'000);
  dollar.tick(100);
  Instrument instrument;
  instrument.symbol("ACME");
  instrument.market_id(2);
  instrument.display_name("Acme Anvils Inc.");
  instrument.sector("Industrials");
  instrument.tier(1);
  instrument.round_lot(100);
  instrument.reference_price(1'230'000);
  instrument.tick_table({sub_dollar, dollar});
  instrument.volatility(3000);
  instrument.gone(true);
  instrument.splits(2);
  ReferenceBody body;
  body.instrument(instrument);
  ReferenceRecord record;
  record.kind(ReferenceKind::INSTRUMENT_RECORD);
  record.id("ACME");
  record.revision(3);
  record.body(body);
  check<ReferenceRecordPubSubType>("reference.instrument", record);
}

// --- dse.rpc.*.v1 --------------------------------------------------------------

TEST(WireRpcRequest, LastPrices) {
  LastPricesRequest last_prices;
  last_prices.market_id(2);
  last_prices.after_symbol("ACME");
  RpcRequestBody body;
  body.last_prices(last_prices);
  check<ServiceRequestPubSubType>("rpc_request.last_prices", rpc_request_with(body));
}

TEST(WireRpcRequest, History) {
  HistoryRequest history;
  history.kind(HistoryKind::CANDLES);
  history.symbol("ACME");
  history.account_id(0);
  history.interval_seconds(60);
  history.from_time(1'800'000'000'000'000'000);
  history.to_time(1'800'003'600'000'000'000);
  history.cursor(0);
  RpcRequestBody body;
  body.history(history);
  check<ServiceRequestPubSubType>("rpc_request.history", rpc_request_with(body));
}

TEST(WireRpcRequest, OrderStatus) {
  OrderStatusRequest order_status;
  order_status.account_id(42);
  order_status.open_only(true);
  order_status.cursor(64);
  order_status.market_id(2);
  RpcRequestBody body;
  body.order_status(order_status);
  check<ServiceRequestPubSubType>("rpc_request.order_status", rpc_request_with(body));
}

TEST(WireRpcRequest, AccountLoad) {
  AccountLoadRequest account_load;
  account_load.account_id(42);
  account_load.after_symbol("");
  RpcRequestBody body;
  body.account_load(account_load);
  check<ServiceRequestPubSubType>("rpc_request.account_load", rpc_request_with(body));
}

TEST(WireRpcRequest, AccountChange) {
  AccountChangeRequest change;
  change.action(AccountAction::MERGE);
  change.request_key(0x1122334455667788ULL);
  change.account_id(1'000'042);
  change.other_account_id(1'000'007);
  change.github_id(583231);
  change.github_login("octocat");
  change.keep(MergeKeep::KEEP_BOTH);
  change.self_trade_prevention(SelfTradePrevention::CANCEL_BOTH);
  RpcRequestBody body;
  body.account_change(change);
  check<ServiceRequestPubSubType>("rpc_request.account_change", rpc_request_with(body));
}

TEST(WireRpcRequest, CredentialChange) {
  CredentialChangeRequest change;
  change.action(CredentialAction::CREATE_API_TOKEN);
  change.request_key(0x1122334455667788ULL);
  change.account_id(1'000'042);
  change.credential_id(7);
  change.secret("dse_FAKEFAKE_0123456789abcdefghijklmnopqrstuv");
  change.label("dashboard");
  change.scope(TokenScope::SCOPE_TRADE);
  change.cancel_on_disconnect(true);
  RpcRequestBody body;
  body.credential_change(change);
  check<ServiceRequestPubSubType>("rpc_request.credential_change", rpc_request_with(body));
}

TEST(WireRpcRequest, Leaderboard) {
  LeaderboardRequest leaderboard;
  leaderboard.period(LeaderboardPeriod::PERIOD_ALL);
  leaderboard.account_id(1'000'042);
  RpcRequestBody body;
  body.leaderboard(leaderboard);
  check<ServiceRequestPubSubType>("rpc_request.leaderboard", rpc_request_with(body));
}

TEST(WireRpcRequest, Lease) {
  LeaseRequest lease;
  lease.action(LeaseAction::RENEW);
  lease.account_id(42);
  lease.gateway_id(0xA1B2C3D4E5F60718ULL);
  lease.instead_of_gateway_id(0x1122334455667788ULL);
  RpcRequestBody body;
  body.lease(lease);
  check<ServiceRequestPubSubType>("rpc_request.lease", rpc_request_with(body));
}

TEST(WireRpcRequest, CredentialCheck) {
  CredentialCheckRequest credential_check;
  credential_check.kind(CredentialKind::FIX_LOGON);
  credential_check.identity("TRADER1");
  credential_check.secret("FAKE-secret-for-tests");
  RpcRequestBody body;
  body.credential_check(credential_check);
  check<ServiceRequestPubSubType>("rpc_request.credential_check", rpc_request_with(body));
}

TEST(WireRpcReply, LastPrices) {
  LastPrice price;
  price.symbol("ACME");
  price.last(1'234'600);
  price.previous_close(1'230'000);
  LastPricesPage page;
  page.prices({price});
  page.last_page(true);
  page.recorded((7ULL << 32U) + 98'765);
  RpcReplyBody body;
  body.last_prices(page);
  check<ServiceReplyPubSubType>("rpc_reply.last_prices", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, HistoryCandles) {
  HistoryRows rows;
  rows.candles({sample_candle()});
  HistoryPage page;
  page.rows(rows);
  page.next_cursor(64);
  RpcReplyBody body;
  body.history(page);
  check<ServiceReplyPubSubType>("rpc_reply.history_candles",
                                rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, HistoryDayStats) {
  HistoryRows rows;
  rows.candles({sample_candle()});
  rows._d(HistoryKind::DAY_STATS);
  HistoryPage page;
  page.rows(rows);
  page.next_cursor(0);
  RpcReplyBody body;
  body.history(page);
  check<ServiceReplyPubSubType>("rpc_reply.history_day_stats",
                                rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, HistoryTrades) {
  TradeRecord trade;
  trade.trade_id(777);
  trade.time(1'800'000'000'000'000'000);
  trade.price(1'234'600);
  trade.quantity(100);
  trade.aggressor(Side::SELL);
  trade.condition(TradeCondition::CLOSING_CROSS);
  HistoryRows rows;
  rows.trades({trade});
  HistoryPage page;
  page.rows(rows);
  page.next_cursor(0);
  RpcReplyBody body;
  body.history(page);
  check<ServiceReplyPubSubType>("rpc_reply.history_trades",
                                rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, HistoryExecutions) {
  std::vector<ReportRow> reports;
  HistoryPage page;
  dds::put_report(reports, page.more(), sample_report());
  HistoryRows rows;
  rows.executions(reports);
  page.rows(rows);
  page.next_cursor(0);
  RpcReplyBody body;
  body.history(page);
  check<ServiceReplyPubSubType>("rpc_reply.history_executions",
                                rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, OrderStatus) {
  OrderStatusPage page;
  dds::put_report(page.orders(), page.more(), sample_report());
  page.next_cursor(0);
  Counted counted;
  counted.market_id(2);
  counted.report_seq(98'765);
  page.counted({counted});
  RpcReplyBody body;
  body.order_status(page);
  check<ServiceReplyPubSubType>("rpc_reply.order_status", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, Account) {
  Position position;
  position.symbol("ACME");
  position.quantity(-250);
  position.cost(12'025'000);
  AccountPage account;
  account.account_id(42);
  account.kind(AccountKind::GITHUB);
  account.display_name("octocat");
  account.self_trade_prevention(SelfTradePrevention::CANCEL_OLDEST);
  account.cash(1'000'000'0000);
  account.positions({position});
  account.last_page(true);
  account.github_id(583231);
  Counted counted;
  counted.market_id(2);
  counted.report_seq(98'765);
  account.counted({counted});
  RpcReplyBody body;
  body.account(account);
  check<ServiceReplyPubSubType>("rpc_reply.account", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, AccountChange) {
  AccountChangeReply changed;
  changed.account_id(1'000'007);
  changed.existed(true);
  RpcReplyBody body;
  body.account_change(changed);
  check<ServiceReplyPubSubType>("rpc_reply.account_change",
                                rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, Credentials) {
  CredentialInfo info;
  info.credential_id(7);
  info.kind(CredentialKind::FIX_LOGON);
  info.identity("DSE-ABCDEFGH23");
  info.label("trading bot");
  info.scope(TokenScope::SCOPE_TRADE);
  info.cancel_on_disconnect(true);
  info.created_at(1'800'000'000'000'000'000);
  info.last_used_at(1'800'000'015'000'000'000);
  info.revoked(false);
  CredentialPage page;
  page.credentials({info});
  page.last_page(true);
  RpcReplyBody body;
  body.credentials(page);
  check<ServiceReplyPubSubType>("rpc_reply.credentials", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, Leaderboard) {
  LeaderboardRow first;
  first.rank(1);
  first.account_id(1'000'007);
  first.display_name("octocat");
  first.kind(AccountKind::GITHUB);
  first.equity(1'100'000'000);
  first.return_bp(1000);
  LeaderboardRow own;
  own.rank(42);
  own.account_id(1'000'042);
  own.display_name("swift-otter-4821");
  own.kind(AccountKind::GUEST);
  own.equity(950'000'000);
  own.return_bp(-500);
  LeaderboardPage page;
  page.rows({first});
  page.own(own);
  page.accounts(57);
  page.computed_at(1'800'000'000'000'000'000);
  RpcReplyBody body;
  body.leaderboard(page);
  check<ServiceReplyPubSubType>("rpc_reply.leaderboard", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, Lease) {
  LeaseReply lease;
  lease.granted(false);
  lease.holder_gateway_id(0x0F0E0D0C0B0A0908ULL);
  lease.expires_at(1'800'000'015'000'000'000);
  RpcReplyBody body;
  body.lease(lease);
  check<ServiceReplyPubSubType>("rpc_reply.lease", rpc_reply_with(RpcStatus::RPC_OK, body));
}

TEST(WireRpcReply, CredentialCheck) {
  CredentialCheckReply credential_check;
  credential_check.valid(true);
  credential_check.account_id(42);
  credential_check.credential_id(3);
  credential_check.cancel_on_disconnect(true);
  credential_check.scope(TokenScope::SCOPE_TRADE);
  RpcReplyBody body;
  body.credential_check(credential_check);
  check<ServiceReplyPubSubType>("rpc_reply.credential_check",
                                rpc_reply_with(RpcStatus::RPC_VERSION_MISMATCH, body));
}

TEST(WireRpcReply, FullPageOfExecutionsSurvives) {
  OrderStatusPage page;
  for (std::uint32_t row = 0; row < RPC_PAGE_ROWS; ++row) {
    dds::put_report(page.orders(), page.more(), sample_report());
  }
  RpcReplyBody body;
  body.order_status(page);
  const ServiceReply reply = rpc_reply_with(RpcStatus::RPC_OK, body);
  ServiceReply decoded;
  ASSERT_TRUE(decode<ServiceReplyPubSubType>(encode<ServiceReplyPubSubType>(reply), decoded));
  EXPECT_TRUE(decoded == reply);
  const std::vector<ExecutionReport> reports = dds::reports_of(decoded.body().order_status());
  ASSERT_EQ(reports.size(), RPC_PAGE_ROWS);
  EXPECT_TRUE(reports.back() == sample_report());
}

// --- dse.account.v1 ------------------------------------------------------------

TEST(WireAccount, AccountEvent) {
  AccountEvent event;
  event.kind(AccountEventKind::ACCOUNT_MERGED);
  event.account_id(42);
  event.gateway_id(0);
  event.other_account_id(43);
  event.amount(0);
  event.event_seq(5);
  check<AccountEventPubSubType>("account_event", event);
}

// --- dse.copy.v1 ---------------------------------------------------------------

CopyPosition copy_position(std::uint64_t seq) {
  CopyPosition position;
  position.term(3);
  position.leader(77);
  position.seq(seq);
  return position;
}

CopyMessage copy_with(const CopyBody& body) {
  CopyMessage message;
  message.protocol_version(PROTOCOL_VERSION);
  message.from_copy(77);
  message.from_life(5);
  message.to_copy(78);
  message.body(body);
  return message;
}

TEST(WireCopy, Stands) {
  CopyStands stands;
  stands.position(copy_position(41));
  stands.schema(10);
  stands.recorded(1'000);
  stands.following(77);
  stands.complete(true);
  CopyBody body;
  body.stands(stands);
  check<CopyMessagePubSubType>("copy.stands", copy_with(body));
}

TEST(WireCopy, Leads) {
  CopyJudged judged;
  judged.copy(79);
  judged.at(copy_position(12));
  CopyLeads leads;
  leads.position(copy_position(42));
  leads.schema(10);
  leads.in_step({78});
  leads.need_file({judged});
  CopyBody body;
  body.leads(leads);
  check<CopyMessagePubSubType>("copy.leads", copy_with(body));
}

TEST(WireCopy, Change) {
  CopyChange change;
  change.term(3);
  change.seq(43);
  change.part(1);
  change.parts(2);
  change.bytes({0x54, 0x0B, 0x01});
  CopyBody body;
  body.change(change);
  check<CopyMessagePubSubType>("copy.change", copy_with(body));
}

TEST(WireCopy, AFileAskedForAndSent) {
  CopyWantsFile wants;
  wants.file_id(9);
  wants.offset(32'768);
  CopyBody body;
  body.wants_file(wants);
  check<CopyMessagePubSubType>("copy.wants_file", copy_with(body));
  CopyFile file;
  file.file_id(9);
  file.size(32'770);
  file.offset(32'768);
  file.sha256(std::vector<std::uint8_t>(32, 0xAB));
  file.bytes({1, 2});
  body.file(file);
  check<CopyMessagePubSubType>("copy.file", copy_with(body));
}

TEST(WireCopy, Leaves) {
  CopyLeaves leaves;
  leaves.position(copy_position(44));
  leaves.heir(78);
  CopyBody body;
  body.leaves(leaves);
  check<CopyMessagePubSubType>("copy.leaves", copy_with(body));
}

// --- dse.relay.v1 --------------------------------------------------------------

RelayMessage relay_with(const RelayBody& body) {
  RelayMessage message;
  message.protocol_version(PROTOCOL_VERSION);
  message.from_gateway(0xA1B2C3D4E5F60718ULL);
  message.to_gateway(0x1122334455667788ULL);
  message.relay_seq(31);
  message.session(7);
  message.body(body);
  return message;
}

TEST(WireRelay, Open) {
  RelayOpen open;
  open.account_id(42);
  open.kind(RelaySessionKind::RELAY_WEB);
  open.cancel_on_disconnect(true);
  open.credential_id(9);
  RelayBody body;
  body.open(open);
  check<RelayMessagePubSubType>("relay.open", relay_with(body));
}

TEST(WireRelay, Order) {
  OrderCancel cancel;
  cancel.account_id(42);
  cancel.client_order_id(9);
  cancel.order_id(5551);
  RelayOrder order;
  order.cancel(cancel);
  RelayBody body;
  body.order(order);
  check<RelayMessagePubSubType>("relay.order", relay_with(body));
}

TEST(WireRelay, Report) {
  RelayBody body;
  body.report(dds::row_of(sample_report()));
  RelayMessage message = relay_with(body);
  message.more(dds::more_of(sample_report()));
  check<RelayMessagePubSubType>("relay.report", message);
}

TEST(WireRelay, Account) {
  RelayPosition position;
  position.symbol("ACME");
  position.quantity(500);
  position.reserved(100);
  position.cost(200'000'000);
  RelayAccount account;
  account.cash(1'000'000'000);
  account.reserved_cash(50'000'000);
  account.positions({position});
  account.first_page(true);
  account.last_page(true);
  RelayBody body;
  body.account(account);
  check<RelayMessagePubSubType>("relay.account", relay_with(body));
}

TEST(WireRelay, Ended) {
  RelayBody body;
  body.ended(RelayEnd::RELAY_LEASE_LOST);
  check<RelayMessagePubSubType>("relay.ended", relay_with(body));
}

TEST(WireRelay, WhatSaysNoMore) {
  for (const auto& [name, kind] : {std::pair{"relay.close", RelayKind::CLOSE_SESSION},
                                   std::pair{"relay.opened", RelayKind::SESSION_OPENED},
                                   std::pair{"relay.ready", RelayKind::SESSION_READY},
                                   std::pair{"relay.alive", RelayKind::RELAY_ALIVE}}) {
    RelayBody body;
    body.nothing(true);
    body._d(kind);
    check<RelayMessagePubSubType>(name, relay_with(body));
  }
}

// --- every type ----------------------------------------------------------------

TEST(Wire, TruncatedBytesAreRejectedNotMisread) {
  std::vector<std::uint8_t> bytes = encode<ExecutionReportPubSubType>(sample_report());
  bytes.resize(bytes.size() / 2);
  ExecutionReport decoded;
  EXPECT_FALSE(decode<ExecutionReportPubSubType>(bytes, decoded));
}

// Found by the wire_decode fuzz target: a history page whose sequence claims far
// more rows than the message holds. Unpatched Fast CDR sized a 22 GB allocation
// from that length; the patched library (deploy/vcpkg-ports/fastcdr) refuses it.
TEST(Wire, SequenceLengthBeyondTheMessageIsRejectedBeforeAllocating) {
  const std::vector<std::uint8_t> bytes{
      0x00, 0x09, 0x00, 0x00, 0x68, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x88, 0x77, 0x66,
      0x55, 0x44, 0x33, 0x22, 0x11, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x4c, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00, 0x38,
      0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x55, 0x44, 0x33, 0x22,
      0x11, 0x1f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x4c, 0x00,
      0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x44, 0x00, 0x00, 0x00, 0x38, 0x00, 0x00, 0x00, 0x01,
      0x00, 0x00, 0x00, 0x00, 0x28, 0x00, 0x00, 0x00, 0x09, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0xb4, 0x93, 0x26, 0x76, 0xe2, 0xfa, 0x18, 0xa8, 0xd6, 0x12, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
      0x00, 0x09, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xb4, 0x93, 0x26, 0x76,
      0xe2, 0xfa, 0x18, 0xa8, 0xd6, 0x12, 0x00, 0x00, 0x00, 0x00, 0x00, 0x64, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00};
  ServiceReply decoded;
  EXPECT_FALSE(decode<ServiceReplyPubSubType>(bytes, decoded));
}

// Found by the wire_decode fuzz target: an encapsulation header that claims
// two bytes of padding at the end of a message that has nothing after the
// header. Unpatched Fast CDR moved the end of its buffer before the read
// position and read past the message; the patched library refuses the header.
TEST(Wire, PaddingBeyondTheMessageIsRejected) {
  const std::vector<std::uint8_t> bytes{0x00, 0x00, 0x00, 0x7a};
  OrderRequest decoded;
  EXPECT_FALSE(decode<OrderRequestPubSubType>(bytes, decoded));
}

}  // namespace
}  // namespace dse::wire

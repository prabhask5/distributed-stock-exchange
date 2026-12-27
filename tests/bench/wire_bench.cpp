// dse-bench-wire: what encoding and decoding an execution report and an order
// costs through the generated type support (XCDR2, @appendable), against a
// copy of the same bytes. Informative: it is the measurement behind § Messaging, on the
// choice of @appendable over @final with data sharing.

#include <benchmark/benchmark.h>

#include <cstring>

#include <fastdds/dds/core/policy/QosPolicies.hpp>
#include <fastdds/rtps/common/SerializedPayload.hpp>

#include "dse/wire/execPubSubTypes.hpp"
#include "dse/wire/ordersPubSubTypes.hpp"

namespace dse::wire {
namespace {

constexpr auto kRepresentation =
    eprosima::fastdds::dds::DataRepresentationId_t::XCDR2_DATA_REPRESENTATION;

ExecutionReport a_report() {
  ExecutionReport report;
  report.market_id(1);
  report.market_seq(123'456);
  report.stream_seq(4'567);
  report.timestamp(1'790'000'000'000'000'000);
  report.gateway_id(3);
  report.account_id(42);
  report.client_order_id(77);
  report.order_id(9'001);
  report.exec_id(12'345);
  report.exec_type(ExecType::TRADE);
  report.order_status(OrderStatus::PARTIALLY_FILLED);
  report.price(4'872'000);
  report.quantity(500);
  report.last_price(4'872'000);
  report.last_quantity(100);
  report.cumulative_quantity(100);
  report.leaves_quantity(400);
  report.cumulative_notional(487'200'000);
  report.trade_id(555);
  report.report_seq(98'765);
  return report;
}

OrderRequest an_order() {
  OrderNew order;
  order.client_order_id(77);
  order.account_id(42);
  order.side(Side::BUY);
  order.type(OrderType::LIMIT);
  order.price(4'872'000);
  order.quantity(500);
  OrderRequest request;
  request.protocol_version(1);
  request.market_id(1);
  request.gateway_id(3);
  request.gateway_seq(4'567);
  request.body().new_order(order);
  return request;
}

template <class Support, class Value>
void encode(benchmark::State& state, const Value& value) {
  Support support;
  eprosima::fastdds::rtps::SerializedPayload_t payload(
      support.calculate_serialized_size(&value, kRepresentation));
  for (auto _ : state) {
    payload.length = 0;
    payload.pos = 0;
    benchmark::DoNotOptimize(support.serialize(&value, payload, kRepresentation));
    benchmark::DoNotOptimize(payload.data);
  }
  state.counters["bytes"] = payload.length;
}

template <class Support, class Value>
void decode(benchmark::State& state, const Value& value) {
  Support support;
  eprosima::fastdds::rtps::SerializedPayload_t payload(
      support.calculate_serialized_size(&value, kRepresentation));
  (void)support.serialize(&value, payload, kRepresentation);
  Value out;
  for (auto _ : state) {
    payload.pos = 0;
    benchmark::DoNotOptimize(support.deserialize(payload, &out));
    benchmark::DoNotOptimize(&out);
  }
}

// What data sharing would cost at best: the sample copied, as plain bytes.
template <class Value>
void copy(benchmark::State& state, const Value& value) {
  Value out;
  for (auto _ : state) {
    std::memcpy(static_cast<void*>(&out), static_cast<const void*>(&value), sizeof(Value));
    benchmark::DoNotOptimize(&out);
  }
}

void report_encode(benchmark::State& state) {
  encode<ExecutionReportPubSubType>(state, a_report());
}
void report_decode(benchmark::State& state) {
  decode<ExecutionReportPubSubType>(state, a_report());
}
void report_copy(benchmark::State& state) { copy(state, a_report()); }
void order_encode(benchmark::State& state) { encode<OrderRequestPubSubType>(state, an_order()); }
void order_decode(benchmark::State& state) { decode<OrderRequestPubSubType>(state, an_order()); }

BENCHMARK(report_encode);
BENCHMARK(report_decode);
BENCHMARK(report_copy);
BENCHMARK(order_encode);
BENCHMARK(order_decode);

}  // namespace
}  // namespace dse::wire

BENCHMARK_MAIN();

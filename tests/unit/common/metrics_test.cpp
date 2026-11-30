#include <gtest/gtest.h>

#include "dse/common/metrics.hpp"

namespace dse {
namespace {

TEST(Metrics, RendersPrometheusTextInRegistrationOrder) {
  MetricsRegistry registry;
  Counter& orders = registry.counter("dse_orders_total", "Orders received");
  Gauge& depth = registry.gauge("dse_queue_depth", "Messages waiting");
  orders.increment();
  orders.increment(41);
  depth.set(-3);

  EXPECT_EQ(registry.render(),
            "# HELP dse_orders_total Orders received\n"
            "# TYPE dse_orders_total counter\n"
            "dse_orders_total 42\n"
            "# HELP dse_queue_depth Messages waiting\n"
            "# TYPE dse_queue_depth gauge\n"
            "dse_queue_depth -3\n");
}

TEST(Metrics, SeriesOfOneMetricShareItsHeader) {
  MetricsRegistry registry;
  registry.counter("dse_messages_total", "Messages", {{"topic", "orders"}}).increment(2);
  registry.counter("dse_messages_total", "Messages", {{"topic", "reports"}, {"market", "A"}})
      .increment(3);

  EXPECT_EQ(registry.render(),
            "# HELP dse_messages_total Messages\n"
            "# TYPE dse_messages_total counter\n"
            "dse_messages_total{topic=\"orders\"} 2\n"
            "dse_messages_total{topic=\"reports\",market=\"A\"} 3\n");
}

TEST(Metrics, EscapesHelpAndLabelValues) {
  MetricsRegistry registry;
  registry.gauge("dse_info", "a \\ b\nc", {{"path", "C:\\dir \"x\"\n"}}).set(1);

  EXPECT_EQ(registry.render(),
            "# HELP dse_info a \\\\ b\\nc\n"
            "# TYPE dse_info gauge\n"
            "dse_info{path=\"C:\\\\dir \\\"x\\\"\\n\"} 1\n");
}

TEST(Metrics, ReferencesStayValidAsTheRegistryGrows) {
  MetricsRegistry registry;
  Counter& first = registry.counter("dse_first_total", "First");
  for (int i = 0; i < 1000; ++i) {
    registry.gauge("dse_filler", "Filler", {{"i", std::to_string(i)}});
  }
  first.increment(5);
  EXPECT_EQ(first.value(), 5U);
  EXPECT_EQ(registry.render().find("dse_first_total 5"),
            std::string("# HELP dse_first_total First\n"
                        "# TYPE dse_first_total counter\n")
                .size());
}

}  // namespace
}  // namespace dse

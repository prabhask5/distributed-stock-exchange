#include "dse/data/reference.hpp"

#include <algorithm>
#include <format>

namespace dse::data {

wire::ReferenceRecord to_wire(const SeedMarket& market, std::uint32_t instruments) {
  wire::Schedule schedule;
  schedule.kind(market.schedule_kind == "real" ? wire::ScheduleKind::REAL
                                               : wire::ScheduleKind::COMPRESSED);
  schedule.closed_seconds(static_cast<std::uint32_t>(market.closed_seconds));
  schedule.pre_open_seconds(static_cast<std::uint32_t>(market.pre_open_seconds));
  schedule.continuous_seconds(static_cast<std::uint32_t>(market.continuous_seconds));
  schedule.closing_call_seconds(static_cast<std::uint32_t>(market.closing_call_seconds));
  schedule.closing_cutoff_seconds(static_cast<std::uint32_t>(market.closing_cutoff_seconds));
  for (const std::int64_t day : market.holidays) {
    schedule.holidays().push_back(static_cast<std::uint32_t>(day));
  }
  wire::Market made;
  made.market_id(market.market_id);
  made.name(market.name);
  made.schedule(schedule);
  made.max_gtc_days(static_cast<std::uint32_t>(market.max_gtc_days));

  made.instruments(instruments);

  wire::ReferenceRecord record;
  record.kind(wire::ReferenceKind::MARKET_RECORD);
  record.id(std::to_string(market.market_id));
  record.revision(static_cast<std::uint32_t>(market.revision));
  record.body().market(made);
  return record;
}

wire::ReferenceRecord to_wire(const SeedInstrument& instrument) {
  wire::Instrument made;
  made.symbol(instrument.symbol);
  made.market_id(instrument.market_id);
  made.display_name(instrument.display_name);
  made.sector(instrument.sector);
  made.tier(static_cast<std::uint8_t>(instrument.tier));
  made.round_lot(static_cast<std::uint32_t>(instrument.round_lot));
  made.reference_price(instrument.reference_price);
  made.volatility(static_cast<std::uint32_t>(instrument.volatility));
  made.gone(instrument.gone);
  made.splits(static_cast<std::uint32_t>(instrument.splits));
  const auto add_rule = [&made](std::int64_t from_price, std::int64_t tick) {
    wire::TickRule rule;
    rule.from_price(from_price);
    rule.tick(tick);
    made.tick_table().push_back(rule);
  };
  if (instrument.tick_table.empty()) {
    // The exchange's (§ Market rules): a hundredth of a cent below a dollar, a cent from there.
    add_rule(0, 1);
    add_rule(10'000, 100);
  }
  for (const SeedTickRule& rule : instrument.tick_table) {
    add_rule(rule.from_price, rule.tick);
  }

  wire::ReferenceRecord record;
  record.kind(wire::ReferenceKind::INSTRUMENT_RECORD);
  record.id(instrument.symbol);
  record.revision(static_cast<std::uint32_t>(instrument.revision));
  record.body().instrument(made);
  return record;
}

std::expected<std::size_t, std::string> publish_reference_data(
    dds::Writer<wire::ReferenceRecord>& writer, const Seed& reference) {
  std::size_t written = 0;
  for (const SeedMarket& market : reference.markets) {
    const auto its =
        std::ranges::count(reference.instruments, market.market_id, &SeedInstrument::market_id);
    if (!writer.write(to_wire(market, static_cast<std::uint32_t>(its)))) {
      return std::unexpected(std::format("market {} was not taken", market.market_id));
    }
    ++written;
  }
  for (const SeedInstrument& instrument : reference.instruments) {
    if (!writer.write(to_wire(instrument))) {
      return std::unexpected(std::format("instrument {} was not taken", instrument.symbol));
    }
    ++written;
  }
  return written;
}

}  // namespace dse::data

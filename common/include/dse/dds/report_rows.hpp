#pragma once

#include <cstddef>
#include <vector>

#include "dse/wire/exec.hpp"
#include "dse/wire/rpc.hpp"

/// Execution reports inside other messages (`ReportRow` and `ReportMore` in `idl/exec.idl`): on the
/// pages that the data service answers with, and passed on between gateways. What a release that
/// knew fewer fields has sent is read too.
namespace dse::dds {

namespace detail {
template <class To, class From>
void copy_report(To& to, const From& from) {
  to.market_id(from.market_id());
  to.market_seq(from.market_seq());
  to.stream_seq(from.stream_seq());
  to.timestamp(from.timestamp());
  to.gateway_id(from.gateway_id());
  to.account_id(from.account_id());
  to.client_order_id(from.client_order_id());
  to.original_client_order_id(from.original_client_order_id());
  to.order_id(from.order_id());
  to.exec_id(from.exec_id());
  to.exec_type(from.exec_type());
  to.order_status(from.order_status());
  to.reject_reason(from.reject_reason());
  to.symbol(from.symbol());
  to.side(from.side());
  to.type(from.type());
  to.time_in_force(from.time_in_force());
  to.price(from.price());
  to.stop_price(from.stop_price());
  to.quantity(from.quantity());
  to.last_price(from.last_price());
  to.last_quantity(from.last_quantity());
  to.cumulative_quantity(from.cumulative_quantity());
  to.leaves_quantity(from.leaves_quantity());
  to.cumulative_notional(from.cumulative_notional());
  to.trade_id(from.trade_id());
  to.aggressor(from.aggressor());
  to.trade_condition(from.trade_condition());
  to.affected_orders(from.affected_orders());
  to.report_seq(from.report_seq());
}
}  // namespace detail

/// What a row of `report` does not have.
[[nodiscard]] inline wire::ReportMore more_of(const wire::ExecutionReport& report) {
  wire::ReportMore more;
  more.display(report.display());
  more.display_quantity(report.display_quantity());
  more.fee(report.fee());
  return more;
}
[[nodiscard]] inline wire::ReportRow row_of(const wire::ExecutionReport& report) {
  wire::ReportRow row;
  detail::copy_report(row, report);
  return row;
}
[[nodiscard]] inline wire::ExecutionReport report_of(const wire::ReportRow& row,
                                                     const wire::ReportMore& more) {
  wire::ExecutionReport report;
  detail::copy_report(report, row);
  report.display(more.display());
  report.display_quantity(more.display_quantity());
  report.fee(more.fee());
  return report;
}

/// Adds a report to `rows` of a page, and what a row does not have to its `more`.
inline void put_report(std::vector<wire::ReportRow>& rows, std::vector<wire::ReportMore>& more,
                       const wire::ExecutionReport& report) {
  rows.push_back(row_of(report));
  more.push_back(more_of(report));
}

[[nodiscard]] inline std::vector<wire::ExecutionReport> reports_of(
    const std::vector<wire::ReportRow>& rows, const std::vector<wire::ReportMore>& more) {
  std::vector<wire::ExecutionReport> reports;
  reports.reserve(rows.size());
  for (std::size_t i = 0; i < rows.size(); ++i) {
    reports.push_back(
        report_of(rows[i], more.size() == rows.size() ? more[i] : wire::ReportMore{}));
  }
  return reports;
}
[[nodiscard]] inline std::vector<wire::ExecutionReport> reports_of(
    const wire::OrderStatusPage& page) {
  return reports_of(page.orders(), page.more());
}

}  // namespace dse::dds

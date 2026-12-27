#pragma once

#include "dse/common/service.hpp"

namespace dse::data {

/// The data service's own part of its process (§ Data service): opens the database
/// in `DSE_DATA_DIR`, loads the seed if it has no reference data, runs the
/// embedded discovery server if one is configured, joins DDS, publishes the
/// reference data, answers requests, and records every market's execution
/// reports and market data. Health is ready when all of that is up, and
/// `degraded` from the moment an execution report is found to be lost for good.
[[nodiscard]] std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_data_service(
    const ServiceContext& context);

/// `dse-data-service rebuild`: checks the balances and positions against the
/// accounts and the executions they follow from, and makes them again if
/// they differ. For a service that is stopped. Exit status 0, or 1 when the
/// database cannot be used.
[[nodiscard]] int rebuild_command(const Config& config, std::string& output, std::string& error);

}  // namespace dse::data

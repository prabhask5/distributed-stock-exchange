#pragma once

#include "dse/common/service.hpp"

namespace dse::data {

/// The data service's own part of its process (spec 06): opens the database
/// in `DSE_DATA_DIR`, loads the seed if it has no reference data, runs the
/// embedded discovery server if one is configured, joins DDS, publishes the
/// reference data and answers requests. Health is ready when all of that is up.
[[nodiscard]] std::expected<std::unique_ptr<RunningService>, std::string> start_data_service(
    const ServiceContext& context);

}  // namespace dse::data

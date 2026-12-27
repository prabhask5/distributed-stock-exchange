#pragma once

#include <expected>
#include <memory>

#include "dse/common/service.hpp"

namespace dse::gateway {

/// The gateway's own part of its process (§ Gateway): its end of the
/// exchange on DDS, the sessions, and the FIX clients on `DSE_FIX_ADDR`,
/// all on one thread. Health is ready when it has heard of a market.
[[nodiscard]] std::expected<std::unique_ptr<RunningService>, ServiceFailure> start_gateway(
    const ServiceContext& context);

}  // namespace dse::gateway

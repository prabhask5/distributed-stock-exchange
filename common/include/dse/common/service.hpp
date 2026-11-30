#pragma once

#include "dse/common/config.hpp"

namespace dse {

/// The entry point shared by the three binaries.
///
///   dse-<component>               run until SIGTERM or SIGINT
///   dse-<component> healthcheck   ask the running instance's /health; exit 0 when it is ready
///   dse-<component> config-doc    print docs/configuration.md
///   dse-<component> version       print the version
///
/// Returns the process exit status: 0, 1 for a run-time failure, 2 for
/// invalid arguments or configuration.
[[nodiscard]] int run_service(Component component, int argc, const char* const* argv);

}  // namespace dse

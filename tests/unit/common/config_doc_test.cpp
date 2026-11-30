#include <gtest/gtest.h>

#include <fstream>
#include <iterator>
#include <string>

#include "dse/common/config.hpp"

namespace dse {
namespace {

// docs/configuration.md is generated from the option table (scripts/gen.sh).
TEST(ConfigurationDocument, CommittedFileMatchesTheCode) {
  std::ifstream stream(DSE_SOURCE_DIR "/docs/configuration.md", std::ios::binary);
  ASSERT_TRUE(stream.good()) << "docs/configuration.md is missing; run scripts/gen.sh";
  const std::string committed((std::istreambuf_iterator<char>(stream)),
                              std::istreambuf_iterator<char>());
  EXPECT_EQ(committed, configuration_document()) << "run scripts/gen.sh";
}

TEST(ConfigurationDocument, ListsEverySharedVariableForEveryComponent) {
  const std::string document = configuration_document();
  for (const char* heading :
       {"## dse-matching-engine", "## dse-data-service", "## dse-fix-gateway"}) {
    EXPECT_NE(document.find(heading), std::string::npos) << heading;
  }
  for (const char* variable :
       {"DSE_CONFIG", "DSE_DOMAIN_ID", "DSE_DISCOVERY", "DSE_DISCOVERY_SERVER", "DSE_NODE_NAME",
        "DSE_HEALTH_ADDR", "DSE_LOG_LEVEL", "DSE_DATA_DIR"}) {
    EXPECT_NE(document.find(std::string("| `") + variable + "` |"), std::string::npos) << variable;
  }
}

}  // namespace
}  // namespace dse

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "StandaloneConfig.h"

namespace dcp {
namespace {

TEST(StandaloneConfigTest, BuildsTypedOptionsAndRejectsInvalidPort)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_test.yaml";
    {
        std::ofstream output(path);
        output << "standalone:\n  port: 8080\n  max_completed_jobs: 20\n";
    }
    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    EXPECT_EQ(8080, config.appOptions.port);
    EXPECT_EQ(20, config.appOptions.maxCompletedJobs);

    {
        std::ofstream output(path);
        output << "standalone:\n  port: 70000\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

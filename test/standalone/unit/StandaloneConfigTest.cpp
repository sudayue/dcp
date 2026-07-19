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
        output << "standalone:\n  port: 8080\n";
    }
    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    EXPECT_EQ(8080, config.appOptions.port);
    {
        std::ofstream output(path);
        output << "standalone:\n  port: 70000\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

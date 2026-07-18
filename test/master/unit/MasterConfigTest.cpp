#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "MasterConfig.h"

namespace dcp {
namespace {

TEST(MasterConfigTest, BuildsTypedOptionsAndRejectsInvalidPort)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n  port: 9000\n  worker_control_port: 9001\n  max_completed_jobs: 50\n";
    }
    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    EXPECT_EQ(9000, config.appOptions.port);
    EXPECT_EQ(9001, config.appOptions.workerControlPort);
    EXPECT_EQ(50, config.appOptions.masterConfig.jobManager.maxCompletedJobs);

    {
        std::ofstream output(path);
        output << "master:\n  port: 0\n";
    }
    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

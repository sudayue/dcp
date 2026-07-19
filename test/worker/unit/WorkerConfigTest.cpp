#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "WorkerConfig.h"

namespace dcp {
namespace {

TEST(WorkerConfigTest, BuildsTypedOptionsAndRejectsInvalidConcurrency)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_config_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  endpoint: 10.0.0.2:8720\n  max_concurrency: 8\n"
                  "  allowed_plugin_endpoint_hosts: [plugin-a]\n";
    }
    const WorkerProcessConfig config = LoadWorkerProcessConfig(path);
    EXPECT_EQ("10.0.0.2:8720", config.appOptions.workerEndpoint);
    EXPECT_EQ(8, config.appOptions.maxConcurrency);
    EXPECT_EQ((std::vector<std::string>{"plugin-a"}), config.appOptions.allowedPluginEndpointHosts);

    {
        std::ofstream output(path);
        output << "worker:\n  max_concurrency: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, UsesAppDefaultsWhenFieldsAreMissing)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_config_defaults_test.yaml";
    {
        std::ofstream output(path);
        output << "{}\n";
    }

    const WorkerProcessConfig config = LoadWorkerProcessConfig(path);
    const WorkerApp::Options directOptions;

    EXPECT_EQ(directOptions.masterControlAddress, config.appOptions.masterControlAddress);
    EXPECT_EQ(directOptions.workerEndpoint, config.appOptions.workerEndpoint);
    EXPECT_EQ(directOptions.maxConcurrency, config.appOptions.maxConcurrency);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, RejectsYamlTypeError)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_config_type_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  max_concurrency: invalid\n";
    }

    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

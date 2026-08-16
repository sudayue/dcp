#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "App/WorkerConfig.h"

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

TEST(WorkerConfigTest, LoadsControlPlaneAndPluginTimeouts)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_runtime_policy_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n"
                  "  control_plane:\n"
                  "    rpc_timeout_ms: 654\n"
                  "  master_session:\n"
                  "    heartbeat_interval_ms: 1234\n"
                  "  plugin_rpc:\n"
                  "    connect_timeout_ms: 222\n"
                  "    timeout_ms: 333\n"
                  "    probe_timeout_ms: 444\n";
    }

    const WorkerProcessConfig config = LoadWorkerProcessConfig(path);
    EXPECT_EQ(654, config.appOptions.masterSession.rpcTimeoutMs);
    EXPECT_EQ(std::chrono::milliseconds(1234), config.appOptions.masterSession.heartbeatInterval);
    EXPECT_EQ(222, config.appOptions.pluginChannel.connectTimeoutMs);
    EXPECT_EQ(333, config.appOptions.pluginChannel.rpcTimeoutMs);
    EXPECT_EQ(std::chrono::milliseconds(444), config.appOptions.pluginChannel.probeTimeout);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, RejectsInvalidTimeouts)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_invalid_policy_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  control_plane:\n    rpc_timeout_ms: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  plugin_rpc:\n    probe_timeout_ms: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, DefaultsFollowHeartbeatContract)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_heartbeat_contract_test.yaml";
    {
        std::ofstream output(path);
        output << "{}\n";
    }

    const auto config = LoadWorkerProcessConfig(path);
    EXPECT_EQ(std::chrono::milliseconds(5000), config.appOptions.masterSession.heartbeatInterval);
    EXPECT_EQ(15000, config.appOptions.pluginHeartbeatTimeoutMs);
    EXPECT_EQ(kDefaultWorkerMaxConcurrency, config.appOptions.maxConcurrency);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, RejectsDynamicMasterAndWorkerEndpoints)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_dynamic_endpoint_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  endpoint: 127.0.0.1:0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  master_control_address: 127.0.0.1:0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  endpoint: 0.0.0.0:8720\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  master_control_address: 0.0.0.0:8711\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

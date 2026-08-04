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
                  "    snapshot_interval_ms: 1234\n"
                  "    event_flush_deadline_ms: 2222\n"
                  "    event_queue_capacity: 77\n"
                  "    event_retry_interval_ms: 88\n"
                  "  plugin_rpc:\n"
                  "    connect_timeout_ms: 222\n"
                  "    timeout_ms: 333\n"
                  "    max_retry: 1\n"
                  "  handshake:\n"
                  "    timeout_ms: 444\n"
                  "  task_monitor:\n"
                  "    poll_interval_ms: 75\n"
                  "    max_concurrency: 3\n"
                  "    max_queries_per_cycle: 17\n"
                  "  health_probe:\n"
                  "    rpc_timeout_ms: 555\n"
                  "    max_concurrency: 6\n";
    }

    const WorkerProcessConfig config = LoadWorkerProcessConfig(path);
    EXPECT_EQ(654, config.appOptions.masterSession.rpcTimeoutMs);
    EXPECT_EQ(std::chrono::milliseconds(1234), config.appOptions.masterSession.snapshotInterval);
    EXPECT_EQ(std::chrono::milliseconds(2222), config.appOptions.masterSession.eventFlushDeadline);
    EXPECT_EQ(77U, config.appOptions.masterSession.eventQueueCapacity);
    EXPECT_EQ(std::chrono::milliseconds(88), config.appOptions.masterSession.eventRetryInterval);
    EXPECT_EQ(333, config.appOptions.pluginChannel.rpcTimeoutMs);
    EXPECT_EQ(1, config.appOptions.pluginChannel.maxRetry);
    EXPECT_EQ(std::chrono::milliseconds(444), config.appOptions.pluginHandshake.timeout);
    EXPECT_EQ(3U, config.appOptions.taskService.maxConcurrentPolls);
    EXPECT_EQ(17U, config.appOptions.taskService.maxPollsPerCycle);
    EXPECT_EQ(555, config.appOptions.healthProbeRpcTimeoutMs);
    EXPECT_EQ(6U, config.appOptions.maxConcurrentHealthProbes);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, RejectsInvalidRetryAndQueueLimits)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_invalid_policy_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  control_plane:\n    rpc_timeout_ms: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  master_session:\n    event_queue_capacity: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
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

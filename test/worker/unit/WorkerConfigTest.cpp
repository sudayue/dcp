#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <vector>

#include <gtest/gtest.h>

#include "WorkerApp.h"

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
                  "    connect_timeout_ms: 321\n"
                  "    rpc_timeout_ms: 654\n"
                  "    max_retry: 2\n"
                  "    health_check_timeout_ms: 111\n"
                  "  plugin_rpc:\n"
                  "    connect_timeout_ms: 222\n"
                  "    timeout_ms: 333\n"
                  "    max_retry: 1\n"
                  "  handshake:\n"
                  "    max_attempts: 4\n"
                  "    attempt_timeout_ms: 444\n"
                  "    total_budget_ms: 1555\n"
                  "    retry_delay_ms: 25\n"
                  "  task_monitor:\n"
                  "    poll_interval_ms: 75\n"
                  "    max_concurrency: 3\n"
                  "    max_queries_per_cycle: 17\n"
                  "  health_probe:\n"
                  "    rpc_timeout_ms: 555\n"
                  "    max_concurrency: 6\n";
    }

    const WorkerProcessConfig config = LoadWorkerProcessConfig(path);
    EXPECT_EQ(321, config.appOptions.schedulerClient.connectTimeoutMs);
    EXPECT_EQ(654, config.appOptions.schedulerClient.rpcTimeoutMs);
    EXPECT_EQ(2, config.appOptions.schedulerClient.maxRetry);
    EXPECT_EQ(333, config.appOptions.pluginChannel.rpcTimeoutMs);
    EXPECT_EQ(1, config.appOptions.pluginChannel.maxRetry);
    EXPECT_EQ(std::chrono::milliseconds(444), config.appOptions.pluginHandshake.attemptTimeout);
    EXPECT_EQ(3U, config.appOptions.taskCoordinator.maxConcurrentPolls);
    EXPECT_EQ(17U, config.appOptions.taskCoordinator.maxPollsPerCycle);
    EXPECT_EQ(555, config.appOptions.healthProbeRpcTimeoutMs);
    EXPECT_EQ(6U, config.appOptions.maxConcurrentHealthProbes);
    std::filesystem::remove(path);
}

TEST(WorkerConfigTest, RejectsInvalidRetryAndQueueLimits)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_worker_invalid_policy_test.yaml";
    {
        std::ofstream output(path);
        output << "worker:\n  control_plane:\n    max_retry: -1\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "worker:\n  job_event_dispatcher:\n    max_pending_jobs: 0\n";
    }
    EXPECT_THROW(LoadWorkerProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

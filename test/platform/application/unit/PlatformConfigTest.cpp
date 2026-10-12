#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "application/PlatformApp.h"
#include "infra/identity/Uuid.h"

namespace dcp {
namespace {
class PlatformConfigTest : public ::testing::Test
{
protected:
    PlatformOptions Load(const std::string& yaml)
    {
        std::ofstream(m_path) << yaml;
        return LoadPlatformOptions(m_path);
    }
    void TearDown() override { std::filesystem::remove(m_path); }
    std::filesystem::path m_path =
        std::filesystem::temp_directory_path() / ("dcp-platform-config-" + GenerateUuidV4() + ".yaml");
};

TEST_F(PlatformConfigTest, LoadsPayloadCacheAndRejectsLegacyDataKeys)
{
    const auto options = Load("platform:\n  payload_directory: /tmp/payload\n  max_payload_cache_bytes: 33554432\n");
    EXPECT_EQ(options.payloadDirectory, "/tmp/payload");
    EXPECT_EQ(options.maxPayloadCacheBytes, 33554432U);
    EXPECT_THROW(Load("platform:\n  temporary_data_directory: /tmp/old\n"), std::invalid_argument);
    EXPECT_THROW(Load("platform:\n  max_temporary_data_bytes: 33554432\n"), std::invalid_argument);
}

TEST_F(PlatformConfigTest, LoadsControlRetentionStoreQueueAndHttpBudgets)
{
    const auto options = Load(
        "platform:\n  role: control\n  rpc_endpoint: 127.0.0.1:9001\n  http_port: 9000\n"
        "  jobs:\n    result_retention_ms: 14000\n    failure_retention_ms: 12000\n"
        "    tombstone_retention_ms: 15000\n    max_admitted_jobs: 15\n    cleanup_batch_size: 17\n"
        "  results:\n    directory: /tmp/results\n    max_result_bytes: 16\n"
        "    max_total_bytes: 32\n    max_downloads: 2\n"
        "  dispatch:\n    max_inflight: 3\n    queue_capacity: 18\n"
        "  http:\n    worker_threads: 6\n    max_queued_requests: 7\n"
        "  node_rpc:\n    connect_timeout_ms: 222\n    timeout_ms: 240000\n    probe_timeout_ms: 333\n"
    );
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.httpPort, 9000);
    EXPECT_EQ(options.jobs.resultRetention, std::chrono::milliseconds(14000));
    EXPECT_EQ(options.jobs.failureRetention, std::chrono::milliseconds(12000));
    EXPECT_EQ(options.jobs.tombstoneRetention, std::chrono::milliseconds(15000));
    EXPECT_EQ(options.jobs.maxAdmittedJobs, 15U);
    EXPECT_EQ(options.results.directory, "/tmp/results");
    EXPECT_EQ(options.results.maxFileBytes, 16U);
    EXPECT_EQ(options.results.maxTotalBytes, 32U);
    EXPECT_EQ(options.results.maxReaders, 2U);
    EXPECT_EQ(options.dispatch.executor.maxInflight, 3U);
    EXPECT_EQ(options.dispatch.executor.queueCapacity, 18U);
    EXPECT_EQ(options.http.workerThreads, 6U);
    EXPECT_EQ(options.http.maxQueuedRequests, 7U);
    EXPECT_EQ(options.nodeRpc.connectTimeoutMs, 222);
    EXPECT_EQ(options.nodeRpc.rpcTimeoutMs, 240000);
    EXPECT_EQ(options.nodeRpc.probeTimeout, std::chrono::milliseconds(333));
}

TEST_F(PlatformConfigTest, LoadsExecutionLeaseRegistrationAndPluginPolicies)
{
    const auto options = Load(
        "platform:\n  role: execution\n  rpc_endpoint: 10.0.0.2:8720\n"
        "  control_endpoint: 10.0.0.1:8720\n  max_live_sessions: 8\n"
        "  allowed_plugin_endpoint_hosts: [plugin-a]\n  plugin_heartbeat_timeout_ms: 4321\n"
        "  registration:\n    rpc_timeout_ms: 654\n    heartbeat_interval_ms: 1234\n"
        "  plugin_rpc:\n    probe_timeout_ms: 444\n"
    );
    EXPECT_EQ(options.rpcEndpoint, "10.0.0.2:8720");
    EXPECT_EQ(options.maxLiveSessions, 8U);
    EXPECT_EQ(options.allowedPluginEndpointHosts, (std::vector<std::string>{"plugin-a"}));
    EXPECT_EQ(options.nodeControlRpc.rpcTimeoutMs, 654);
    EXPECT_EQ(options.registration.heartbeatInterval, std::chrono::milliseconds(1234));
    EXPECT_EQ(options.pluginHeartbeatTimeout, std::chrono::milliseconds(4321));
    EXPECT_EQ(options.pluginProbeTimeout, std::chrono::milliseconds(444));
}

TEST_F(PlatformConfigTest, UsesUnifiedProductionDefaultsAndProjectionIdentity)
{
    const auto options = Load("platform: {}\n");
    const PlatformOptions defaults;
    EXPECT_EQ(options.role, PlatformRole::kCombined);
    EXPECT_EQ(options.rpcEndpoint, defaults.rpcEndpoint);
    EXPECT_EQ(options.maxLiveSessions, defaults.maxLiveSessions);
    EXPECT_EQ(options.jobs.resultRetention, std::chrono::hours(1));
    EXPECT_EQ(options.results.maxFileBytes, 256U * 1024 * 1024);
    EXPECT_EQ(options.dispatch.executor.maxInflight, 1U);
    EXPECT_EQ(options.pluginHeartbeatTimeout, defaults.pluginHeartbeatTimeout);
    EXPECT_EQ(options.pluginProbeTimeout, std::chrono::milliseconds(3000));
    EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v8.db");
    EXPECT_EQ(options.invocationTimeout, std::chrono::milliseconds(120000));
    const auto custom = Load("platform:\n  projection_path: /tmp/selected.db\n");
    EXPECT_EQ(custom.projection.dbPath, "/tmp/selected.db");
    EXPECT_EQ(custom.projection.mode, "platform");
}

TEST_F(PlatformConfigTest, LoadsInvocationDeadlineAndInternalPluginIdDependencies)
{
    const auto options = Load(
        "platform:\n  invocation:\n    timeout_ms: 2500\n  task_dependencies:\n"
        "    - plugin_id: test.workflow\n      dependencies: [test.compute]\n"
    );
    EXPECT_EQ(options.invocationTimeout, std::chrono::milliseconds(2500));
    ASSERT_EQ(options.taskDependencies.size(), 1U);
    EXPECT_EQ(options.taskDependencies[0].root.Value(), "test.workflow");
    ASSERT_EQ(options.taskDependencies[0].dependencies.size(), 1U);
    EXPECT_EQ(options.taskDependencies[0].dependencies[0].Value(), "test.compute");
    EXPECT_THROW(Load("platform:\n  invocation:\n    timeout_ms: 0\n"), std::invalid_argument);
    EXPECT_THROW(
        Load("platform:\n  task_dependencies:\n    - plugin_id: test.workflow\n"
             "      dependencies: [test.workflow]\n"),
        std::invalid_argument
    );
    EXPECT_THROW(
        Load("platform:\n  task_dependencies:\n    - plugin_id: test.workflow\n"
             "      dependencies: [{plugin_id: test.compute, version: '1.0'}]\n"),
        std::invalid_argument
    );
}

TEST_F(PlatformConfigTest, RejectsAllLegacyRoleBlocksIncludingNull)
{
    EXPECT_THROW(Load("{}\n"), std::invalid_argument);
    for (const auto* role : {"master", "worker", "standalone"}) {
        EXPECT_THROW(Load("platform: {}\n" + std::string(role) + ": null\n"), std::invalid_argument);
    }
}

TEST_F(PlatformConfigTest, RejectsUnboundedOrInconsistentControlResources)
{
    for (const auto* fields :
         {"  http_port: 0\n", "  rpc_endpoint: 127.0.0.1:8710\n", "  jobs:\n    result_retention_ms: 0\n",
          "  jobs:\n    result_retention_ms: 31536000001\n", "  results:\n    directory: ''\n",
          "  results:\n    max_result_bytes: 64\n    max_total_bytes: 32\n", "  dispatch:\n    max_inflight: 0\n",
          "  dispatch:\n    queue_max_payload_bytes: 1024\n", "  http:\n    payload_max_bytes: 1024\n",
          "  http:\n    max_queued_requests: 0\n", "  node_rpc:\n    connect_timeout_ms: 0\n",
          "  node_rpc:\n    timeout_ms: 0\n", "  node_rpc:\n    probe_timeout_ms: 2147483648\n"}) {
        EXPECT_THROW(Load("platform:\n" + std::string(fields)), std::invalid_argument) << fields;
    }
}

TEST_F(PlatformConfigTest, DirectOptionsRejectEachInvalidNumericPolicy)
{
    const std::vector<std::function<void(PlatformOptions&)>> invalid{
        [](auto& value) { value.maxLiveSessions = 0; },
        [](auto& value) { value.maxInputBytes = 0; },
        [](auto& value) { value.maxInputBytes = 256U * 1024 * 1024 + 1; },
        [](auto& value) { value.pluginHeartbeatTimeout = std::chrono::milliseconds(0); },
        [](auto& value) { value.registration.heartbeatInterval = std::chrono::milliseconds(-1); },
        [](auto& value) { value.nodeControlRpc.rpcTimeoutMs = 0; },
        [](auto& value) { value.pluginProbeTimeout = std::chrono::milliseconds(0); },
        [](auto& value) { value.pluginProbeTimeout = std::chrono::milliseconds(-1); },
        [](auto& value) {
            value.pluginProbeTimeout =
                std::chrono::milliseconds(std::numeric_limits<int>::max()) + std::chrono::milliseconds(1);
        }
    };
    for (const auto& corrupt : invalid) {
        PlatformOptions options;
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = "127.0.0.1:8721";
        corrupt(options);
        EXPECT_THROW(PlatformApp app(options), std::invalid_argument);
    }
}

TEST_F(PlatformConfigTest, ValidatesOnlyCapabilitiesEnabledByRole)
{
    PlatformOptions execution;
    execution.role = PlatformRole::kExecution;
    execution.controlEndpoint = "127.0.0.1:8721";
    execution.httpPort = 0;
    EXPECT_NO_THROW(ValidatePlatformOptions(execution));
    execution.role = PlatformRole::kCombined;
    EXPECT_THROW(ValidatePlatformOptions(execution), std::invalid_argument);

    PlatformOptions control;
    control.role = PlatformRole::kControl;
    control.pluginProbeTimeout = std::chrono::milliseconds(0);
    EXPECT_NO_THROW(ValidatePlatformOptions(control));
    control.role = PlatformRole::kCombined;
    EXPECT_THROW(ValidatePlatformOptions(control), std::invalid_argument);
}

TEST_F(PlatformConfigTest, RejectsRemovedActivePluginRpcSettings)
{
    for (const auto* field : {"connect_timeout_ms", "timeout_ms"}) {
        for (const auto* value : {"1", "null"}) {
            EXPECT_THROW(
                Load("platform:\n  plugin_rpc:\n    " + std::string(field) + ": " + value + "\n"), std::invalid_argument
            );
        }
    }
}

TEST_F(PlatformConfigTest, RejectsDynamicWildcardSelfAndMissingControlEndpoints)
{
    for (const auto* endpoint : {"127.0.0.1:0", "0.0.0.0:8720"}) {
        EXPECT_THROW(Load("platform:\n  rpc_endpoint: " + std::string(endpoint) + "\n"), std::runtime_error);
        EXPECT_THROW(
            Load("platform:\n  role: execution\n  control_endpoint: " + std::string(endpoint) + "\n"),
            std::runtime_error
        );
    }
    EXPECT_THROW(Load("platform:\n  role: execution\n"), std::runtime_error);
    EXPECT_THROW(Load("platform:\n  role: execution\n  control_endpoint: 127.0.0.1:8720\n"), std::invalid_argument);
}

TEST_F(PlatformConfigTest, RejectsYamlTypeAndReportsProbeOverflowField)
{
    EXPECT_THROW(Load("platform:\n  max_live_sessions: invalid\n"), std::runtime_error);
    EXPECT_THROW(Load("platform:\n  role: unknown\n"), std::invalid_argument);
    try {
        Load("platform:\n  plugin_rpc:\n    probe_timeout_ms: 2147483648\n");
        FAIL() << "Probe 超时溢出未拒绝";
    } catch (const std::invalid_argument& error) {
        EXPECT_NE(std::string(error.what()).find("platform.plugin_rpc.probe_timeout_ms"), std::string::npos);
    }
}
}  // namespace
}  // namespace dcp

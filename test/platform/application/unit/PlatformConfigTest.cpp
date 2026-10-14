#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>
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
    const auto options = Load(
        "platform:\n  max_input_size: 16777216\n  payload_directory: /tmp/payload\n"
        "  max_payload_cache_size: 33554432\n"
    );
    EXPECT_EQ(options.payloadDirectory, "/tmp/payload");
    EXPECT_EQ(options.maxPayloadCacheSize, 33554432U);
    EXPECT_THROW(Load("platform:\n  temporary_data_directory: /tmp/old\n"), std::invalid_argument);
    EXPECT_THROW(Load("platform:\n  max_temporary_data_size: 33554432\n"), std::invalid_argument);
}

TEST_F(PlatformConfigTest, LoadsControlRetentionStoreQueueAndHttpBudgets)
{
    const auto options = Load(
        "platform:\n  role: control\n  rpc_endpoint: 127.0.0.1:9001\n  http_port: 9000\n"
        "  jobs:\n    result_retention: 14000\n    failure_retention: 12000\n"
        "    tombstone_retention: 15000\n    max_admitted_jobs: 15\n    cleanup_batch_size: 17\n"
        "  results:\n    directory: /tmp/results\n    max_result_size: 16\n"
        "    max_total_size: 32\n    max_downloads: 2\n"
        "  dispatch:\n    max_inflight: 3\n    queue_capacity: 18\n"
        "  http:\n    max_concurrency: 6\n    idle_timeout: 45000\n    receive_timeout: 17001\n"
        "    download_timeout: 33000\n"
        "  node_rpc:\n    connect_timeout: 222\n    timeout: 240000\n    probe_timeout: 333\n"
    );
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.httpPort, 9000);
    EXPECT_EQ(options.jobs.resultRetention, std::chrono::milliseconds(14000));
    EXPECT_EQ(options.jobs.failureRetention, std::chrono::milliseconds(12000));
    EXPECT_EQ(options.jobs.tombstoneRetention, std::chrono::milliseconds(15000));
    EXPECT_EQ(options.jobs.maxAdmittedJobs, 15U);
    EXPECT_EQ(options.results.directory, "/tmp/results");
    EXPECT_EQ(options.results.maxFileSize, 16U);
    EXPECT_EQ(options.results.maxTotalSize, 32U);
    EXPECT_EQ(options.results.maxReaders, 2U);
    EXPECT_EQ(options.dispatch.executor.maxInflight, 3U);
    EXPECT_EQ(options.dispatch.executor.queueCapacity, 18U);
    EXPECT_EQ(options.http.maxConcurrency, 6U);
    EXPECT_EQ(options.http.idleTimeout, std::chrono::milliseconds(45000));
    EXPECT_EQ(options.http.receiveTimeout, std::chrono::milliseconds(17001));
    EXPECT_EQ(options.http.downloadTimeout, std::chrono::milliseconds(33000));
    EXPECT_EQ(options.nodeRpc.connectTimeout, 222);
    EXPECT_EQ(options.nodeRpc.rpcTimeout, 240000);
    EXPECT_EQ(options.nodeRpc.probeTimeout, std::chrono::milliseconds(333));
}

TEST_F(PlatformConfigTest, RejectsRetiredCustomTimeoutAndCapacityInsteadOfUsingDefaults)
{
    for (const auto& item : {
             std::pair{"platform:\n  node_rpc:\n    timeout_ms: 654321\n", "platform.node_rpc.timeout"},
             std::pair{"platform:\n  max_input_bytes: 33554432\n", "platform.max_input_size"},
             std::pair{"platform:\n  node_rpc:\n    timeout_ms: null\n", "platform.node_rpc.timeout"},
         }) {
        try {
            static_cast<void>(Load(item.first));
            FAIL() << "旧自定义期限或容量被忽略并回退默认值";
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            EXPECT_NE(message.find("配置字段已改名"), std::string::npos);
            EXPECT_NE(message.find(item.second), std::string::npos);
        }
    }
    const auto options = Load("platform:\n  node_rpc:\n    timeout: 654321\n  max_input_size: 8388608\n");
    EXPECT_EQ(options.nodeRpc.rpcTimeout, 654321);
    EXPECT_EQ(options.maxInputSize, 8388608U);
}

TEST_F(PlatformConfigTest, LoadsExecutionLeaseRegistrationAndPluginPolicies)
{
    const auto options = Load(
        "platform:\n  role: execution\n  rpc_endpoint: 10.0.0.2:8720\n"
        "  control_endpoint: 10.0.0.1:8720\n  max_live_sessions: 8\n"
        "  allowed_plugin_endpoint_hosts: [plugin-a]\n  plugin_heartbeat_timeout: 4321\n"
        "  registration:\n    rpc_timeout: 654\n    heartbeat_interval: 1234\n"
    );
    EXPECT_EQ(options.rpcEndpoint, "10.0.0.2:8720");
    EXPECT_EQ(options.maxLiveSessions, 8U);
    EXPECT_EQ(options.allowedPluginEndpointHosts, (std::vector<std::string>{"plugin-a"}));
    EXPECT_EQ(options.nodeControlRpc.rpcTimeout, 654);
    EXPECT_EQ(options.registration.heartbeatInterval, std::chrono::milliseconds(1234));
    EXPECT_EQ(options.pluginHeartbeatTimeout, std::chrono::milliseconds(4321));
}

TEST_F(PlatformConfigTest, UsesUnifiedProductionDefaultsAndProjectionIdentity)
{
    const auto options = Load("platform: {}\n");
    const PlatformOptions defaults;
    EXPECT_EQ(options.role, PlatformRole::kCombined);
    EXPECT_EQ(options.rpcEndpoint, defaults.rpcEndpoint);
    EXPECT_EQ(options.maxLiveSessions, defaults.maxLiveSessions);
    EXPECT_EQ(options.jobs.resultRetention, std::chrono::hours(1));
    EXPECT_EQ(options.results.maxFileSize, 256U * 1024 * 1024);
    EXPECT_EQ(options.dispatch.executor.maxInflight, 1U);
    EXPECT_EQ(options.pluginHeartbeatTimeout, defaults.pluginHeartbeatTimeout);
    EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v8.db");
    EXPECT_EQ(options.invocationTimeout, std::chrono::milliseconds(120000));
    EXPECT_EQ(options.http.maxConcurrency, 32U);
    EXPECT_EQ(options.http.payloadMaxLength, 64U * 1024 * 1024);
    EXPECT_EQ(options.http.maxBufferedPayloadSize, 256U * 1024 * 1024);
    EXPECT_EQ(options.http.idleTimeout, std::chrono::seconds(60));
    EXPECT_EQ(options.http.receiveTimeout, std::chrono::seconds(60));
    EXPECT_EQ(options.http.downloadTimeout, std::chrono::seconds(120));
    const auto custom = Load("platform:\n  projection_path: /tmp/selected.db\n");
    EXPECT_EQ(custom.projection.dbPath, "/tmp/selected.db");
    EXPECT_EQ(custom.projection.mode, "platform");
}

TEST_F(PlatformConfigTest, LoadsInvocationDeadlineAndInternalPluginIdDependencies)
{
    const auto options = Load(
        "platform:\n  invocation:\n    timeout: 2500\n  task_dependencies:\n"
        "    - plugin_id: test.workflow\n      dependencies: [test.compute]\n"
    );
    EXPECT_EQ(options.invocationTimeout, std::chrono::milliseconds(2500));
    ASSERT_EQ(options.taskDependencies.size(), 1U);
    EXPECT_EQ(options.taskDependencies[0].root, "test.workflow");
    ASSERT_EQ(options.taskDependencies[0].dependencies.size(), 1U);
    EXPECT_EQ(options.taskDependencies[0].dependencies[0], "test.compute");
    EXPECT_THROW(Load("platform:\n  invocation:\n    timeout: 0\n"), std::invalid_argument);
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
         {"  http_port: 0\n", "  rpc_endpoint: 127.0.0.1:8710\n", "  jobs:\n    result_retention: 0\n",
          "  jobs:\n    result_retention: 31536000001\n", "  results:\n    directory: ''\n",
          "  results:\n    max_result_size: 64\n    max_total_size: 32\n", "  dispatch:\n    max_inflight: 0\n",
          "  dispatch:\n    queue_max_payload_size: 1024\n", "  http:\n    payload_max_size: 1024\n",
          "  http:\n    max_concurrency: 0\n", "  node_rpc:\n    connect_timeout: 0\n", "  node_rpc:\n    timeout: 0\n",
          "  node_rpc:\n    probe_timeout: 2147483648\n"}) {
        EXPECT_THROW(Load("platform:\n" + std::string(fields)), std::invalid_argument) << fields;
    }
}

TEST_F(PlatformConfigTest, DirectOptionsRejectEachInvalidNumericPolicy)
{
    const std::vector<std::function<void(PlatformOptions&)>> invalid{
        [](auto& value) { value.maxLiveSessions = 0; },
        [](auto& value) { value.maxInputSize = 0; },
        [](auto& value) { value.maxInputSize = 256U * 1024 * 1024 + 1; },
        [](auto& value) { value.pluginHeartbeatTimeout = std::chrono::milliseconds(0); },
        [](auto& value) { value.registration.heartbeatInterval = std::chrono::milliseconds(-1); },
        [](auto& value) { value.nodeControlRpc.rpcTimeout = 0; },
        [](auto& value) { value.pluginHeartbeatTimeout = std::chrono::milliseconds(-1); }
    };
    for (const auto& corrupt : invalid) {
        PlatformOptions options;
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = "127.0.0.1:8721";
        corrupt(options);
        EXPECT_THROW(PlatformApp app(options), std::invalid_argument);
    }
}

TEST_F(PlatformConfigTest, RejectsRemovedHttpThreadAndQueueSettingsIncludingNull)
{
    for (const auto* field : {"worker_threads", "max_queued_requests"}) {
        for (const auto* value : {"6", "null"}) {
            try {
                static_cast<void>(Load("platform:\n  http:\n    " + std::string(field) + ": " + value + "\n"));
                FAIL() << "旧 HTTP 线程或队列配置被忽略";
            } catch (const std::invalid_argument& error) {
                const std::string message = error.what();
                EXPECT_NE(message.find("cpp-httplib 配置已移除"), std::string::npos);
                EXPECT_NE(message.find("platform.http." + std::string(field)), std::string::npos);
                EXPECT_NE(message.find("platform.http.max_concurrency"), std::string::npos);
                EXPECT_NE(message.find("不能直接换算"), std::string::npos);
            }
        }
    }
}

TEST_F(PlatformConfigTest, LoadsHttpReceiveDeadlineAndRejectsInvalidExplicitValuesForEveryRole)
{
    for (const auto* role : {"combined", "control", "execution"}) {
        const auto prefix = "platform:\n  role: " + std::string(role) +
                            "\n  control_endpoint: 127.0.0.1:8721\n  http:\n    receive_timeout: ";
        EXPECT_EQ(Load(prefix + "17001\n").http.receiveTimeout, std::chrono::milliseconds(17001));
        EXPECT_EQ(Load(prefix + "2147483647\n").http.receiveTimeout.count(), std::numeric_limits<int>::max());
        for (const auto* value : {"0", "-1", "2147483648", "null"}) {
            try {
                static_cast<void>(Load(prefix + value + "\n"));
                FAIL() << "HTTP 接收绝对期限的非法值被忽略";
            } catch (const std::invalid_argument& error) {
                const std::string message = error.what();
                EXPECT_NE(message.find("platform.http.receive_timeout"), std::string::npos);
                EXPECT_NE(message.find("正 int 毫秒数"), std::string::npos);
            }
        }
        for (const auto* value : {"invalid", "1.5"}) {
            EXPECT_THROW(Load(prefix + value + "\n"), std::runtime_error);
        }
    }
}

TEST_F(PlatformConfigTest, DirectControlOptionsRejectInvalidHttpReceiveDeadline)
{
    for (const auto role : {PlatformRole::kCombined, PlatformRole::kControl}) {
        for (const auto value : {0LL, -1LL, 2147483648LL}) {
            PlatformOptions options;
            options.role = role;
            options.http.receiveTimeout = std::chrono::milliseconds(value);
            EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        }
    }
}

TEST_F(PlatformConfigTest, RejectsHttpOverflowAndNonIntegralIdleSeconds)
{
    for (const auto* field : {"max_concurrency", "payload_max_size", "max_buffered_payload_size"}) {
        EXPECT_THROW(Load("platform:\n  http:\n    " + std::string(field) + ": 2147483648\n"), std::invalid_argument);
    }
    for (const auto* field : {"idle_timeout", "download_timeout"}) {
        for (const auto* value : {"0", "-1", "2147483648"}) {
            try {
                static_cast<void>(Load("platform:\n  http:\n    " + std::string(field) + ": " + value + "\n"));
                FAIL() << "HTTP 期限非法值未被拒绝";
            } catch (const std::invalid_argument& error) {
                EXPECT_NE(std::string(error.what()).find("platform.http." + std::string(field)), std::string::npos);
            }
        }
    }
    EXPECT_THROW(Load("platform:\n  http:\n    idle_timeout: 1001\n"), std::invalid_argument);
    const auto upper = Load(
        "platform:\n  http:\n    idle_timeout: 2147483000\n"
        "    download_timeout: 2147483647\n"
    );
    EXPECT_EQ(upper.http.idleTimeout, std::chrono::milliseconds(2147483000));
    EXPECT_EQ(upper.http.downloadTimeout.count(), std::numeric_limits<int>::max());
}

TEST_F(PlatformConfigTest, DirectOptionsRejectInvalidHttpPolicyForControlRoles)
{
    const std::vector<std::function<void(HttpServerOptions&)>> invalid{
        [](auto& value) { value.maxConcurrency = 0; },
        [](auto& value) { value.listenAddress.clear(); },
        [](auto& value) { value.payloadMaxLength = 0; },
        [](auto& value) { value.maxBufferedPayloadSize = value.payloadMaxLength - 1; },
        [](auto& value) { value.idleTimeout = std::chrono::milliseconds(1001); },
        [](auto& value) { value.downloadTimeout = std::chrono::milliseconds(0); }
    };
    for (const auto& corrupt : invalid) {
        PlatformOptions options;
        corrupt(options.http);
        EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        options.role = PlatformRole::kControl;
        EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = "127.0.0.1:8721";
        EXPECT_NO_THROW(ValidatePlatformOptions(options));
    }
}

TEST_F(PlatformConfigTest, ValidatesOnlyCapabilitiesEnabledByRole)
{
    PlatformOptions execution;
    execution.role = PlatformRole::kExecution;
    execution.controlEndpoint = "127.0.0.1:8721";
    execution.httpPort = 0;
    execution.http.maxConcurrency = 0;
    execution.http.payloadMaxLength = 0;
    execution.http.maxBufferedPayloadSize = 0;
    execution.http.idleTimeout = std::chrono::milliseconds(-1);
    execution.http.downloadTimeout = std::chrono::milliseconds(-1);
    EXPECT_NO_THROW(ValidatePlatformOptions(execution));
    execution.role = PlatformRole::kCombined;
    EXPECT_THROW(ValidatePlatformOptions(execution), std::invalid_argument);

    PlatformOptions control;
    control.role = PlatformRole::kControl;
    control.pluginHeartbeatTimeout = std::chrono::milliseconds(0);
    EXPECT_NO_THROW(ValidatePlatformOptions(control));
    control.role = PlatformRole::kCombined;
    EXPECT_THROW(ValidatePlatformOptions(control), std::invalid_argument);
}

TEST_F(PlatformConfigTest, RejectsRemovedActivePluginRpcSettings)
{
    for (const auto* block : {"null", "{}"}) {
        EXPECT_THROW(Load("platform:\n  plugin_rpc: " + std::string(block) + "\n"), std::invalid_argument);
    }
    for (const auto* field : {"connect_timeout", "timeout", "probe_timeout"}) {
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
        Load("platform:\n  node_rpc:\n    probe_timeout: 2147483648\n");
        FAIL() << "节点 Probe 超时溢出未拒绝";
    } catch (const std::invalid_argument& error) {
        EXPECT_NE(std::string(error.what()).find("platform.node_rpc"), std::string::npos);
    }
}
}  // namespace
}  // namespace dcp

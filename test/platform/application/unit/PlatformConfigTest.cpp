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
#include <yaml-cpp/yaml.h>

#include "application/PlatformApp.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "infra/log/LogConfig.h"

namespace dcp {
namespace {
class PlatformConfigTest : public ::testing::Test
{
protected:
    PlatformOptions Load(const std::string& yaml)
    {
        auto fixture = YAML::Load(yaml);
        if (fixture["platform"] && fixture["platform"].IsMap()) {
            fixture["platform"]["resources"]["memory_max_bytes"] = 2ULL * 1024 * 1024 * 1024;
            fixture["platform"]["resources"]["managed_memory_bytes"] = 1024ULL * 1024 * 1024;
        }
        std::ofstream(m_path) << fixture;
        return LoadPlatformOptions(m_path);
    }
    void TearDown() override { std::filesystem::remove(m_path); }
    std::filesystem::path m_path =
        std::filesystem::temp_directory_path() / ("dcp-platform-config-" + GenerateUuidV4() + ".yaml");
};

TEST_F(PlatformConfigTest, KeepsFixedPathsAndLoadsDeploymentChoices)
{
    const auto options = Load(
        "platform:\n  role: control\n  rpc_endpoint: 127.0.0.1:9001\n  http_port: 9000\n"
        "  payload_directory: /tmp/payload\n  projection_path: /tmp/runtime.db\n"
        "  log_file: /tmp/platform.log\n  results:\n    directory: /tmp/results\n"
        "  http:\n    listen_address: 127.0.0.1\n"
    );
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:9001");
    EXPECT_EQ(options.httpPort, 9000);
    EXPECT_EQ(options.payloadDirectory, "data/cache");
    EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v14.db");
    EXPECT_EQ(options.logFile, "logs/platform.log");
    EXPECT_EQ(options.results.directory, "result");
    EXPECT_EQ(options.http.listenAddress, "127.0.0.1");
}

TEST_F(PlatformConfigTest, RejectsMissingOrUnfulfillableMemoryProfile)
{
    std::ofstream(m_path) << "platform: {}\n";
    EXPECT_THROW(LoadPlatformOptions(m_path), std::runtime_error);
    auto options = Load("platform: {}\n");
    options.managedMemoryBytes = 0;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.managedMemoryBytes = options.memoryMaxBytes;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.managedMemoryBytes = options.results.maxFileSize;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
}

TEST_F(PlatformConfigTest, DoesNotParseRetiredPathFields)
{
    const auto options = Load(
        "platform:\n  payload_directory: null\n  projection_path: []\n  log_file: {}\n"
        "  results:\n    directory: null\n"
    );
    EXPECT_EQ(options.payloadDirectory, "data/cache");
    EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v14.db");
    EXPECT_EQ(options.logFile, "logs/platform.log");
    EXPECT_EQ(options.results.directory, "result");
}

TEST_F(PlatformConfigTest, StartupAndLoggingReadTheSameSnapshotAfterFileReplacement)
{
    std::ofstream(m_path) << "platform:\n  role: control\n  log_file: first.log\n"
                             "  resources:\n    memory_max_bytes: 2147483648\n    managed_memory_bytes: 1073741824\n"
                             "logging:\n  level: WARN\n";
    const YamlReader snapshot(m_path);
    std::ofstream(m_path) << "platform:\n  role: execution\n  log_file: second.log\nlogging:\n  level: ERROR\n";
    const auto options = LoadPlatformOptions(snapshot);
    const auto logging = log::LoadLogConfig(snapshot);
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.logFile, "logs/platform.log");
    EXPECT_EQ(logging.level, "WARN");
}

TEST_F(PlatformConfigTest, LoadsMinimalConfigForEveryRoleWithFixedPolicies)
{
    for (const auto* role : {"combined", "control", "execution"}) {
        const auto options = Load("platform:\n  role: " + std::string(role) + "\n  control_endpoint: 127.0.0.1:8721\n");
        EXPECT_EQ(options.maxLiveSessions, 64U);
        EXPECT_EQ(options.maxInputSize, 64U * 1024 * 1024);
        EXPECT_EQ(options.maxPayloadCacheSize, 1024U * 1024 * 1024);
        EXPECT_EQ(options.jobs.resultRetention, std::chrono::hours(1));
        EXPECT_EQ(options.results.maxFileSize, 256U * 1024 * 1024);
        EXPECT_EQ(options.dispatch.maxPayloadSize, 4U * 1024 * 1024);
        EXPECT_EQ(options.http.payloadMaxLength, options.dispatch.maxPayloadSize);
        EXPECT_EQ(options.projection.mode, "platform");
        EXPECT_EQ(options.invocationTimeout, std::chrono::milliseconds(120000));
        EXPECT_EQ(options.registration.heartbeatInterval, std::chrono::seconds(5));
        EXPECT_EQ(options.nodes.heartbeatTimeout, std::chrono::seconds(15));
        EXPECT_EQ(options.http.receiveTimeout, std::chrono::seconds(60));
    }
    EXPECT_EQ(Load("platform: {}\n").role, PlatformRole::kCombined);
}

TEST_F(PlatformConfigTest, LoadsEndpointAllowlist)
{
    const auto options = Load("platform:\n  allowed_plugin_endpoint_hosts: [plugin-a]\n");
    EXPECT_EQ(options.allowedPluginEndpointHosts, (std::vector<std::string>{"plugin-a"}));
}

TEST_F(PlatformConfigTest, IgnoresYamlFieldsForCodePolicies)
{
    const auto options = Load(
        "platform:\n  max_live_sessions: 1\n  max_input_size: 1\n  rpc_threads: 1\n"
        "  node_rpc:\n    timeout: 1\n  registration:\n    heartbeat_interval: 1\n"
        "  nodes:\n    heartbeat_timeout: 2\n    sweep_interval: 0\n"
        "  jobs:\n    result_retention: 1\n  dispatch:\n    max_inflight: 1\n"
        "  http:\n    receive_timeout: 1\n  results:\n    max_result_size: 1\n"
    );
    EXPECT_EQ(options.maxLiveSessions, 64U);
    EXPECT_EQ(options.maxInputSize, 64U * 1024 * 1024);
    EXPECT_EQ(options.rpcThreads, 4U);
    EXPECT_EQ(options.nodeRpc.rpcTimeout, 120000);
    EXPECT_EQ(options.registration.heartbeatInterval, std::chrono::seconds(5));
    EXPECT_EQ(options.nodes.heartbeatTimeout, std::chrono::seconds(15));
    EXPECT_EQ(options.nodes.expirySweepInterval, std::chrono::seconds(1));
    EXPECT_EQ(options.jobs.resultRetention, std::chrono::hours(1));
    EXPECT_EQ(options.http.receiveTimeout, std::chrono::seconds(60));
    EXPECT_EQ(options.results.maxFileSize, 256U * 1024 * 1024);
}

TEST_F(PlatformConfigTest, RequiresPlatformBlockAndTypedSupportedValues)
{
    EXPECT_THROW(Load("{}\n"), std::invalid_argument);
    EXPECT_THROW(Load("platform:\n  http_port: wrong\n"), std::runtime_error);
    EXPECT_THROW(Load("platform:\n  role: unknown\n"), std::invalid_argument);
}

TEST_F(PlatformConfigTest, FinalApplicationRejectsInvalidDeploymentAddresses)
{
    for (const auto* endpoint : {"127.0.0.1:0", "0.0.0.0:8720"}) {
        const auto local = Load("platform:\n  rpc_endpoint: " + std::string(endpoint) + "\n");
        EXPECT_EQ(local.rpcEndpoint, endpoint);
        EXPECT_THROW(PlatformApp app(local), std::runtime_error);
        const auto execution =
            Load("platform:\n  role: execution\n  control_endpoint: " + std::string(endpoint) + "\n");
        EXPECT_THROW(PlatformApp app(execution), std::runtime_error);
    }
    EXPECT_THROW(PlatformApp app(Load("platform:\n  role: execution\n")), std::runtime_error);
    EXPECT_THROW(
        PlatformApp app(Load("platform:\n  role: execution\n  control_endpoint: 127.0.0.1:8720\n")),
        std::invalid_argument
    );
    for (const auto* fields : {"http_port: 0", "rpc_endpoint: 127.0.0.1:8710", "http:\n    listen_address: ''"}) {
        EXPECT_THROW(PlatformApp app(Load("platform:\n  " + std::string(fields) + "\n")), std::invalid_argument);
    }
}

TEST_F(PlatformConfigTest, FinalApplicationValidatesAfterDeploymentOverrides)
{
    auto options = Load("platform:\n  rpc_endpoint: 127.0.0.1:0\n  payload_directory: ''\n");
    options.rpcEndpoint = "127.0.0.1:9901";
    options.payloadDirectory = "/tmp/override-payload";
    EXPECT_NO_THROW(PlatformApp app(options));
}

TEST_F(PlatformConfigTest, DirectOptionsRejectLeaseShorterThanHeartbeatAndInvalidSweep)
{
    PlatformOptions options;
    options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    options.managedMemoryBytes = 1024ULL * 1024 * 1024;
    options.nodes.heartbeatTimeout = std::chrono::seconds(2);
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.nodes.heartbeatTimeout = options.registration.heartbeatInterval;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.nodes.heartbeatTimeout = std::chrono::seconds(15);
    for (const auto interval : {0LL, -1LL, 2147483648LL}) {
        options.nodes.expirySweepInterval = std::chrono::milliseconds(interval);
        EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    }
    options.nodes.expirySweepInterval = std::chrono::seconds(1);
    options.registration.heartbeatInterval = std::chrono::milliseconds(0);
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.role = PlatformRole::kExecution;
    options.controlEndpoint = "127.0.0.1:8721";
    options.registration.heartbeatInterval = std::chrono::seconds(5);
    options.nodeRpc.rpcTimeout = 0;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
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
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        options.role = PlatformRole::kExecution;
        options.controlEndpoint = "127.0.0.1:8721";
        corrupt(options);
        EXPECT_THROW(PlatformApp app(options), std::invalid_argument);
    }
}

TEST_F(PlatformConfigTest, DirectControlOptionsRejectInvalidHttpReceiveDeadline)
{
    for (const auto role : {PlatformRole::kCombined, PlatformRole::kControl}) {
        for (const auto value : {0LL, -1LL, 2147483648LL}) {
            PlatformOptions options;
            options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
            options.managedMemoryBytes = 1024ULL * 1024 * 1024;
            options.role = role;
            options.http.receiveTimeout = std::chrono::milliseconds(value);
            EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        }
    }
}

TEST_F(PlatformConfigTest, DirectOptionsRejectInvalidHttpPolicyForControlRoles)
{
    const std::vector<std::function<void(HttpServerOptions&)>> invalid{
        [](auto& value) { value.maxConcurrency = 0; },
        [](auto& value) { value.listenAddress.clear(); },
        [](auto& value) { value.payloadMaxLength = 0; },
        [](auto& value) { value.payloadMaxLength = 4U * 1024 * 1024 + 1; },
        [](auto& value) { value.maxBufferedPayloadSize = value.payloadMaxLength - 1; },
        [](auto& value) { value.idleTimeout = std::chrono::milliseconds(1001); },
        [](auto& value) { value.downloadTimeout = std::chrono::milliseconds(0); }
    };
    for (const auto& corrupt : invalid) {
        PlatformOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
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
    execution.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    execution.managedMemoryBytes = 1024ULL * 1024 * 1024;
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

    control.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;

    control.managedMemoryBytes = 1024ULL * 1024 * 1024;
    control.role = PlatformRole::kControl;
    control.pluginHeartbeatTimeout = std::chrono::milliseconds(0);
    EXPECT_NO_THROW(ValidatePlatformOptions(control));
    control.role = PlatformRole::kCombined;
    EXPECT_THROW(ValidatePlatformOptions(control), std::invalid_argument);
}

TEST_F(PlatformConfigTest, DiagnosticsIdentifyTheFirstInvalidPolicyAndCrossFieldConstraint)
{
    struct InvalidPolicy
    {
        std::function<void(PlatformOptions&)> corrupt;
        std::string field;
        std::string constraint;
    };
    const std::vector<InvalidPolicy> policies{
        {[](auto& options) {
             options.jobs.resultRetention = std::chrono::milliseconds(0);
             options.results.maxFileSize = 0;
         },
         "jobs.resultRetention", "365"},
        {[](auto& options) { options.results.maxFileSize = options.results.maxTotalSize + 1; }, "results.maxFileSize",
         "results.maxTotalSize"},
        {[](auto& options) { options.dispatch.executor.queueMaxPayloadSize = options.dispatch.maxPayloadSize - 1; },
         "dispatch.executor.queueMaxPayloadSize", "dispatch.maxPayloadSize"},
        {[](auto& options) { options.http.maxBufferedPayloadSize = options.http.payloadMaxLength - 1; },
         "http.maxBufferedPayloadSize", "http.payloadMaxLength"},
        {[](auto& options) { options.http.payloadMaxLength = 4U * 1024 * 1024 + 1; }, "http.payloadMaxLength", "4 MiB"}
    };
    for (const auto& policy : policies) {
        SCOPED_TRACE(policy.field);
        PlatformOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        policy.corrupt(options);
        try {
            ValidatePlatformOptions(options);
            FAIL() << "非法策略必须在创建运行资源前被拒绝";
        } catch (const std::invalid_argument& error) {
            const std::string message = error.what();
            EXPECT_NE(message.find(policy.field), std::string::npos);
            EXPECT_NE(message.find(policy.constraint), std::string::npos);
        }
    }
}

}  // namespace
}  // namespace dcp

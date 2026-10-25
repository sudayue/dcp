#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <memory>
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
#include "infra/memory/MemoryBudget.h"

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

TEST_F(PlatformConfigTest, KeepsFixedPathsAndLoadsDeploymentChoices)
{
    const auto options = Load(
        "platform:\n  role: control\n  rpc_endpoint: 127.0.0.1:9001\n  http_port: 9000\n"
        "  http:\n    listen_address: 127.0.0.1\n"
    );
    EXPECT_EQ(options.role, PlatformRole::kControl);
    EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:9001");
    EXPECT_EQ(options.httpPort, 9000);
    EXPECT_EQ(options.payloadDirectory, "data/cache");
    EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v14.db");
    EXPECT_EQ(options.logFile, "logs/platform.log");
    EXPECT_EQ(options.http.listenAddress, "127.0.0.1");
}

TEST_F(PlatformConfigTest, UsesMemoryDefaultsForMissingResourcesAndIndependentLimits)
{
    struct MemoryProfile
    {
        const char* yaml;
        std::size_t memoryMaxMiB;
        std::size_t managedMemoryMiB;
    };
    for (const auto& profile :
         {MemoryProfile{"", 2048, 1024}, MemoryProfile{"  resources: {}\n", 2048, 1024},
          MemoryProfile{"  resources:\n    memory_max_mib: 3072\n", 3072, 1024},
          MemoryProfile{"  resources:\n    managed_memory_mib: 512\n", 2048, 512}}) {
        SCOPED_TRACE(profile.yaml);
        const auto options = Load("platform:\n  role: control\n" + std::string(profile.yaml));
        EXPECT_EQ(options.memoryMaxBytes, profile.memoryMaxMiB * 1024 * 1024);
        EXPECT_EQ(options.managedMemoryBytes, profile.managedMemoryMiB * 1024 * 1024);
        EXPECT_NO_THROW(ValidatePlatformOptions(options));
    }
    const PlatformOptions direct;
    EXPECT_EQ(direct.memoryMaxBytes, 2048ULL * 1024 * 1024);
    EXPECT_EQ(direct.managedMemoryBytes, 1024ULL * 1024 * 1024);
    EXPECT_NO_THROW(ValidatePlatformOptions(direct));
}

TEST_F(PlatformConfigTest, RejectsUnfulfillableMemoryProfile)
{
    auto options = Load("platform: {}\n");
    options.managedMemoryBytes = 0;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.managedMemoryBytes = options.memoryMaxBytes;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.managedMemoryBytes = options.dispatch.maxResultSize;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
}

TEST_F(PlatformConfigTest, MiBAndLegacyByteProfilesProduceIdenticalRuntimeValues)
{
    for (const auto* role : {"combined", "control", "execution"}) {
        SCOPED_TRACE(role);
        const auto platform = "platform:\n  role: " + std::string(role) + "\n  control_endpoint: 127.0.0.1:8721\n";
        const auto mib = LoadPlatformOptions(YamlReader::FromNode(
            YAML::Load(platform + "  resources:\n    memory_max_mib: 2048\n    managed_memory_mib: 1024\n")
        ));
        const auto bytes = LoadPlatformOptions(YamlReader::FromNode(YAML::Load(
            platform + "  resources:\n    memory_max_bytes: 2147483648\n    managed_memory_bytes: 1073741824\n"
        )));
        EXPECT_EQ(mib.memoryMaxBytes, 2ULL * 1024 * 1024 * 1024);
        EXPECT_EQ(mib.managedMemoryBytes, 1024ULL * 1024 * 1024);
        EXPECT_EQ(mib.memoryMaxBytes, bytes.memoryMaxBytes);
        EXPECT_EQ(mib.managedMemoryBytes, bytes.managedMemoryBytes);
        EXPECT_NO_THROW(ValidatePlatformOptions(mib));
        EXPECT_NO_THROW(ValidatePlatformOptions(bytes));
    }
}

TEST_F(PlatformConfigTest, RejectsMixedUnitKeysForEachMemoryLimit)
{
    for (const auto* legacy : {"memory_max_bytes: 2147483648", "managed_memory_bytes: 1073741824"}) {
        SCOPED_TRACE(legacy);
        const auto reader = YamlReader::FromNode(YAML::Load(
            "platform:\n  resources:\n    memory_max_mib: 2048\n    managed_memory_mib: 1024\n    " +
            std::string(legacy) + "\n"
        ));
        EXPECT_THROW(LoadPlatformOptions(reader), std::runtime_error);
    }
}

TEST_F(PlatformConfigTest, DefersZeroMiBRejectionToDomainMemoryValidation)
{
    const auto options = LoadPlatformOptions(
        YamlReader::FromNode(YAML::Load("platform:\n  resources:\n    memory_max_mib: 0\n    managed_memory_mib: 0\n"))
    );
    EXPECT_EQ(options.memoryMaxBytes, 0U);
    EXPECT_EQ(options.managedMemoryBytes, 0U);
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
}

TEST_F(PlatformConfigTest, KeepsOnlyCommunicationProtectionForDirectResultHandoff)
{
    auto options = Load("platform: {}\n");
    const auto protectedBytes = kPlatformTransferReserveBytes + 1;
    options.memoryBudget = std::make_shared<memory::MemoryBudget>(options.managedMemoryBytes, protectedBytes);
    EXPECT_NO_THROW(ValidatePlatformOptions(options));
    options.memoryBudget = std::make_shared<memory::MemoryBudget>(options.managedMemoryBytes, protectedBytes - 1);
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
}

TEST_F(PlatformConfigTest, IgnoresRetiredPathsAndUnconsumedFields)
{
    for (const auto* yaml :
         {"platform:\n  projection_path: /tmp/old.db\n", "platform:\n  results:\n    directory: /tmp/results\n",
          "platform:\n  rpc_endpont: 127.0.0.1:8720\n", "logging:\n  leve: DEBUG\nplatform: {}\n"}) {
        const auto options = Load(yaml);
        EXPECT_EQ(options.projection.dbPath, "data/platform_runtime_v14.db");
        EXPECT_EQ(options.rpcEndpoint, "127.0.0.1:8720");
    }
}

TEST_F(PlatformConfigTest, StartupAndLoggingReadTheSameSnapshotAfterFileReplacement)
{
    std::ofstream(m_path) << "platform:\n  role: control\n"
                             "  resources:\n    memory_max_bytes: 2147483648\n    managed_memory_bytes: 1073741824\n"
                             "logging:\n  level: WARN\n";
    const YamlReader snapshot(m_path);
    std::ofstream(m_path) << "platform:\n  role: execution\nlogging:\n  level: ERROR\n";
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
        EXPECT_EQ(options.dispatch.maxResultSize, 256U * 1024 * 1024);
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
    for (const auto* field : {"max_live_sessions", "rpc_threads", "max_input_size"}) {
        const auto options = Load("platform:\n  " + std::string(field) + ": 1\n");
        EXPECT_EQ(options.maxLiveSessions, 64U);
        EXPECT_EQ(options.rpcThreads, 4U);
        EXPECT_EQ(options.maxInputSize, 64U * 1024 * 1024);
    }
    EXPECT_EQ(Load("platform:\n  http:\n    receive_timeout: 1\n").http.receiveTimeout, std::chrono::seconds(60));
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

TEST_F(PlatformConfigTest, FinalApplicationRejectsEmbeddedNulInDeploymentAddresses)
{
    const auto local = Load("platform:\n  rpc_endpoint: \"127.0.0.1:9000\\0ignored:8720\"\n");
    EXPECT_NE(local.rpcEndpoint.find('\0'), std::string::npos);
    EXPECT_THROW(PlatformApp app(local), std::runtime_error);
    const auto execution =
        Load("platform:\n  role: execution\n  control_endpoint: \"127.0.0.1:9000\\0ignored:8720\"\n");
    EXPECT_NE(execution.controlEndpoint.find('\0'), std::string::npos);
    EXPECT_THROW(PlatformApp app(execution), std::runtime_error);
}

TEST_F(PlatformConfigTest, FinalApplicationValidatesAfterDeploymentOverrides)
{
    auto options = Load("platform:\n  rpc_endpoint: 127.0.0.1:0\n");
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
        [](auto& value) { value.idleTimeout = std::chrono::milliseconds(1001); }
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

TEST_F(PlatformConfigTest, TemporaryCachePolicyOnlyAppliesToControlRoles)
{
    PlatformOptions options;
    options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    options.managedMemoryBytes = 1024ULL * 1024 * 1024;
    options.role = PlatformRole::kExecution;
    options.controlEndpoint = "127.0.0.1:8721";
    options.payloadDirectory.clear();
    options.maxPayloadCacheSize = 0;
    EXPECT_NO_THROW(ValidatePlatformOptions(options));
    options.maxInputSize = 0;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options.maxInputSize = 1024;
    for (const auto role : {PlatformRole::kControl, PlatformRole::kCombined}) {
        options.role = role;
        EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        options.payloadDirectory = "/tmp/cache";
        EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
        options.payloadDirectory.clear();
    }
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
             options.jobs.failureRetention = std::chrono::milliseconds(0);
             options.dispatch.maxResultSize = 0;
         },
         "jobs.failureRetention", "365"},
        {[](auto& options) { options.dispatch.maxResultSize = 0; }, "dispatch.maxResultSize", "INT_MAX"},
        {[](auto& options) { options.dispatch.maxResultSize = std::numeric_limits<std::size_t>::max(); },
         "dispatch.maxResultSize", "INT_MAX"},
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

/** @brief 插件实例 YAML 的部署边界与内部策略校验。 */
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginProcessOptions.h"

namespace dcp::plugin {
namespace {
class PluginProcessOptionsTest : public ::testing::Test
{
protected:
    void SetUp() override { m_path = std::filesystem::temp_directory_path() / ("plugin-options-" + GenerateUuidV4()); }
    void TearDown() override { std::filesystem::remove(m_path); }
    PluginProcessOptions Read(const std::string& extra = {})
    {
        std::ofstream stream(m_path);
        stream << "memory_max_bytes: 2147483648\nmanaged_memory_bytes: 1610612736\ninstance_name: "
                  "node01\nendpoint: 127.0.0.1:9000\n"
                  "platform_endpoint: 127.0.0.1:8000\n"
               << extra;
        stream.close();
        return ReadPluginProcessOptions(YamlReader(m_path));
    }
    std::filesystem::path m_path;
};

TEST_F(PluginProcessOptionsTest, UsesOneRpcEndpointAndDoesNotReadRetiredSplitFields)
{
    const auto options = Read("listen_endpoint: null\nadvertise_endpoint: []\n");
    EXPECT_EQ(options.endpoint, "127.0.0.1:9000");
    EXPECT_EQ(options.platformEndpoint, "127.0.0.1:8000");
    EXPECT_NO_THROW(ValidatePluginProcessOptions(options));
}

TEST_F(PluginProcessOptionsTest, ReadsMiBMemoryBudgetsAndKeepsByteValuesInsideTheProcess)
{
    std::ofstream(m_path) << "memory_max_mib: 2048\nmanaged_memory_mib: 1536\n"
                             "instance_name: acoustic\nendpoint: 127.0.0.1:9000\n";
    const auto options = ReadPluginProcessOptions(YamlReader(m_path));
    EXPECT_EQ(options.memoryMaxBytes, 2147483648ULL);
    EXPECT_EQ(options.managedMemoryBytes, 1610612736ULL);
    EXPECT_NO_THROW(ValidatePluginProcessOptions(options));
    const auto legacy = Read();
    EXPECT_EQ(legacy.memoryMaxBytes, options.memoryMaxBytes);
    EXPECT_EQ(legacy.managedMemoryBytes, options.managedMemoryBytes);
}

TEST_F(PluginProcessOptionsTest, UsesAcousticMemoryDefaultsForMissingAndPartiallyConfiguredBudgets)
{
    struct MemoryProfile
    {
        const char* yaml;
        std::size_t memoryMaxMiB;
        std::size_t managedMemoryMiB;
    };
    for (const auto& profile :
         {MemoryProfile{"", 4096, 3072}, MemoryProfile{"memory_max_mib: 5120\n", 5120, 3072},
          MemoryProfile{"managed_memory_mib: 2048\n", 4096, 2048}}) {
        SCOPED_TRACE(profile.yaml);
        std::ofstream(m_path) << "instance_name: acoustic\nendpoint: 127.0.0.1:9000\n" << profile.yaml;
        const auto options = ReadPluginProcessOptions(YamlReader(m_path));
        EXPECT_EQ(options.memoryMaxBytes, profile.memoryMaxMiB * 1024 * 1024);
        EXPECT_EQ(options.managedMemoryBytes, profile.managedMemoryMiB * 1024 * 1024);
        EXPECT_NO_THROW(ValidatePluginProcessOptions(options));
    }
    const PluginProcessOptions direct;
    EXPECT_EQ(direct.memoryMaxBytes, 4096ULL * 1024 * 1024);
    EXPECT_EQ(direct.managedMemoryBytes, 3072ULL * 1024 * 1024);
}

TEST_F(PluginProcessOptionsTest, RejectsDuplicateMemoryUnitsIncludingExplicitNull)
{
    for (const auto* extra :
         {"memory_max_mib: 2048\n", "managed_memory_mib: 1536\n", "memory_max_mib: null\n", "managed_memory_mib: null\n"
         }) {
        SCOPED_TRACE(extra);
        EXPECT_THROW(Read(extra), std::exception);
    }
}

TEST_F(PluginProcessOptionsTest, RejectsInvalidMiBAmountsBeforeUsingDeploymentValues)
{
    for (const auto* amount : {"-1", "1.5", "true", "null", "[]", "18446744073709551615"}) {
        SCOPED_TRACE(amount);
        std::ofstream(m_path) << "memory_max_mib: " << amount
                              << "\nmanaged_memory_mib: 1536\n"
                                 "instance_name: acoustic\nendpoint: 127.0.0.1:9000\n";
        EXPECT_THROW(ReadPluginProcessOptions(YamlReader(m_path)), std::exception);
    }
    std::ofstream(m_path) << "memory_max_mib: 2048\nmanaged_memory_mib: 0\n"
                             "instance_name: acoustic\nendpoint: 127.0.0.1:9000\n";
    EXPECT_THROW(ValidatePluginProcessOptions(ReadPluginProcessOptions(YamlReader(m_path))), std::invalid_argument);
}

TEST_F(PluginProcessOptionsTest, SplitFieldsDoNotReplaceRequiredEndpoint)
{
    std::ofstream(m_path) << "memory_max_bytes: 2147483648\nmanaged_memory_bytes: 1610612736\n"
                             "instance_name: acoustic\nlisten_endpoint: 127.0.0.1:9000\n"
                             "advertise_endpoint: 127.0.0.1:9000\n";
    EXPECT_THROW(ReadPluginProcessOptions(YamlReader(m_path)), std::runtime_error);
}

TEST_F(PluginProcessOptionsTest, EndpointRejectsUnusableAddressesWithoutRestrictingNodePlacement)
{
    auto options = Read();
    for (const auto* endpoint : {"", "127.0.0.1:0", "0.0.0.0:9000", "[::]:9000"}) {
        options.endpoint = endpoint;
        EXPECT_THROW(ValidatePluginProcessOptions(options), std::runtime_error) << endpoint;
    }
    options.endpoint = "192.168.1.20:9000";
    EXPECT_NO_THROW(ValidatePluginProcessOptions(options));
}

TEST_F(PluginProcessOptionsTest, FixedPathsIgnoreOldYamlFields)
{
    auto options = Read("payload_directory: null\nplugin_db: []\nlog_file: {}\nsnapshot_directory: ''\n");
    ConfigurePluginPaths(options, "acoustic");
    EXPECT_EQ(options.payloadDirectory, "data/plugins/acoustic/node01/cache");
    EXPECT_EQ(options.logFile, "logs/plugins/acoustic/node01.log");
    EXPECT_EQ(options.maxPayloadCacheSize, 1024U * 1024 * 1024);
}

TEST_F(PluginProcessOptionsTest, DefaultAcousticUsesOneDataDirectoryLevel)
{
    auto options = Read();
    options.instanceName = "acoustic";
    ConfigurePluginPaths(options, "acoustic");
    EXPECT_EQ(options.payloadDirectory, "data/plugins/acoustic/cache");
    EXPECT_EQ(options.payloadDirectory.parent_path() / "input_snapshots", "data/plugins/acoustic/input_snapshots");
    EXPECT_EQ(options.logFile, "logs/plugins/acoustic/acoustic.log");
    EXPECT_EQ(options.instanceName, "acoustic");

    options.instanceName.clear();
    ConfigurePluginPaths(options, "acoustic");
    EXPECT_EQ(options.payloadDirectory, "data/plugins/acoustic/cache");
    EXPECT_TRUE(options.instanceName.empty());
}

TEST_F(PluginProcessOptionsTest, ComponentAndInstanceDetermineIsolatedPaths)
{
    auto first = Read();
    auto second = first;
    second.instanceName = "second";
    ConfigurePluginPaths(first, "acoustic");
    ConfigurePluginPaths(second, "acoustic");
    EXPECT_NE(first.payloadDirectory, second.payloadDirectory);
    EXPECT_NE(first.logFile, second.logFile);
    ConfigurePluginPaths(first, "model");
    EXPECT_EQ(first.payloadDirectory, "data/plugins/model/node01/cache");
    EXPECT_EQ(first.logFile, "logs/plugins/model/node01.log");
    first.instanceName.clear();
    ConfigurePluginPaths(first, "model");
    EXPECT_EQ(first.payloadDirectory, "data/plugins/model/model/cache");
    EXPECT_EQ(first.logFile, "logs/plugins/model/model.log");
    EXPECT_TRUE(first.instanceName.empty());
}

TEST_F(PluginProcessOptionsTest, RejectsInstanceNamesThatEscapeRuntimeDirectories)
{
    for (const auto* name : {".", "..", "../outside", "/absolute", "a/b", "a\\b", "a\nb", "a b"}) {
        auto options = Read();
        options.instanceName = name;
        EXPECT_THROW(ConfigurePluginPaths(options, "acoustic"), std::invalid_argument) << name;
    }
}

TEST_F(PluginProcessOptionsTest, ExplicitEmptyOrNullEnabledOperationsFail)
{
    EXPECT_THROW(Read("enabled_operations: []\n"), std::invalid_argument);
    EXPECT_THROW(Read("enabled_operations: null\n"), std::runtime_error);
    const auto options = Read("enabled_operations: [echo.copy]\n");
    EXPECT_EQ(options.enabledOperations, (std::vector<std::string>{"echo.copy"}));
    EXPECT_EQ(options.maxLiveSessions, 64U);
}
TEST_F(PluginProcessOptionsTest, KeepsPlatformEndpointWhenOldWorkerEndpointIsPresent)
{
    EXPECT_EQ(Read("worker_endpoint: 127.0.0.1:9999\n").platformEndpoint, "127.0.0.1:8000");
}
TEST_F(PluginProcessOptionsTest, LeavesMachineRunningBudgetAndSolverThreadsToConcreteProgram)
{
    const auto value = Read("solver_threads: 2\nmax_running: 1\n");
    EXPECT_EQ(value.instanceName, "node01");
    EXPECT_EQ(value.allowedThreads, 1U);
    EXPECT_FALSE(value.maxRunning);
    EXPECT_FALSE(value.maxQueued);
    EXPECT_FALSE(value.maxInputSize);
    EXPECT_EQ(value.executionTimeout, std::chrono::seconds(120));
}
TEST_F(PluginProcessOptionsTest, DoesNotParseMachineBudgetFromYaml)
{
    for (const auto* extra : {"max_running: -1\n", "max_running: null\n", "max_running: 9223372036854775808\n"}) {
        SCOPED_TRACE(extra);
        EXPECT_FALSE(Read(extra).maxRunning);
    }
}
TEST_F(PluginProcessOptionsTest, FinalValidationRejectsZeroProgramBudget)
{
    auto options = Read();
    options.maxRunning = 0;
    EXPECT_THROW(ValidatePluginProcessOptions(options), std::invalid_argument);
    options.maxRunning = 1;
    EXPECT_NO_THROW(ValidatePluginProcessOptions(options));
}
TEST_F(PluginProcessOptionsTest, ReportsSpecificFieldsInExistingValidationOrder)
{
    auto options = Read();
    const auto expectField = [&](const char* field) {
        try {
            ValidatePluginProcessOptions(options);
            FAIL() << "无效配置必须被拒绝：" << field;
        } catch (const std::invalid_argument& error) {
            EXPECT_NE(std::string(error.what()).find(field), std::string::npos) << error.what();
        }
    };
    options.rpcThreads = 0;
    options.maxCallWindow = 0;
    options.payloadDirectory.clear();
    expectField("rpcThreads");
    options.rpcThreads = 4;
    expectField("maxCallWindow");
    options.maxCallWindow = 4;
    expectField("payloadDirectory");

    options = Read();
    options.maxCallInputSize = options.maxRetainedInputSize + 1;
    expectField("maxCallInputSize");
    options.maxCallInputSize = options.maxRetainedInputSize;
    options.shutdownTimeout = std::chrono::milliseconds(0);
    expectField("shutdownTimeout");
    options.shutdownTimeout = std::chrono::seconds(5);
    options.registrationRetryBackoff = std::chrono::milliseconds(30001);
    expectField("registrationRetryBackoff");
    options.registrationRetryBackoff = std::chrono::milliseconds(1000);
    options.maxResultSize = 0;
    expectField("maxResultSize");
}
TEST_F(PluginProcessOptionsTest, FinalValidationRejectsUnusableDeploymentValues)
{
    for (const auto* source :
         {"memory_max_bytes: 2147483648\nmanaged_memory_bytes: 1610612736\ninstance_name: node01\nendpoint: "
          "127.0.0.1:0\n",
          "memory_max_bytes: 2147483648\nmanaged_memory_bytes: 1610612736\ninstance_name: node01\nendpoint: "
          "0.0.0.0:9000\n"}) {
        SCOPED_TRACE(source);
        std::ofstream(m_path) << source;
        const auto options = ReadPluginProcessOptions(YamlReader(m_path));
        EXPECT_THROW(ValidatePluginProcessOptions(options), std::exception);
    }
}
TEST_F(PluginProcessOptionsTest, KeepsProductionPoliciesWithoutYamlOverrides)
{
    const auto options = Read();
    EXPECT_EQ(options.rpcThreads, 4U);
    EXPECT_EQ(options.maxLiveSessions, 64U);
    EXPECT_EQ(options.maxRetainedInputSize, 64U * 1024 * 1024);
    EXPECT_EQ(options.maxCallInputSize, 64U * 1024 * 1024);
    EXPECT_EQ(options.maxCallWindow, 4U);
    EXPECT_EQ(options.maxPayloadCacheSize, 1024U * 1024 * 1024);
    EXPECT_FALSE(options.maxQueuedSize);
    EXPECT_FALSE(options.maxInputSize);
    EXPECT_FALSE(options.maxResultSize);
    EXPECT_EQ(options.heartbeatInterval, std::chrono::seconds(5));
    EXPECT_EQ(options.registrationRetryBackoff, std::chrono::seconds(1));
    EXPECT_EQ(options.registrationTimeout, std::chrono::seconds(3));
    EXPECT_EQ(options.executionTimeout, std::chrono::seconds(120));
    EXPECT_EQ(options.shutdownTimeout, std::chrono::seconds(5));
}
TEST_F(PluginProcessOptionsTest, KeepsStaticDefaultsWhenUnusedPolicyKeysArePresent)
{
    for (const auto* key :
         {"solver_threads",
          "max_running",
          "rpc_threads",
          "max_live_sessions",
          "max_retained_input_size",
          "max_call_input_size",
          "max_call_window",
          "max_payload_cache_size",
          "max_queued",
          "max_queued_size",
          "max_input_size",
          "max_result_size",
          "heartbeat_interval",
          "registration_retry_backoff",
          "registration_timeout",
          "execution_timeout",
          "shutdown_timeout",
          "max_retained_input_bytes",
          "max_call_input_bytes",
          "max_payload_cache_bytes",
          "max_queued_bytes",
          "max_input_bytes",
          "max_result_bytes",
          "heartbeat_interval_ms",
          "registration_retry_backoff_ms",
          "registration_timeout_ms",
          "execution_timeout_ms",
          "shutdown_timeout_ms",
          "solver_thread",
          "plugin_id",
          "model_dir",
          "snapshot_directory"}) {
        for (const auto* value : {"2048", "null"}) {
            SCOPED_TRACE(std::string(key) + ": " + value);
            const auto options = Read(std::string(key) + ": " + value + "\n");
            EXPECT_EQ(options.rpcThreads, 4U);
            EXPECT_EQ(options.allowedThreads, 1U);
            EXPECT_EQ(options.maxLiveSessions, 64U);
            EXPECT_EQ(options.maxRetainedInputSize, 64U * 1024 * 1024);
            EXPECT_EQ(options.maxCallInputSize, 64U * 1024 * 1024);
            EXPECT_EQ(options.maxCallWindow, 4U);
            EXPECT_EQ(options.maxPayloadCacheSize, 1024U * 1024 * 1024);
            EXPECT_EQ(options.heartbeatInterval, std::chrono::seconds(5));
            EXPECT_EQ(options.registrationRetryBackoff, std::chrono::seconds(1));
            EXPECT_EQ(options.registrationTimeout, std::chrono::seconds(3));
            EXPECT_EQ(options.executionTimeout, std::chrono::seconds(120));
            EXPECT_EQ(options.shutdownTimeout, std::chrono::seconds(5));
            EXPECT_FALSE(options.maxQueued);
            EXPECT_FALSE(options.maxRunning);
            EXPECT_FALSE(options.maxQueuedSize);
            EXPECT_FALSE(options.maxInputSize);
            EXPECT_FALSE(options.maxResultSize);
        }
    }
}
TEST_F(PluginProcessOptionsTest, LeavesProcessSpecificFieldsToConcreteProgram)
{
    std::ofstream(m_path) << "memory_max_bytes: 2147483648\nmanaged_memory_bytes: 1610612736\ninstance_name: "
                             "node01\nendpoint: 127.0.0.1:9000\n"
                             "plugin_id: model.test.1\nmodel_dir: models/test\n";
    EXPECT_EQ(ReadPluginProcessOptions(YamlReader(m_path)).instanceName, "node01");
}
TEST_F(PluginProcessOptionsTest, LoadsDiagnosticLoggingWithoutReadingRollingPolicies)
{
    const auto options = Read("logging:\n  level: DEBUG\n  console: true\n");
    EXPECT_EQ(options.logging.level, "DEBUG");
    EXPECT_TRUE(options.logging.console);
    for (const auto* key : {"max_size", "max_files", "unknown"}) {
        SCOPED_TRACE(key);
        const auto defaults = Read("logging:\n  " + std::string(key) + ": null\n");
        EXPECT_EQ(defaults.logging.maxSize, 50U * 1024 * 1024);
        EXPECT_EQ(defaults.logging.maxFiles, 5U);
    }
}
TEST_F(PluginProcessOptionsTest, CommonAndConcreteOptionsShareTheAcceptedFileSnapshot)
{
    Read("solver_threads: 2\nplugin_db: first.db\nlog_file: first.log\nlogging:\n  level: WARN\n");
    const YamlReader snapshot(m_path);
    Read("solver_threads: 8\nplugin_db: second.db\nlog_file: second.log\nlogging:\n  level: ERROR\n");
    const auto options = ReadPluginProcessOptions(snapshot);
    EXPECT_EQ(options.logging.level, "WARN");
    EXPECT_TRUE(options.logFile.empty());
    EXPECT_EQ(snapshot.Get<std::size_t>("solver_threads"), 2U);
    EXPECT_EQ(snapshot.Get<std::string>("plugin_db"), "first.db");
}

TEST_F(PluginProcessOptionsTest, RejectsMissingRequiredIdentityAndEndpoint)
{
    std::ofstream(m_path) << "endpoint: 127.0.0.1:9000\n";
    EXPECT_THROW(ReadPluginProcessOptions(YamlReader(m_path)), std::runtime_error);
}
}  // namespace
}  // namespace dcp::plugin

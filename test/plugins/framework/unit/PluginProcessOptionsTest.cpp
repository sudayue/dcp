/** @brief 插件实例 YAML 的公共参数、期限与容量校验。 */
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
        stream << "instance_name: node01\nlisten_endpoint: 127.0.0.1:9000\nadvertise_endpoint: 127.0.0.1:9000\n"
                  "platform_endpoint: 127.0.0.1:8000\n"
               << extra;
        stream.close();
        return ReadPluginProcessOptions(YamlReader(m_path));
    }
    std::filesystem::path m_path;
};

TEST_F(PluginProcessOptionsTest, LoadsPayloadCacheAndRejectsLegacyDataKeys)
{
    const auto options = Read("payload_directory: /tmp/payload\nmax_payload_cache_bytes: 33554432\n");
    EXPECT_EQ(options.payloadDirectory, "/tmp/payload");
    EXPECT_EQ(options.maxPayloadCacheBytes, 33554432U);
    EXPECT_THROW(Read("temporary_data_directory: /tmp/old\n"), std::invalid_argument);
    EXPECT_THROW(Read("max_temporary_data_bytes: 33554432\n"), std::invalid_argument);
}

TEST_F(PluginProcessOptionsTest, ExplicitEmptyOrNullEnabledOperationsFail)
{
    EXPECT_THROW(Read("enabled_operations: []\n"), std::invalid_argument);
    EXPECT_THROW(Read("enabled_operations: null\n"), std::runtime_error);
    const auto options = Read("enabled_operations: [echo.copy]\nmax_live_sessions: 3\n");
    EXPECT_EQ(options.enabledOperations, (std::vector<std::string>{"echo.copy"}));
    EXPECT_EQ(options.maxLiveSessions, 3U);
}
TEST_F(PluginProcessOptionsTest, RejectsLegacyWorkerEndpoint)
{
    EXPECT_THROW(Read("worker_endpoint: 127.0.0.1:8000\n"), std::invalid_argument);
    EXPECT_EQ(Read().platformEndpoint, "127.0.0.1:8000");
}
TEST_F(PluginProcessOptionsTest, LoadsLimitsAndCooperativeThreadBudget)
{
    const auto value =
        Read("solver_threads: 2\nmax_running: 1\nmax_queued: 0\nmax_input_bytes: 2048\nexecution_timeout_ms: 0\n");
    EXPECT_EQ(value.instanceName, "node01");
    EXPECT_EQ(value.allowedThreads, 2U);
    EXPECT_EQ(value.maxRunning, 1U);
    EXPECT_EQ(value.maxQueued, 0U);
    EXPECT_EQ(value.maxInputBytes, 2048U);
    EXPECT_EQ(value.executionTimeout.count(), 0);
}
TEST_F(PluginProcessOptionsTest, RejectsInvalidCapacityAndTimeout)
{
    for (const auto* extra :
         {"max_input_bytes: -1\n", "max_result_bytes: 0\n", "rpc_threads: 0\n", "shutdown_timeout_ms: 0\n",
          "execution_timeout_ms: -1\n", "max_running: null\n"}) {
        SCOPED_TRACE(extra);
        EXPECT_THROW(Read(extra), std::exception);
    }
}
TEST_F(PluginProcessOptionsTest, RejectsMissingRequiredIdentityAndEndpoint)
{
    std::ofstream(m_path) << "listen_endpoint: 127.0.0.1:9000\n";
    EXPECT_THROW(ReadPluginProcessOptions(YamlReader(m_path)), std::runtime_error);
}
}  // namespace
}  // namespace dcp::plugin

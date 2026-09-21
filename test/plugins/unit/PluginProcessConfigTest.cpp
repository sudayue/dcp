/**
 * @file PluginProcessConfigTest.cpp
 * @brief 插件进程共用配置适配器测试
 */

#include <chrono>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>

#include <gtest/gtest.h>

#include "plugins/Core/PluginProcessConfig.h"

namespace dcp {
namespace {

class PluginProcessConfigTest : public ::testing::Test
{
protected:
    void SetUp() override { m_path = std::filesystem::temp_directory_path() / "dcp_plugin_process_config_test.yaml"; }
    void TearDown() override { std::filesystem::remove(m_path); }

    void Write(const std::string& yaml) const
    {
        std::ofstream output(m_path);
        output << yaml;
    }

    std::filesystem::path m_path;
};

TEST_F(PluginProcessConfigTest, LoadsSharedModelAndHostFields)
{
    Write(R"(plugin:
  package_dir: /opt/dcp/models/demo
  listen_endpoint: 127.0.0.1:9101
  advertise_endpoint: 10.0.0.5:9101
  worker_endpoint: 10.0.0.2:8720
  db_path: /opt/dcp/data/plugin.db
  protocol_version: 3
  max_running: 6
  max_queued: 12
  worker_threads: 8
  heartbeat_interval_ms: 12000
logging:
  level: DEBUG
)");

    const PluginProcessConfig config = LoadPluginProcessConfig(m_path);
    EXPECT_EQ("/opt/dcp/models/demo", config.packageDir);
    EXPECT_EQ("127.0.0.1:9101", config.listenEndpoint);
    EXPECT_EQ("10.0.0.5:9101", config.advertiseEndpoint);
    EXPECT_EQ("10.0.0.2:8720", config.workerEndpoint);
    EXPECT_EQ("/opt/dcp/data/plugin.db", config.pluginDbPath);
    EXPECT_EQ(3U, config.protocolVersion);
    EXPECT_EQ(6U, config.maxRunning);
    EXPECT_EQ(12U, config.maxQueued);
    EXPECT_EQ(8U, config.workerThreads);
    EXPECT_EQ(std::chrono::milliseconds(12000), config.heartbeatInterval);
    EXPECT_EQ("DEBUG", config.logging.level);
    EXPECT_NO_THROW(ValidatePluginProcessConfig(config));
}

TEST_F(PluginProcessConfigTest, AllowsYamlDefaultsBeforeCliMerge)
{
    Write("plugin:\n  worker_endpoint: 127.0.0.1:8720\nlogging:\n  console: true\n");

    PluginProcessConfig config = LoadPluginProcessConfig(m_path);
    EXPECT_EQ("127.0.0.1:8720", config.workerEndpoint);
    EXPECT_TRUE(config.advertiseEndpoint.empty());
    EXPECT_TRUE(config.logging.console);

    config.packageDir = "/tmp/plugin";
    config.listenEndpoint = "127.0.0.1:9101";
    config.advertiseEndpoint = "127.0.0.1:9101";
    EXPECT_NO_THROW(ValidatePluginProcessConfig(config));
}

TEST_F(PluginProcessConfigTest, RejectsDynamicAndInvalidEndpoints)
{
    PluginProcessConfig config;
    config.listenEndpoint = "127.0.0.1:0";
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);

    config.listenEndpoint = "127.0.0.1:text";
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);

    config.listenEndpoint = "127.0.0.1:9101";
    config.workerEndpoint = "127.0.0.1:8720";
    config.advertiseEndpoint.clear();
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);
}

TEST_F(PluginProcessConfigTest, RejectsWildcardPublishedEndpointsAndUnpairedServiceEndpoints)
{
    PluginProcessConfig config;
    config.listenEndpoint = "0.0.0.0:9101";
    config.advertiseEndpoint = "0.0.0.0:9101";
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);

    config.advertiseEndpoint = "127.0.0.1:9101";
    config.workerEndpoint = "0.0.0.0:8720";
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);

    config.workerEndpoint.clear();
    config.advertiseEndpoint.clear();
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);
}

TEST_F(PluginProcessConfigTest, RejectsUnsupportedProtocolVersion)
{
    Write("plugin:\n  protocol_version: 4\n");
    EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);

    PluginProcessConfig config;
    config.protocolVersion = 4;
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);
}

TEST_F(PluginProcessConfigTest, RejectsWorkerThreadCountOutsideBrpcRange)
{
    PluginProcessConfig config;
    config.workerThreads = static_cast<std::size_t>(std::numeric_limits<int>::max()) + 1U;
    EXPECT_THROW(ValidatePluginProcessConfig(config), std::runtime_error);
}

TEST_F(PluginProcessConfigTest, RejectsInvalidHeartbeatAndYamlType)
{
    Write("plugin:\n  heartbeat_interval_ms: 0\n");
    EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);

    Write("plugin:\n  worker_threads: invalid\n");
    EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);

    Write("plugin:\n  max_running: -1\n");
    EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);
}

TEST_F(PluginProcessConfigTest, ShutdownTimeoutDefaultsToFiveSecondsAndMustBePositive)
{
    EXPECT_EQ(std::chrono::milliseconds(5000), PluginProcessConfig{}.shutdownTimeout);
    Write("plugin:\n  shutdown_timeout_ms: 120\n");
    EXPECT_EQ(std::chrono::milliseconds(120), LoadPluginProcessConfig(m_path).shutdownTimeout);
    for (const auto value : {"0", "-1"}) {
        Write(std::string("plugin:\n  shutdown_timeout_ms: ") + value + "\n");
        EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);
    }
}

TEST_F(PluginProcessConfigTest, ZeroMaxRunningAndQueuedMeanInheritAtConfigLayerOnly)
{
    // 配置层：0 是合法的“未配置 → 继承插件包声明”，必须原样保留，
    // 既不得被拒（区别于 -1），也不得在本层被解析成 1
    Write("plugin:\n  max_running: 0\n  max_queued: 0\n");
    const PluginProcessConfig config = LoadPluginProcessConfig(m_path);
    EXPECT_EQ(0U, config.maxRunning);
    EXPECT_EQ(0U, config.maxQueued);

    // 未声明时默认值同样是 0（继承），而不是某个隐式正数
    Write("plugin:\n  worker_threads: 4\n");
    const PluginProcessConfig defaults = LoadPluginProcessConfig(m_path);
    EXPECT_EQ(0U, defaults.maxRunning);
    EXPECT_EQ(0U, defaults.maxQueued);

    // 负值仍属非法：只有 0 承载继承语义
    Write("plugin:\n  max_queued: -1\n");
    EXPECT_THROW(LoadPluginProcessConfig(m_path), std::runtime_error);
}

}  // namespace
}  // namespace dcp

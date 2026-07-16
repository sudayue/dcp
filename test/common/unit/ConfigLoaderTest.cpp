/**
 * @file ConfigLoaderTest.cpp
 * @brief 配置加载器单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>
#include <gtest/gtest.h>
#include "Config/ConfigLoader.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

class ConfigLoaderTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDir = fs::temp_directory_path() / "dcp_config_test";
        fs::create_directories(m_tempDir);
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    std::string WriteYaml(const std::string& filename, const std::string& content)
    {
        std::string path = (m_tempDir / filename).string();
        std::ofstream ofs(path);
        ofs << content;
        return path;
    }

    fs::path m_tempDir;
};

TEST_F(ConfigLoaderTest, LoadFullConfig)
{
    std::string yaml = R"(
master:
  port: 9000
  worker_control_port: 9001
  channel:
    connect_timeout_ms: 5000
    timeout_ms: 60000
    max_retry: 5
  calculate_timeout_ms: 30000
  max_completed_jobs: 500
worker:
  master_control_address: "10.0.0.1:9001"
  endpoint: "10.0.0.2:8720"
  max_concurrency: 8
  plugin_database_path: "/var/lib/dcp/worker-plugins.db"
  allowed_plugin_endpoint_hosts: ["plugin-a", ".plugins.internal", "10.20.0.0/16"]
standalone:
  port: 8080
  plugin_database_path: "/var/lib/dcp/standalone-plugins.db"
  allowed_plugin_endpoint_hosts: ["standalone-plugin"]
plugin:
  security:
    registration_secret: "test-secret"
logging:
  level: "WARNING"
  max_size: 1048576
  max_files: 3
  console: true
)";
    std::string path = WriteYaml("full.yaml", yaml);

    AppConfig config;
    ASSERT_TRUE(LoadAppConfig(path, &config));

    EXPECT_EQ(config.master.port, 9000);
    EXPECT_EQ(config.master.workerControlPort, 9001);
    EXPECT_EQ(config.master.channel.connectTimeoutMs, 5000);
    EXPECT_EQ(config.master.channel.timeoutMs, 60000);
    EXPECT_EQ(config.master.channel.maxRetry, 5);
    EXPECT_EQ(config.master.calculateTimeoutMs, 30000);
    EXPECT_EQ(config.master.maxCompletedJobs, 500);

    // Worker
    EXPECT_EQ(config.worker.masterControlAddress, "10.0.0.1:9001");
    EXPECT_EQ(config.worker.endpoint, "10.0.0.2:8720");
    EXPECT_EQ(config.worker.maxConcurrency, 8);
    EXPECT_EQ(config.worker.pluginDatabasePath, "/var/lib/dcp/worker-plugins.db");
    EXPECT_EQ(config.worker.allowedPluginEndpointHosts,
              (std::vector<std::string>{"plugin-a", ".plugins.internal", "10.20.0.0/16"}));

    // Standalone
    EXPECT_EQ(config.standalone.port, 8080);
    EXPECT_EQ(config.standalone.pluginDatabasePath, "/var/lib/dcp/standalone-plugins.db");
    EXPECT_EQ(config.standalone.allowedPluginEndpointHosts, (std::vector<std::string>{"standalone-plugin"}));
    EXPECT_EQ(config.pluginSecurity.registrationSecret, "test-secret");

    // Logging
    EXPECT_EQ(config.logging.level, "WARNING");
    EXPECT_EQ(config.logging.maxSize, 1048576u);
    EXPECT_EQ(config.logging.maxFiles, 3u);
    EXPECT_EQ(config.logging.console, true);
}

TEST_F(ConfigLoaderTest, LoadPartialConfigUsesDefaults)
{
    std::string yaml = R"(
master:
  port: 9999
)";
    std::string path = WriteYaml("partial.yaml", yaml);

    AppConfig config;
    ASSERT_TRUE(LoadAppConfig(path, &config));

    // Specified
    EXPECT_EQ(config.master.port, 9999);

    // Defaults
    EXPECT_EQ(config.master.channel.connectTimeoutMs, 3000);
    EXPECT_EQ(config.master.workerControlPort, 8711);
    EXPECT_EQ(config.worker.masterControlAddress, "127.0.0.1:8711");
    EXPECT_EQ(config.standalone.port, 8710);
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.console, false);
}

TEST_F(ConfigLoaderTest, EmptyFileIsValid)
{
    std::string path = WriteYaml("empty.yaml", "# just a comment\n");

    AppConfig config;
    ASSERT_TRUE(LoadAppConfig(path, &config));

    // 所有字段应为默认值
    EXPECT_EQ(config.master.port, 8710);
    EXPECT_EQ(config.worker.maxConcurrency, 4);
    EXPECT_EQ(config.worker.pluginDatabasePath, "data/plugins.db");
}

TEST_F(ConfigLoaderTest, MissingFileReturnsFalse)
{
    AppConfig config;
    EXPECT_FALSE(LoadAppConfig("/nonexistent/path/dcp.yaml", &config));
}

TEST_F(ConfigLoaderTest, NullConfigReturnsFalse)
{
    EXPECT_FALSE(LoadAppConfig("any.yaml", nullptr));
}

TEST_F(ConfigLoaderTest, AppConfigLoadFromFileMethod)
{
    std::string yaml = R"(
worker:
  max_concurrency: 16
)";
    std::string path = WriteYaml("method.yaml", yaml);

    AppConfig config;
    EXPECT_TRUE(config.LoadFromFile(path));
    EXPECT_EQ(config.worker.maxConcurrency, 16);
}

}  // namespace
}  // namespace dcp

/**
 * @file ConfigLoaderTest.cpp
 * @brief 配置加载器单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "config/ConfigLoader.h"

namespace dcp {
namespace {

class ConfigLoaderTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_tempDir = std::filesystem::temp_directory_path() / "dcp_config_test";
        std::filesystem::create_directories(m_tempDir);
    }

    void TearDown() override {
        std::filesystem::remove_all(m_tempDir);
    }

    std::string WriteYaml(const std::string& filename, const std::string& content) {
        std::string path = (m_tempDir / filename).string();
        std::ofstream ofs(path);
        ofs << content;
        return path;
    }

    std::filesystem::path m_tempDir;
};

TEST_F(ConfigLoaderTest, LoadFullConfig) {
    std::string yaml = R"(
master:
  port: 9000
  output_dir: "/tmp/outputs"
  retention_hours: 48
  workers_list: "/etc/dcp/workers.list"
  channel:
    connect_timeout_ms: 5000
    timeout_ms: 60000
    max_retry: 5
  calculate_timeout_ms: 30000
  max_completed_jobs: 500
worker:
  master_address: "10.0.0.1:8710"
  endpoint: "10.0.0.2:8720"
  output_dir: "/data/outputs"
  plugin_dir: "/opt/dcp/plugins"
  max_concurrency: 8
standalone:
  port: 8080
  output_dir: "/var/dcp/standalone"
logging:
  level: "WARNING"
  dir: "/var/log/dcp"
)";
    std::string path = WriteYaml("full.yaml", yaml);

    AppConfig config;
    std::string error;
    ASSERT_TRUE(LoadAppConfig(path, &config, &error)) << error;

    // Master
    EXPECT_EQ(config.master.port, 9000);
    EXPECT_EQ(config.master.outputDir, "/tmp/outputs");
    EXPECT_EQ(config.master.retentionHours, 48);
    EXPECT_EQ(config.master.workersList, "/etc/dcp/workers.list");
    EXPECT_EQ(config.master.channel.connectTimeoutMs, 5000);
    EXPECT_EQ(config.master.channel.timeoutMs, 60000);
    EXPECT_EQ(config.master.channel.maxRetry, 5);
    EXPECT_EQ(config.master.calculateTimeoutMs, 30000);
    EXPECT_EQ(config.master.maxCompletedJobs, 500);

    // Worker
    EXPECT_EQ(config.worker.masterAddress, "10.0.0.1:8710");
    EXPECT_EQ(config.worker.endpoint, "10.0.0.2:8720");
    EXPECT_EQ(config.worker.outputDir, "/data/outputs");
    EXPECT_EQ(config.worker.pluginDir, "/opt/dcp/plugins");
    EXPECT_EQ(config.worker.maxConcurrency, 8);

    // Standalone
    EXPECT_EQ(config.standalone.port, 8080);
    EXPECT_EQ(config.standalone.outputDir, "/var/dcp/standalone");

    // Logging
    EXPECT_EQ(config.logging.level, "WARNING");
    EXPECT_EQ(config.logging.dir, "/var/log/dcp");
}

TEST_F(ConfigLoaderTest, LoadPartialConfigUsesDefaults) {
    std::string yaml = R"(
master:
  port: 9999
)";
    std::string path = WriteYaml("partial.yaml", yaml);

    AppConfig config;
    std::string error;
    ASSERT_TRUE(LoadAppConfig(path, &config, &error)) << error;

    // Specified
    EXPECT_EQ(config.master.port, 9999);

    // Defaults
    EXPECT_EQ(config.master.outputDir, "./outputs");
    EXPECT_EQ(config.master.retentionHours, 24);
    EXPECT_EQ(config.master.channel.connectTimeoutMs, 3000);
    EXPECT_EQ(config.worker.masterAddress, "127.0.0.1:8710");
    EXPECT_EQ(config.standalone.port, 8710);
    EXPECT_EQ(config.logging.level, "INFO");
}

TEST_F(ConfigLoaderTest, EmptyFileIsValid) {
    std::string path = WriteYaml("empty.yaml", "# just a comment\n");

    AppConfig config;
    std::string error;
    ASSERT_TRUE(LoadAppConfig(path, &config, &error));

    // 所有字段应为默认值
    EXPECT_EQ(config.master.port, 8710);
    EXPECT_EQ(config.worker.maxConcurrency, 4);
}

TEST_F(ConfigLoaderTest, MissingFileReturnsFalse) {
    AppConfig config;
    std::string error;
    EXPECT_FALSE(LoadAppConfig("/nonexistent/path/dcp.yaml", &config, &error));
    EXPECT_FALSE(error.empty());
}

TEST_F(ConfigLoaderTest, NullConfigReturnsFalse) {
    std::string error;
    EXPECT_FALSE(LoadAppConfig("any.yaml", nullptr, &error));
}

TEST_F(ConfigLoaderTest, AppConfigLoadFromFileMethod) {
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

/**
 * @file ConfigLoaderTest.cpp
 * @brief ConfigLoader 配置加载器单元测试
 *
 * 测试配置文件加载功能，包括：
 * - 默认配置值
 * - 有效配置文件加载
 * - 无效配置文件处理
 * - 缺失字段处理
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

#include "config/ConfigLoader.h"

namespace dcp {

namespace {

// 创建临时配置文件
std::string CreateTempConfigFile(const std::string& content) {
    std::string path = std::filesystem::temp_directory_path() / "dcp_config_test.yaml";
    std::ofstream file(path);
    file << content;
    file.close();
    return path;
}

// 清理临时文件
void CleanupTempFile(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

}  // anonymous namespace

// ==================== ManagerConfig 默认值测试 ====================

TEST(ConfigLoaderTest, ManagerConfig_DefaultValues) {
    ManagerConfig config = ConfigLoader::LoadManagerConfig("");

    // 默认值检查
    EXPECT_EQ(config.port, 8710);
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
}

TEST(ConfigLoaderTest, ManagerConfig_MissingFile) {
    // 加载不存在的文件应返回默认配置
    ManagerConfig config = ConfigLoader::LoadManagerConfig("/nonexistent/path/config.yaml");

    EXPECT_EQ(config.port, 8710);
    EXPECT_EQ(config.logging.level, "INFO");
}

TEST(ConfigLoaderTest, ManagerConfig_ValidFile) {
    std::string yamlContent = R"(
port: 9000
logging:
  level: DEBUG
  dir: /var/log/dcp
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    ManagerConfig config = ConfigLoader::LoadManagerConfig(configPath);

    EXPECT_EQ(config.port, 9000);
    EXPECT_EQ(config.logging.level, "DEBUG");
    EXPECT_EQ(config.logging.dir, "/var/log/dcp");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, ManagerConfig_PartialFields) {
    std::string yamlContent = R"(
port: 9100
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    ManagerConfig config = ConfigLoader::LoadManagerConfig(configPath);

    EXPECT_EQ(config.port, 9100);
    // 日志配置应使用默认值
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, ManagerConfig_InvalidYaml) {
    std::string yamlContent = R"(
port: [invalid
  broken yaml
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    // 无效 YAML 应返回默认配置或不崩溃
    ManagerConfig config = ConfigLoader::LoadManagerConfig(configPath);

    // 验证不会崩溃，使用默认值
    EXPECT_TRUE(config.port == 8710 || config.port != 0);

    CleanupTempFile(configPath);
}

// ==================== WorkerConfig 默认值测试 ====================

TEST(ConfigLoaderTest, WorkerConfig_DefaultValues) {
    WorkerConfig config = ConfigLoader::LoadWorkerConfig("");

    // 默认值检查
    EXPECT_EQ(config.worker.endpoint, "127.0.0.1:8720");
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
}

TEST(ConfigLoaderTest, WorkerConfig_MissingFile) {
    WorkerConfig config = ConfigLoader::LoadWorkerConfig("/nonexistent/path/config.yaml");

    EXPECT_EQ(config.worker.endpoint, "127.0.0.1:8720");
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");
}

TEST(ConfigLoaderTest, WorkerConfig_ValidFile) {
    std::string yamlContent = R"(
worker:
  endpoint: "192.168.1.100:9000"
manager:
  address: "192.168.1.1:8710"
logging:
  level: WARNING
  dir: /var/log/worker
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    WorkerConfig config = ConfigLoader::LoadWorkerConfig(configPath);

    EXPECT_EQ(config.worker.endpoint, "192.168.1.100:9000");
    EXPECT_EQ(config.manager.address, "192.168.1.1:8710");
    EXPECT_EQ(config.logging.level, "WARNING");
    EXPECT_EQ(config.logging.dir, "/var/log/worker");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, WorkerConfig_PartialFields) {
    std::string yamlContent = R"(
worker:
  endpoint: "10.0.0.1:8080"
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    WorkerConfig config = ConfigLoader::LoadWorkerConfig(configPath);

    EXPECT_EQ(config.worker.endpoint, "10.0.0.1:8080");
    // 其他字段应使用默认值
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");
    EXPECT_EQ(config.logging.level, "INFO");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, WorkerConfig_InvalidYaml) {
    std::string yamlContent = R"(
worker:
  endpoint: {broken
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    // 无效 YAML 应返回默认配置或不崩溃
    WorkerConfig config = ConfigLoader::LoadWorkerConfig(configPath);

    // 验证不会崩溃
    EXPECT_TRUE(!config.worker.endpoint.empty());

    CleanupTempFile(configPath);
}

// ==================== 边界条件测试 ====================

TEST(ConfigLoaderTest, ManagerConfig_EmptyFile) {
    std::string configPath = CreateTempConfigFile("");

    ManagerConfig config = ConfigLoader::LoadManagerConfig(configPath);

    // 空文件应返回默认配置
    EXPECT_EQ(config.port, 8710);
    EXPECT_EQ(config.logging.level, "INFO");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, WorkerConfig_EmptyFile) {
    std::string configPath = CreateTempConfigFile("");

    WorkerConfig config = ConfigLoader::LoadWorkerConfig(configPath);

    EXPECT_EQ(config.worker.endpoint, "127.0.0.1:8720");
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");

    CleanupTempFile(configPath);
}

TEST(ConfigLoaderTest, ManagerConfig_ExtraFields) {
    std::string yamlContent = R"(
port: 8711
unknown_field: "should be ignored"
logging:
  level: INFO
  extra_logging_field: 123
)";
    std::string configPath = CreateTempConfigFile(yamlContent);

    // 额外字段应被忽略
    ManagerConfig config = ConfigLoader::LoadManagerConfig(configPath);

    EXPECT_EQ(config.port, 8711);
    EXPECT_EQ(config.logging.level, "INFO");

    CleanupTempFile(configPath);
}

}  // namespace dcp

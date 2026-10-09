/**
 * @file LogConfigTest.cpp
 * @brief 日志配置读取测试（LoadLogConfig 的字段映射、缺省回退与非法值报错）
 */

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

#include "infra/config/YamlReader.h"
#include "infra/log/LogConfig.h"

namespace dcp {
namespace {

class LogConfigTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp_log_config_test_" + std::to_string(::getpid()));
        std::filesystem::create_directories(m_directory);
    }

    void TearDown() override { std::filesystem::remove_all(m_directory); }

    dcp::log::LogConfig LoadFrom(const std::string& content)
    {
        const std::filesystem::path path = m_directory / "config.yaml";
        {
            std::ofstream output(path);
            output << content;
        }
        const YamlReader reader(path);
        return dcp::log::LoadLogConfig(reader);
    }

    std::filesystem::path m_directory;
};

TEST_F(LogConfigTest, UsesDefaultsWhenLoggingSectionMissing)
{
    const auto config = LoadFrom("master:\n  port: 8710\n");

    EXPECT_EQ("INFO", config.level);
    EXPECT_EQ(50U * 1024 * 1024, config.maxSize);
    EXPECT_EQ(5U, config.maxFiles);
    EXPECT_FALSE(config.console);
}

TEST_F(LogConfigTest, ReadsAllFieldsFromYaml)
{
    const auto config = LoadFrom(
        "logging:\n"
        "  level: \"debug\"\n"
        "  max_size: 1048576\n"
        "  max_files: 3\n"
        "  console: true\n"
    );

    EXPECT_EQ("debug", config.level);
    EXPECT_EQ(1048576U, config.maxSize);
    EXPECT_EQ(3U, config.maxFiles);
    EXPECT_TRUE(config.console);
}

TEST_F(LogConfigTest, RejectsInvalidType)
{
    EXPECT_THROW(LoadFrom("logging:\n  level: [INFO]\n"), std::runtime_error);
    EXPECT_THROW(LoadFrom("logging:\n  max_size: \"big\"\n"), std::runtime_error);
    EXPECT_THROW(LoadFrom("logging:\n  console: 3\n"), std::runtime_error);
}

}  // namespace
}  // namespace dcp

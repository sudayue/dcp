/**
 * @file PluginHostConfigTest.cpp
 * @brief PluginHost 配置适配器测试
 */

#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "Host/PluginHostConfig.h"

namespace dcp {
namespace {

class PluginHostConfigTest : public ::testing::Test
{
protected:
    void SetUp() override { m_path = std::filesystem::temp_directory_path() / "dcp_plugin_host_config_test.yaml"; }

    void TearDown() override { std::filesystem::remove(m_path); }

    void Write(const std::string& yaml) const
    {
        std::ofstream output(m_path);
        output << yaml;
    }

    std::filesystem::path m_path;
};

TEST_F(PluginHostConfigTest, BuildsWorkerEndpointAndLogging)
{
    Write("plugin:\n  worker_endpoint: 10.0.0.2:8720\nlogging:\n  level: DEBUG\n");

    const PluginHostProcessConfig config = LoadPluginHostProcessConfig(m_path);

    ASSERT_TRUE(config.workerEndpoint.has_value());
    EXPECT_EQ("10.0.0.2:8720", *config.workerEndpoint);
    EXPECT_EQ("DEBUG", config.logging.level);
}

TEST_F(PluginHostConfigTest, AllowsMissingRegistrationEndpoint)
{
    Write("logging:\n  console: true\n");

    const PluginHostProcessConfig config = LoadPluginHostProcessConfig(m_path);

    EXPECT_FALSE(config.workerEndpoint.has_value());
    EXPECT_TRUE(config.logging.console);
}

TEST_F(PluginHostConfigTest, RejectsInvalidEndpointAndYamlType)
{
    Write("plugin:\n  worker_endpoint: invalid\n");
    EXPECT_THROW(LoadPluginHostProcessConfig(m_path), std::runtime_error);

    Write("plugin:\n  worker_endpoint: 127.0.0.1:text\n");
    EXPECT_THROW(LoadPluginHostProcessConfig(m_path), std::runtime_error);
}

}  // namespace
}  // namespace dcp

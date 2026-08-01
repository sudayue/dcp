#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "App/StandaloneApp.h"
#include "App/StandaloneConfig.h"

namespace dcp {
namespace {

TEST(StandaloneConfigTest, BuildsTypedOptionsAndRejectsInvalidPort)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_test.yaml";
    {
        std::ofstream output(path);
        output << "standalone:\n  port: 8080\n";
    }
    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    EXPECT_EQ(8080, config.appOptions.port);
    {
        std::ofstream output(path);
        output << "standalone:\n  port: 70000\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, UsesAppDefaultsWhenFieldsAreMissing)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_defaults_test.yaml";
    {
        std::ofstream output(path);
        output << "{}\n";
    }

    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    const StandaloneApp::Options directOptions;

    EXPECT_EQ(directOptions.port, config.appOptions.port);
    EXPECT_EQ(directOptions.pluginRuntimeDatabasePath, config.appOptions.pluginRuntimeDatabasePath);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, RejectsYamlTypeError)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_type_test.yaml";
    {
        std::ofstream output(path);
        output << "standalone:\n  port: invalid\n";
    }

    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, ServerStartFailureCleansPartiallyStartedComponents)
{
    const auto databasePath = std::filesystem::temp_directory_path() / "dcp_standalone_start_failure.db";
    StandaloneApp::Options options;
    options.port = 70000;
    options.pluginRuntimeDatabasePath = databasePath.string();
    StandaloneApp app(options);

    EXPECT_FALSE(app.Start());
    app.Stop();
    app.Stop();

    std::filesystem::remove(databasePath);
}

}  // namespace
}  // namespace dcp

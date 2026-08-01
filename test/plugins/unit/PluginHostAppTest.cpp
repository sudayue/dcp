/**
 * @file PluginHostAppTest.cpp
 * @brief PluginHostApp 生命周期单元测试
 */

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "plugins/Host/App/PluginHostApp.h"

namespace dcp {
namespace {

TEST(PluginHostAppTest, StartFailsWithInvalidPluginDir)
{
    PluginHostAppOptions options;
    options.listenEndpoint = "127.0.0.1:0";
    options.pluginDir = "/nonexistent/plugin/dir";
    options.pluginDbPath = "/nonexistent/plugin.db";

    PluginHostApp app(options);
    EXPECT_FALSE(app.Start());
}

TEST(PluginHostAppTest, StopWithoutStartIsSafe)
{
    PluginHostAppOptions options;
    options.listenEndpoint = "127.0.0.1:0";
    options.pluginDir = "/nonexistent";
    options.pluginDbPath = "/nonexistent/plugin.db";

    PluginHostApp app(options);
    app.Stop();
    app.Stop();
    SUCCEED();
}

}  // namespace
}  // namespace dcp

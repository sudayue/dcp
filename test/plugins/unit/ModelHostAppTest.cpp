/**
 * @file ModelHostAppTest.cpp
 * @brief ModelHostApp 生命周期单元测试
 */

#include <filesystem>
#include <string>

#include <gtest/gtest.h>

#include "plugins/Model/App/ModelHostApp.h"

namespace dcp {
namespace {

TEST(ModelHostAppTest, StartFailsWithInvalidModelDir)
{
    ModelHostAppOptions options;
    options.modelDir = "/nonexistent/model/dir";
    options.listenEndpoint = "127.0.0.1:0";

    ModelHostApp app(options);
    EXPECT_FALSE(app.Start());
}

TEST(ModelHostAppTest, StopWithoutStartIsSafe)
{
    ModelHostAppOptions options;
    options.modelDir = "/nonexistent";
    options.listenEndpoint = "127.0.0.1:0";

    ModelHostApp app(options);
    app.Stop();
    app.Stop();
    SUCCEED();
}

}  // namespace
}  // namespace dcp

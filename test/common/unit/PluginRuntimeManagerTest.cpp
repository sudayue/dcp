#include <gtest/gtest.h>

#include <cstdlib>
#include <string>

#include "plugin/PluginRuntimeManager.h"

namespace dcp {
namespace {

std::string GetPluginPackageDir() {
    const char* dir = std::getenv("DCP_TEST_PLUGIN_PACKAGE_DIR");
    return dir != nullptr ? dir : "";
}

}  // namespace

TEST(PluginRuntimeManagerTest, CanLoadBellhopPluginPackage) {
    PluginRuntimeManager manager;
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));
    EXPECT_TRUE(manager.HasAlgorithm("bellhop-tl"));
    EXPECT_FALSE(manager.ListAlgorithms().empty());
    manager.StopAll();
}

TEST(PluginRuntimeManagerTest, ExecuteReturnsBusinessErrorOnInvalidPayload) {
    PluginRuntimeManager manager;
    ASSERT_TRUE(manager.LoadFromDirectory(GetPluginPackageDir()));

    PluginExecutionResult result;
    ASSERT_TRUE(manager.Execute("bellhop-tl", "job-invalid", "{}", &result));
    EXPECT_NE(result.code, 0);
    EXPECT_FALSE(result.message.empty());

    manager.StopAll();
}

}  // namespace dcp

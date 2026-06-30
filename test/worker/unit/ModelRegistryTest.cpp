/**
 * @file ModelRegistryTest.cpp
 * @brief ModelRegistry 单元测试
 *
 * 重点覆盖层 1：同 pluginId 重复注册的幂等 / 崩溃恢复覆盖语义。
 */

#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "ModelRegistry.h"

namespace dcp {
namespace {

TEST(ModelRegistryTest, RegisterNewPluginSucceeds) {
    ModelRegistry reg;
    EXPECT_TRUE(reg.Register("pid-a", 9001, {"func-a"}));
    EXPECT_EQ(1u, reg.Count());
    ASSERT_TRUE(reg.FindPort("pid-a").has_value());
    EXPECT_EQ(9001, *reg.FindPort("pid-a"));
}

// 同 pluginId 同 port：幂等重复注册
TEST(ModelRegistryTest, ReRegisterSamePortIsIdempotent) {
    ModelRegistry reg;
    ASSERT_TRUE(reg.Register("pid-a", 9001, {"func-a"}));
    EXPECT_TRUE(reg.Register("pid-a", 9001, {"func-a"}));
    EXPECT_EQ(1u, reg.Count());
    EXPECT_EQ(9001, *reg.FindPort("pid-a"));
}

// 同 pluginId 不同 port：崩溃后重启换端口，覆盖路由与 function 索引
TEST(ModelRegistryTest, ReRegisterDifferentPortOverwritesRoute) {
    ModelRegistry reg;
    ASSERT_TRUE(reg.Register("pid-a", 9001, {"func-a", "func-b"}));
    // 崩溃后用新端口重启，functions 变化
    EXPECT_TRUE(reg.Register("pid-a", 9002, {"func-a", "func-c"}));
    EXPECT_EQ(1u, reg.Count());
    EXPECT_EQ(9002, *reg.FindPort("pid-a"));

    // 旧 func-b 索引应被清除，新 func-c 已建立，func-a 仍指向 pid-a
    ASSERT_TRUE(reg.FindModelByFunction("func-a").has_value());
    EXPECT_EQ("pid-a", *reg.FindModelByFunction("func-a"));
    EXPECT_FALSE(reg.FindModelByFunction("func-b").has_value());
    ASSERT_TRUE(reg.FindModelByFunction("func-c").has_value());
    EXPECT_EQ("pid-a", *reg.FindModelByFunction("func-c"));
}

TEST(ModelRegistryTest, UnregisterRemovesRouteAndFunctions) {
    ModelRegistry reg;
    ASSERT_TRUE(reg.Register("pid-a", 9001, {"func-a"}));
    EXPECT_TRUE(reg.Unregister("pid-a"));
    EXPECT_FALSE(reg.FindPort("pid-a").has_value());
    EXPECT_FALSE(reg.FindModelByFunction("func-a").has_value());
    EXPECT_FALSE(reg.Unregister("pid-a"));  // 重复注销返回 false
}

}  // namespace
}  // namespace dcp

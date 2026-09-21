/** @brief 插件执行容量与输入结果约束的独立核心测试 */
#include <gtest/gtest.h>

#include <stdexcept>

#include "plugins/Core/PluginExecutionState.h"

namespace dcp::plugin {
namespace {
TEST(PluginExecutionStateTest, FaultDoesNotReleaseRunningSlot)
{
    PluginExecutionLimits limits;
    limits.maxRunning = 1;
    limits.maxQueued = 1;
    PluginExecutionState state(limits);
    ASSERT_TRUE(state.Queue());
    ASSERT_TRUE(state.Start());
    ASSERT_TRUE(state.Queue());
    EXPECT_FALSE(state.CanRun());
    EXPECT_FALSE(state.Queue());
    state.Fault();
    EXPECT_FALSE(state.Start());
    EXPECT_EQ(0U, state.WaitingCount());
    EXPECT_EQ(1U, state.RunningCount());
    EXPECT_FALSE(state.IsDrained());
    EXPECT_FALSE(state.Queue());
    state.Stop();
    state.MarkStopped();
    EXPECT_EQ(PluginRuntimeState::kStopping, state.State());
    state.Finish();
    EXPECT_TRUE(state.IsDrained());
    state.MarkStopped();
    EXPECT_EQ(PluginRuntimeState::kStopped, state.State());
}

TEST(PluginExecutionStateTest, InputAndResultLimits)
{
    PluginExecutionLimits limits;
    limits.maxPayloadBytes = 2;
    limits.maxResultBytes = 2;
    PluginExecutionState state(limits);
    EXPECT_FALSE(state.ValidateInput("{}"));
    EXPECT_TRUE(state.ValidateInput("[]"));
    EXPECT_TRUE(state.ValidateInput("{ }"));
    EXPECT_TRUE(state.ValidateInput(""));
    PluginExecuteResult result;
    result.success = true;
    result.resultJson = "{}";
    EXPECT_TRUE(state.MapResult(result).IsSucceeded());
    result.resultJson = "[]";
    EXPECT_FALSE(state.MapResult(result).IsSucceeded());
    result.resultJson = "{ }";
    EXPECT_FALSE(state.MapResult(result).IsSucceeded());
    result.success = false;
    result.errorMessage = "执行失败";
    EXPECT_EQ("执行失败", state.MapResult(result).Message());
}

TEST(PluginExecutionStateTest, ZeroMaxRunningIsRejectedAtNormalization)
{
    // “0 = 继承插件包声明”只在进程配置层成立；归一化层必须显式拒绝，
    // 不得静默改成 1 而掩盖“配置与插件包都未声明正值”的错误
    PluginExecutionLimits limits;
    limits.maxRunning = 0;
    EXPECT_THROW(PluginExecutionState state(limits), std::invalid_argument);

    // 正值正常构造；1 是最小合法值（串行）
    limits.maxRunning = 1;
    EXPECT_NO_THROW(PluginExecutionState state(limits));
}

TEST(PluginExecutionStateTest, ZeroQueueAllowsImmediateExecution)
{
    PluginExecutionLimits limits;
    limits.maxQueued = 0;
    PluginExecutionState state(limits);
    ASSERT_TRUE(state.Queue());
    ASSERT_TRUE(state.Start());
    EXPECT_FALSE(state.Queue());
    state.Finish();
    EXPECT_TRUE(state.Queue());
    EXPECT_TRUE(state.Start());
}
}  // namespace
}  // namespace dcp::plugin

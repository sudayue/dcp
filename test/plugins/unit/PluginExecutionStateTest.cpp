/** @brief 插件执行容量与输入结果约束的独立核心测试 */
#include <gtest/gtest.h>

#include <stdexcept>
#include <string>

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
    EXPECT_EQ("[]", state.MapResult(result).ResultJson());
    result.resultJson = "{ }";
    EXPECT_FALSE(state.MapResult(result).IsSucceeded());
    result.resultJson.clear();
    const auto emptyResult = state.MapResult(result);
    EXPECT_TRUE(emptyResult.IsSucceeded());
    EXPECT_TRUE(emptyResult.ResultJson().empty());
    result.resultJson = "x";
    EXPECT_EQ("x", state.MapResult(result).ResultJson());
    result.success = false;
    result.errorMessage = "执行失败";
    EXPECT_EQ("执行失败", state.MapResult(result).Message());
}

TEST(PluginExecutionStateTest, FailureCarriesValidResultButDropsInvalidOrOversized)
{
    PluginExecutionLimits limits;
    limits.maxResultBytes = 64;
    PluginExecutionState state(limits);

    // 失败但结果为合法 JSON object 且在尺寸内 → 透传失败结果
    PluginExecuteResult withResult;
    withResult.success = false;
    withResult.errorMessage = "算法返回错误码 3";
    withResult.resultJson = R"({"converged":false})";
    const auto carried = state.MapResult(withResult);
    EXPECT_FALSE(carried.IsSucceeded());
    EXPECT_EQ("算法返回错误码 3", carried.Message());
    EXPECT_EQ(R"({"converged":false})", carried.ResultJson());

    // 失败但结果非法（非 object）→ 只带 message，不带结果
    PluginExecuteResult invalidResult;
    invalidResult.success = false;
    invalidResult.errorMessage = "boom";
    invalidResult.resultJson = "not-json";
    EXPECT_TRUE(state.MapResult(invalidResult).ResultJson().empty());

    // 失败且结果超尺寸 → 只带 message
    PluginExecuteResult oversized;
    oversized.success = false;
    oversized.errorMessage = "boom";
    oversized.resultJson = std::string(limits.maxResultBytes + 1, 'x');
    EXPECT_TRUE(state.MapResult(oversized).ResultJson().empty());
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

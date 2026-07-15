/**
 * @file RpcJobExecutorTest.cpp
 * @brief RpcJobExecutor 接口契约和边界测试
 */

#include <gtest/gtest.h>

#include "Executor/RpcJobExecutor.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

TEST(RpcJobExecutorTest, ListAlgorithmsReturnsEmpty)
{
    RpcJobExecutor executor([]() -> brpc::Channel* { return nullptr; });
    EXPECT_TRUE(executor.ListAlgorithms().empty());
}

TEST(RpcJobExecutorTest, ExecuteWithNullChannelReturnsFalse)
{
    RpcJobExecutor executor([]() -> brpc::Channel* { return nullptr; });

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_algorithm("test");
    req.set_request_id("job-1");
    req.set_plugin_id("plugin-1");
    dcp::plugin::v1::PluginExecuteResponse resp;

    EXPECT_FALSE(executor.Execute(&req, &resp));
}

TEST(RpcJobExecutorTest, ExecuteWithoutRouteTargetReturnsMissingParameter)
{
    RpcJobExecutor executor([]() -> brpc::Channel* { return nullptr; });

    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_algorithm("test");
    request.set_request_id("job-without-route");
    dcp::plugin::v1::PluginExecuteResponse response;

    EXPECT_FALSE(executor.Execute(&request, &response));
    EXPECT_EQ(response.code(), kPluginErrorMissingParam);
    EXPECT_EQ(response.message(), "缺少插件路由目标");
}

TEST(RpcJobExecutorTest, CustomMaxRetriesStored)
{
    // Verify construction with custom retries doesn't crash
    RpcJobExecutor executor1([]() -> brpc::Channel* { return nullptr; }, 5);
    EXPECT_TRUE(executor1.ListAlgorithms().empty());

    RpcJobExecutor executor2([]() -> brpc::Channel* { return nullptr; });
    EXPECT_TRUE(executor2.ListAlgorithms().empty());
}

}  // namespace
}  // namespace dcp

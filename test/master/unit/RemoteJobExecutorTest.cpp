/**
 * @file RemoteJobExecutorTest.cpp
 * @brief RemoteJobExecutor 接口契约和边界测试
 */

#include <gtest/gtest.h>

#include "Scheduler/RemoteJobExecutor.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

std::optional<RemoteWorkerTarget> SelectNoWorker(const std::string&, const std::vector<std::string>&)
{
    return std::nullopt;
}

TEST(RemoteJobExecutorTest, ListAlgorithmsReturnsEmpty)
{
    RemoteJobExecutor executor(SelectNoWorker);
    EXPECT_TRUE(executor.ListAlgorithms().empty());
}

TEST(RemoteJobExecutorTest, ExecuteWithNullChannelReturnsFalse)
{
    RemoteJobExecutor executor(SelectNoWorker);

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_algorithm("test");
    req.set_request_id("job-1");
    req.set_plugin_id("plugin-1");
    dcp::plugin::v1::PluginExecuteResponse resp;

    EXPECT_FALSE(executor.Execute(&req, &resp));
}

TEST(RemoteJobExecutorTest, ExecuteWithoutRouteTargetReturnsMissingParameter)
{
    RemoteJobExecutor executor(SelectNoWorker);

    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_algorithm("test");
    request.set_request_id("job-without-route");
    dcp::plugin::v1::PluginExecuteResponse response;

    EXPECT_FALSE(executor.Execute(&request, &response));
    EXPECT_EQ(response.code(), kPluginErrorMissingParam);
    EXPECT_EQ(response.message(), "缺少插件路由目标");
}

TEST(RemoteJobExecutorTest, CustomMaxRetriesStored)
{
    // Verify construction with custom retries doesn't crash
    RemoteJobExecutor executor1(SelectNoWorker, {}, 5);
    EXPECT_TRUE(executor1.ListAlgorithms().empty());

    RemoteJobExecutor executor2(SelectNoWorker);
    EXPECT_TRUE(executor2.ListAlgorithms().empty());
}

}  // namespace
}  // namespace dcp

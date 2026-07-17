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
    EXPECT_EQ(response.message(), "执行端口只接受 plugin_id 路由");
}

TEST(RemoteJobExecutorTest, ExecuteByModelIdIsRejectedBeforeWorkerSelection)
{
    RemoteJobExecutor executor(SelectNoWorker, 5);
    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_id(7);
    dcp::plugin::v1::PluginExecuteResponse response;

    EXPECT_FALSE(executor.Execute(&request, &response));
    EXPECT_EQ(response.code(), kPluginErrorMissingParam);
}

}  // namespace
}  // namespace dcp

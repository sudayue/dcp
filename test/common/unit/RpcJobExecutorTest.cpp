/**
 * @file RpcJobExecutorTest.cpp
 * @brief RpcJobExecutor 接口契约和边界测试
 */

#include <gtest/gtest.h>

#include "executor/RpcJobExecutor.h"
#include "plugin_runtime.pb.h"

namespace dcp {
namespace {

TEST(RpcJobExecutorTest, HasAlgorithmAlwaysReturnsTrue) {
    RpcJobExecutor executor([](const std::string&) -> brpc::Channel* { return nullptr; });
    EXPECT_TRUE(executor.HasAlgorithm("any-algorithm"));
    EXPECT_TRUE(executor.HasAlgorithm(""));
}

TEST(RpcJobExecutorTest, ListAlgorithmsReturnsEmpty) {
    RpcJobExecutor executor([](const std::string&) -> brpc::Channel* { return nullptr; });
    EXPECT_TRUE(executor.ListAlgorithms().empty());
}

TEST(RpcJobExecutorTest, ExecuteWithNullChannelReturnsFalse) {
    RpcJobExecutor executor([](const std::string&) -> brpc::Channel* { return nullptr; });

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_algorithm("test");
    req.set_request_id("job-1");
    dcp::plugin::v1::PluginExecuteResponse resp;

    EXPECT_FALSE(executor.Execute(&req, &resp));
}

TEST(RpcJobExecutorTest, ExecuteWithTypeMismatchReturnsFalse) {
    RpcJobExecutor executor([](const std::string&) -> brpc::Channel* { return nullptr; });

    // 使用非 PluginExecuteRequest 类型
    dcp::plugin::v1::PluginHandshakeRequest wrongReq;
    dcp::plugin::v1::PluginExecuteResponse resp;

    EXPECT_FALSE(executor.Execute(&wrongReq, &resp));
}

TEST(RpcJobExecutorTest, CustomMaxRetriesStored) {
    RpcJobExecutor executor1([](const std::string&) -> brpc::Channel* { return nullptr; }, 5);
    // Verify construction with custom retries doesn't crash
    EXPECT_TRUE(executor1.HasAlgorithm("test"));

    RpcJobExecutor executor2([](const std::string&) -> brpc::Channel* { return nullptr; });
    EXPECT_TRUE(executor2.HasAlgorithm("test"));
}

}  // namespace
}  // namespace dcp

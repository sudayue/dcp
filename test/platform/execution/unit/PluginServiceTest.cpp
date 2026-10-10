#include "support/ExecutionResultTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
/**
 * @file PluginServiceTest.cpp
 * @brief Plugin 目录业务入口测试
 */

#include <atomic>
#include <chrono>
#include <future>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginService.h"
#include "support/AsyncExecution.h"
#include "support/PluginTestServer.h"

namespace dcp {
namespace {

using execution_contract::ExecutionCode;

node_execution::TimePoint Deadline()
{
    return node_execution::TimePoint::clock::now() + std::chrono::seconds(2);
}
node_execution::PluginTarget Target(const std::string& instanceId, const std::string& endpoint)
{
    return {instanceId, endpoint, test::TestDescriptor()};
}

node_execution::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint)
{
    node_execution::RegisterPluginCommand command;
    command.descriptor = test::TestDescriptor();
    command.instanceName = "测试实例";
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

TEST(PluginServiceTest, ExecutionKeepsDirectoryAndCallbacksAccessible)
{
    PluginDirectory directory;
    execution_contract::ExecutionDone pending;
    PluginServiceOptions options;
    std::size_t callbackCount = 0;
    options.removedCallback = [&](const node_execution::PluginRemoved&) {
        EXPECT_EQ(0U, directory.Count());
        ++callbackCount;
    };
    PluginService service(
        options, directory,
        [&](node_execution::PluginTarget, execution_contract::BoundExecution, node_execution::TimePoint,
            execution_contract::ExecutionDone done) { pending = std::move(done); }
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );
    auto calculation =
        test::StartExecute(service, Target("instance-a", "127.0.0.1:9001"), test::TestInvocation(), Deadline());
    ASSERT_TRUE(pending);
    EXPECT_EQ(std::future_status::timeout, calculation.wait_for(std::chrono::milliseconds(0)));
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1));
    EXPECT_TRUE(service.Touch({"127.0.0.1:9001", "instance-a"}));
    EXPECT_TRUE(service.Remove({"127.0.0.1:9001", "instance-a"}, node_execution::PluginRemovalReason::kRuntimeReplaced)
    );
    pending(test::Succeeded("{}"));
    pending(test::Succeeded("重复通知"));
    pending = {};
    EXPECT_TRUE(calculation.get().IsSucceeded());
    EXPECT_EQ(1U, callbackCount);
}

TEST(PluginServiceTest, LifecycleIsIdempotent)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    EXPECT_EQ(PluginServiceState::kCreated, service.GetState());
    EXPECT_TRUE(service.Start());
    EXPECT_TRUE(service.Start());
    service.Stop();
    service.Stop();
    EXPECT_EQ(PluginServiceState::kStopped, service.GetState());
}

TEST(PluginServiceTest, VerifiedRuntimeIsSelectableAndReported)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );

    const auto target = service.ReserveTarget(test::TestSelection(), 1, 1);
    if (!target) {
        FAIL() << "已登记实例没有可执行目标";
        return;
    }
    EXPECT_EQ("instance-a", target->Target().instanceId);
    EXPECT_EQ(1U, service.CaptureProjection().plugins.size());
}

TEST(PluginServiceTest, ReplaceAndRemoveEmitChangeCallbacks)
{
    PluginDirectory directory;
    PluginClient client;
    std::vector<node_execution::PluginRemoved> removed;
    int changed = 0;
    PluginServiceOptions options;
    options.removedCallback = [&removed](const node_execution::PluginRemoved& event) { removed.push_back(event); };
    options.pluginsChangedCallback = [&changed]() { ++changed; };
    PluginService service(
        options, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(service
                    .Remove({"127.0.0.1:9001", "instance-new"}, node_execution::PluginRemovalReason::kRuntimeReplaced)
                    .has_value());

    ASSERT_EQ(2U, removed.size());
    EXPECT_EQ("instance-old", removed.front().instance.instanceId);
    EXPECT_EQ(3, changed);
}

TEST(PluginServiceTest, StaleTouchAndRemovalCannotAffectReplacement)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-old", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-new", "127.0.0.1:9001"))).IsSuccess()
    );

    EXPECT_FALSE(service.Touch({"127.0.0.1:9001", "instance-old"}));
    EXPECT_FALSE(
        service
            .Remove({"127.0.0.1:9001", "instance-old"}, node_execution::PluginRemovalReason::kCalculateTransportFailed)
            .has_value()
    );
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1).has_value());
}

TEST(PluginServiceTest, CalculateTimeoutKeepsInstanceSelectable)
{
    PluginDirectory directory;
    PluginClientOptions clientOptions;
    clientOptions.rpcTimeoutMs = 50;
    PluginClient client(clientOptions);
    PluginService service(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    test::PluginTestServer runtime;
    runtime.delayMs = 300;
    ASSERT_TRUE(runtime.Start());
    ASSERT_TRUE(service.ReplaceVerified(test::EnabledRegistration(MakeCommand(runtime.instanceId, runtime.Endpoint())))
                    .IsSuccess());

    const auto result =
        test::Execute(service, Target(runtime.instanceId, runtime.Endpoint()), test::TestInvocation(), Deadline());
    EXPECT_EQ(ExecutionCode::kTimeout, result.Code());
    // 超时不应摘除实例：慢负载场景下实例保持可选，故障收敛交给心跳过期
    EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1).has_value());
    EXPECT_EQ(1U, service.PluginCount());
    runtime.Stop();
}

TEST(PluginServiceTest, RpcErrorClassificationPreservesHealthyDirectoryAndTaskStatus)
{
    test::PluginTestServer runtime;
    ASSERT_TRUE(runtime.Start());
    PluginDirectory directory;
    PluginClient client;
    PluginService service(
        {}, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    NodeExecutionService tasks({}, service);
    ASSERT_TRUE(tasks.Start());
    ASSERT_TRUE(service.ReplaceVerified(test::EnabledRegistration(MakeCommand(runtime.instanceId, runtime.Endpoint())))
                    .IsSuccess());
    for (const auto& [errorCode, expected] : std::vector<std::pair<int, ExecutionCode>>{
             {brpc::ELIMIT, ExecutionCode::kUnavailable},
             {brpc::EOVERCROWDED, ExecutionCode::kUnavailable},
             {brpc::EINTERNAL, ExecutionCode::kInternal},
             {brpc::EREQUEST, ExecutionCode::kInvalidArgument}
         }) {
        runtime.rpcError = errorCode;
        const auto result = test::Execute(tasks, test::TestInvocation(), Deadline());
        EXPECT_EQ(expected, result.Code());
        EXPECT_TRUE(service.ReserveTarget(test::TestSelection(), 1, 1).has_value());
    }
    runtime.rpcError = brpc::EEOF;
    EXPECT_EQ(ExecutionCode::kUnavailable, test::Execute(tasks, test::TestInvocation(), Deadline()).Code());
    EXPECT_FALSE(service.ReserveTarget(test::TestSelection(), 1, 1).has_value());
    tasks.Stop();
    runtime.Stop();
}

TEST(PluginServiceTest, HeartbeatExpiryLoopRemovesAndNotifies)
{
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = std::chrono::milliseconds(20);
    PluginDirectory directory(directoryOptions);
    PluginClient client;
    std::atomic<int> removed{0};
    PluginServiceOptions options;
    options.expirySweepInterval = std::chrono::milliseconds(5);
    options.removedCallback = [&removed](const node_execution::PluginRemoved& event) {
        if (event.reason == node_execution::PluginRemovalReason::kHeartbeatTimeout) {
            removed.fetch_add(1, std::memory_order_relaxed);
        }
    };
    PluginService service(
        options, directory,
        [&](node_execution::PluginTarget target, execution_contract::BoundExecution invocation,
            node_execution::TimePoint deadline, execution_contract::ExecutionDone done) {
            client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    );
    ASSERT_TRUE(
        service.ReplaceVerified(test::EnabledRegistration(MakeCommand("instance-a", "127.0.0.1:9001"))).IsSuccess()
    );
    ASSERT_TRUE(service.Start());
    for (int attempt = 0; attempt < 100 && removed.load(std::memory_order_relaxed) == 0; ++attempt) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    service.Stop();
    EXPECT_EQ(1, removed.load(std::memory_order_relaxed));
    EXPECT_EQ(0U, service.PluginCount());
}

}  // namespace
}  // namespace dcp

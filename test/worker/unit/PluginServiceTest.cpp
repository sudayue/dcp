/**
 * @file PluginServiceTest.cpp
 * @brief Plugin v2 目录业务入口测试
 */

#include <atomic>
#include <future>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/errno.pb.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "plugin_runtime_v2.pb.h"
#include "Task/TaskService.h"

namespace dcp {
namespace {

using execution_contract::ExecutionCode;

execution_contract::RouteKey Route(std::string_view value)
{
    return *execution_contract::RouteKey::Parse(value);
}

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint)
{
    worker::RegisterPluginCommand command;
    command.identity = {{PluginType::kHost, "", 1001}, "测试 Host"};
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    return command;
}

/// Calculate 人为延迟的假插件运行时，用于验证超时路径不摘除实例
class DelayedRuntime final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->mutable_plugin()->set_type(dcp::common::v2::Plugin::HOST);
        response->set_instance_id("delayed-instance");
    }

    void Calculate(google::protobuf::RpcController* controller, const dcp::plugin::v2::PluginCalculateRequest* request,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        if (errorCode != 0) {
            static_cast<brpc::Controller*>(controller)->SetFailed(errorCode, "注入 RPC 错误");
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        response->set_success(true);
        response->set_data(request->data());
    }

    bool Start()
    {
        return m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    int errorCode = 0;

private:
    brpc::Server m_server;
};

TEST(PluginServiceTest, ExecutionKeepsDirectoryAndCallbacksAccessible)
{
    PluginDirectory directory;
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    PluginServiceOptions options;
    std::size_t callbackCount = 0;
    options.removedCallback = [&](const worker::PluginRemoved&) {
        EXPECT_EQ(0U, directory.Count());
        ++callbackCount;
    };
    PluginService service(options, directory, [&](const worker::PluginTarget&, std::string_view) {
        entered.set_value();
        released.wait();
        return execution_contract::ExecutionOutcome::Succeeded("{}");
    });
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9001")).IsSuccess());
    auto calculation =
        std::async(std::launch::async, [&] { return service.Calculate({"instance-a", "127.0.0.1:9001"}, "{}"); });
    const auto enteredStatus = entered.get_future().wait_for(std::chrono::seconds(2));
    if (enteredStatus != std::future_status::ready) {
        release.set_value();
        FAIL() << "计算未进入执行端口";
    }
    auto query = std::async(std::launch::async, [&] {
        EXPECT_TRUE(service.Select(Route("host/1001")));
        EXPECT_TRUE(service.Touch({"127.0.0.1:9001", "instance-a"}));
        EXPECT_TRUE(service.Remove({"127.0.0.1:9001", "instance-a"}, worker::PluginRemovalReason::kRuntimeReplaced));
    });
    const auto queryStatus = query.wait_for(std::chrono::seconds(2));
    release.set_value();
    EXPECT_EQ(std::future_status::ready, queryStatus);
    query.get();
    EXPECT_TRUE(calculation.get().IsSucceeded());
    EXPECT_EQ(1U, callbackCount);
}

TEST(PluginServiceTest, LifecycleIsIdempotent)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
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
    PluginService service({}, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9001")).IsSuccess());

    const auto target = service.Select(Route("host/1001"));
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ("instance-a", target->instanceId);
    EXPECT_EQ(1U, service.CaptureProjection().plugins.size());
}

TEST(PluginServiceTest, ReplaceAndRemoveEmitChangeCallbacks)
{
    PluginDirectory directory;
    PluginClient client;
    std::vector<worker::PluginRemoved> removed;
    int changed = 0;
    PluginServiceOptions options;
    options.removedCallback = [&removed](const worker::PluginRemoved& event) { removed.push_back(event); };
    options.pluginsChangedCallback = [&changed]() { ++changed; };
    PluginService service(options, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(
        service.Remove({"127.0.0.1:9001", "instance-new"}, worker::PluginRemovalReason::kRuntimeReplaced).has_value());

    ASSERT_EQ(2U, removed.size());
    EXPECT_EQ("instance-old", removed.front().instance.instanceId);
    EXPECT_EQ(3, changed);
}

TEST(PluginServiceTest, StaleTouchAndRemovalCannotAffectReplacement)
{
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-old", "127.0.0.1:9001")).IsSuccess());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-new", "127.0.0.1:9001")).IsSuccess());

    EXPECT_FALSE(service.Touch({"127.0.0.1:9001", "instance-old"}));
    EXPECT_FALSE(
        service.Remove({"127.0.0.1:9001", "instance-old"}, worker::PluginRemovalReason::kCalculateTransportFailed)
            .has_value());
    EXPECT_TRUE(service.Select(Route("host/1001")).has_value());
}

TEST(PluginServiceTest, CalculateTimeoutKeepsInstanceSelectable)
{
    PluginDirectory directory;
    PluginClientOptions clientOptions;
    clientOptions.rpcTimeoutMs = 50;
    PluginClient client(clientOptions);
    PluginService service({}, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    DelayedRuntime runtime;
    ASSERT_TRUE(runtime.Start());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", runtime.Endpoint())).IsSuccess());

    const auto result = service.Calculate({"instance-a", runtime.Endpoint()}, "{}");
    EXPECT_EQ(ExecutionCode::kTimeout, result.Code());
    // 超时不应摘除实例：慢负载场景下实例保持可选，故障收敛交给心跳过期
    EXPECT_TRUE(service.Select(Route("host/1001")).has_value());
    EXPECT_EQ(1U, service.PluginCount());
    runtime.Stop();
}

TEST(PluginServiceTest, RpcErrorClassificationPreservesHealthyDirectoryAndTaskStatus)
{
    DelayedRuntime runtime;
    ASSERT_TRUE(runtime.Start());
    PluginDirectory directory;
    PluginClient client;
    PluginService service({}, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    TaskService tasks({}, service);
    ASSERT_TRUE(tasks.Start());
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", runtime.Endpoint())).IsSuccess());
    for (const int errorCode : {brpc::ELIMIT, brpc::EOVERCROWDED, brpc::EINTERNAL, brpc::EREQUEST}) {
        runtime.errorCode = errorCode;
        const auto result = tasks.Calculate({Route("host/1001"), "{}"});
        const auto expected = errorCode == brpc::ELIMIT || errorCode == brpc::EOVERCROWDED
                                  ? ExecutionCode::kUnavailable
                                  : ExecutionCode::kExecutionFailed;
        EXPECT_EQ(expected, result.Code());
        EXPECT_TRUE(service.Select(Route("host/1001")).has_value());
    }
    runtime.errorCode = brpc::EEOF;
    EXPECT_EQ(ExecutionCode::kUnavailable, tasks.Calculate({Route("host/1001"), "{}"}).Code());
    EXPECT_FALSE(service.Select(Route("host/1001")).has_value());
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
    options.removedCallback = [&removed](const worker::PluginRemoved& event) {
        if (event.reason == worker::PluginRemovalReason::kHeartbeatTimeout) {
            removed.fetch_add(1, std::memory_order_relaxed);
        }
    };
    PluginService service(options, directory, [&](const worker::PluginTarget& target, std::string_view payload) {
        return client.Calculate(target, payload);
    });
    ASSERT_TRUE(service.ReplaceVerified(MakeCommand("instance-a", "127.0.0.1:9001")).IsSuccess());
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

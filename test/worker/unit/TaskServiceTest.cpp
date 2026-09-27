/**
 * @file TaskServiceTest.cpp
 * @brief Worker 同步计算与容量门禁测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "plugin_runtime_v2.pb.h"
#include "../../support/AsyncExecution.h"

namespace dcp {
namespace {

class FakePluginRuntime final : public dcp::plugin::v2::PluginRuntimeV2Service
{
public:
    void Probe(google::protobuf::RpcController*, const dcp::plugin::v2::ProbeRequest*,
               dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id("plugin-instance");
        response->mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
        response->mutable_plugin()->set_subtype("acoustic");
        response->mutable_plugin()->set_id(12);
        response->mutable_plugin()->set_name("Bellhop 声场模型");
    }

    void Calculate(google::protobuf::RpcController*, const dcp::plugin::v2::PluginCalculateRequest* request,
                   dcp::plugin::v2::PluginCalculateResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_entered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blocked; });
        }
        response->set_success(m_success);
        response->set_error_code(m_success ? dcp::plugin::v2::PluginCalculateResponse::UNSPECIFIED
                                           : dcp::plugin::v2::PluginCalculateResponse::EXECUTION_FAILED);
        response->set_data(request->data());
        response->set_message(m_success ? "计算成功" : "插件拒绝");
    }

    bool Start()
    {
        if (m_server.AddService(this, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        return m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        Release();
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    void Block()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = true;
        m_entered = false;
    }

    bool WaitEntered()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        return m_condition.wait_for(lock, std::chrono::seconds(1), [this]() { return m_entered; });
    }

    void Release()
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_blocked = false;
        }
        m_condition.notify_all();
    }

    bool m_success = true;

private:
    brpc::Server m_server;
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
    bool m_entered = false;
};

class TaskServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_TRUE(m_runtime.Start());
        worker::RegisterPluginCommand command;
        command.identity = {{PluginType::kModel, "acoustic", 12}, "Bellhop 声场模型"};
        command.instanceId = "plugin-instance";
        command.rpcEndpoint = m_runtime.Endpoint();
        ASSERT_TRUE(m_directory.ReplaceVerified(command).IsSuccess());
        m_taskService = std::make_unique<TaskService>(TaskServiceOptions{1}, m_pluginService);
        ASSERT_TRUE(m_taskService->Start());
    }

    void TearDown() override
    {
        m_runtime.Release();
        m_taskService.reset();
        m_runtime.Stop();
    }

    FakePluginRuntime m_runtime;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_pluginService{
        {}, m_directory, [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
            m_client.CalculateAsync(std::move(target), std::move(payload), std::move(done));
        }};
    std::unique_ptr<TaskService> m_taskService;
};

execution_contract::ExecutionCommand Command(std::string_view routeKey, std::string payloadJson)
{
    return {*execution_contract::RouteKey::Parse(routeKey), std::move(payloadJson)};
}

TEST_F(TaskServiceTest, CalculatesThroughSelectedPlugin)
{
    const auto result = test::Calculate(*m_taskService, Command("model/acoustic/12", R"({"input":1})"));
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"input":1})", result.ResultJson());
}

TEST_F(TaskServiceTest, RejectsInvalidInputAndMissingRoute)
{
    EXPECT_EQ(execution_contract::ExecutionCode::kInvalidArgument,
              test::Calculate(*m_taskService, Command("model/acoustic/12", "[]")).Code());
    EXPECT_EQ(execution_contract::ExecutionCode::kNotFound,
              test::Calculate(*m_taskService, Command("model/acoustic/99", "{}")).Code());
}

TEST_F(TaskServiceTest, MapsPluginBusinessRejection)
{
    m_runtime.m_success = false;
    const auto result = test::Calculate(*m_taskService, Command("model/acoustic/12", "{}"));
    EXPECT_EQ(execution_contract::ExecutionCode::kExecutionFailed, result.Code());
}

TEST_F(TaskServiceTest, CapacityGateRejectsConcurrentCalculate)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Calculate(*m_taskService, Command("model/acoustic/12", "{}")); });
    ASSERT_TRUE(m_runtime.WaitEntered());

    const auto second = test::Calculate(*m_taskService, Command("model/acoustic/12", "{}"));
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, second.Code());
    EXPECT_EQ("Worker 并发容量已满", second.Message());
    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(TaskServiceTest, AcquiresPermitBeforeParsingPayload)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Calculate(*m_taskService, Command("model/acoustic/12", "{}")); });
    ASSERT_TRUE(m_runtime.WaitEntered());

    // Permit 已耗尽：即使 payload 超大且非法，也必须是容量拒绝而不是解析结果，
    // 证明计算槽限流覆盖 DOM 解析阶段（解析发生在取 Permit 之后）
    const std::string oversizedInvalidPayload(4 * 1024 * 1024, 'x');
    const auto rejected = test::Calculate(*m_taskService, Command("model/acoustic/12", oversizedInvalidPayload));
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, rejected.Code());
    EXPECT_EQ("Worker 并发容量已满", rejected.Message());

    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(TaskServiceTest, StopWaitsForActiveCalculateAndRejectsLaterCalls)
{
    m_runtime.Block();
    std::thread caller([this]() { test::Calculate(*m_taskService, Command("model/acoustic/12", "{}")); });
    ASSERT_TRUE(m_runtime.WaitEntered());
    std::atomic<bool> stopped{false};
    std::thread stopper([&]() {
        m_taskService->Stop();
        stopped.store(true, std::memory_order_release);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(stopped.load(std::memory_order_acquire));
    m_runtime.Release();
    caller.join();
    stopper.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable,
              test::Calculate(*m_taskService, Command("model/acoustic/12", "{}")).Code());
}

TEST_F(TaskServiceTest, AsyncReturnKeepsPermitUntilCompletionTail)
{
    m_runtime.Block();
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    m_taskService->CalculateAsync(Command("model/acoustic/12", "{}"), [&](execution_contract::ExecutionOutcome result) {
        EXPECT_TRUE(result.IsSucceeded());
        entered.set_value();
        released.wait();
    });
    ASSERT_TRUE(m_runtime.WaitEntered());
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable,
              test::Calculate(*m_taskService, Command("model/acoustic/12", "{}")).Code());
    m_runtime.Release();
    entered.get_future().wait();
    m_taskService->Close();
    auto stopped = std::async(std::launch::async, [&] { m_taskService->Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(20)));
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    release.set_value();
    stopped.get();
    EXPECT_EQ(0U, m_taskService->ActiveTaskCount());
}

}  // namespace
}  // namespace dcp

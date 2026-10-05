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

#include "../../support/AsyncExecution.h"
#include "../../support/ExecutionFixture.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Task/TaskService.h"
#include "common/Protocol/ExecutionV3Codec.h"
#include "plugin_runtime_v3.pb.h"

namespace dcp {
namespace {

class FakePluginRuntime final : public dcp::plugin::v3::PluginRuntimeService
{
public:
    void Probe(
        google::protobuf::RpcController*, const dcp::plugin::v3::ProbeRequest*,
        dcp::plugin::v3::ProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_protocol_version(3);
        response->set_instance_id(test::kTestInstanceId);
        response->set_instance_name("测试实例");
        protocol::WriteDescriptor(test::TestDescriptor(), response->mutable_plugin());
    }

    void Execute(
        google::protobuf::RpcController*, const execution::v3::ExecuteRequest* request,
        execution::v3::ExecuteResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_entered = true;
            m_condition.notify_all();
            m_condition.wait(lock, [this]() { return !m_blocked; });
        }
        auto outcome = m_success ? execution_contract::ExecutionOutcome::Succeeded(request->input().data())
                                 : execution_contract::ExecutionOutcome::Failed(
                                       execution_contract::ExecutionCode::kExecutionFailed, "插件拒绝"
                                   );
        protocol::WriteOutcome(
            request->request_id(), test::TestSelection(),
            {"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf}, test::kTestInstanceId,
            std::move(outcome), response
        );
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
        command.descriptor = test::TestDescriptor();
        command.instanceName = "测试实例";
        command.instanceId = test::kTestInstanceId;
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
        {},
        m_directory,
        [&](worker::PluginTarget target, execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline,
            execution_contract::ExecutionDone done) {
            m_client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        }
    };
    std::unique_ptr<TaskService> m_taskService;
};

execution_contract::ExecutionInvocation Command(std::string_view routeKey, std::string payload)
{
    return test::TestInvocation(std::move(payload), routeKey == "model/acoustic/12" ? "test.echo" : "test.missing");
}
worker::TimePoint Deadline()
{
    return worker::TimePoint::clock::now() + std::chrono::seconds(2);
}

TEST_F(TaskServiceTest, CalculatesThroughSelectedPlugin)
{
    const auto result = test::Execute(*m_taskService, Command("model/acoustic/12", R"({"input":1})"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, result.Code());
    EXPECT_EQ(R"({"input":1})", result.ResultData());
}

TEST_F(TaskServiceTest, ForwardsOpaqueInputAndRejectsMissingImplementation)
{
    EXPECT_EQ(
        execution_contract::ExecutionCode::kSucceeded,
        test::Execute(*m_taskService, Command("model/acoustic/12", "[]"), Deadline()).Code()
    );
    EXPECT_EQ(
        execution_contract::ExecutionCode::kNotFound,
        test::Execute(*m_taskService, Command("model/acoustic/99", "{}"), Deadline()).Code()
    );
}

TEST_F(TaskServiceTest, MapsPluginBusinessRejection)
{
    m_runtime.m_success = false;
    const auto result = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kExecutionFailed, result.Code());
}

TEST_F(TaskServiceTest, CapacityGateRejectsConcurrentCalculate)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());

    const auto second = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, second.Code());
    EXPECT_EQ("Worker 未就绪或并发容量已满", second.Message());
    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(TaskServiceTest, AcquiresPermitBeforeDispatchAndInputBufferForwarding)
{
    m_runtime.Block();
    auto first = execution_contract::ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInternal, "未执行");
    std::thread caller([&]() { first = test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());

    // Permit 已耗尽：即使 payload 超大且非法，也必须是容量拒绝而不是解析结果，
    // 证明输入转发前先获取并发容量；平台不解析业务字节
    const std::string oversizedInvalidPayload(4 * 1024 * 1024, 'x');
    const auto rejected =
        test::Execute(*m_taskService, Command("model/acoustic/12", oversizedInvalidPayload), Deadline());
    EXPECT_EQ(execution_contract::ExecutionCode::kUnavailable, rejected.Code());
    EXPECT_EQ("Worker 未就绪或并发容量已满", rejected.Message());

    m_runtime.Release();
    caller.join();
    EXPECT_EQ(execution_contract::ExecutionCode::kSucceeded, first.Code());
}

TEST_F(TaskServiceTest, StopWaitsForActiveCalculateAndRejectsLaterCalls)
{
    m_runtime.Block();
    std::thread caller([this]() { test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()); });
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
    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()).Code()
    );
}

TEST_F(TaskServiceTest, AsyncReturnKeepsPermitUntilCompletionTail)
{
    m_runtime.Block();
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    m_taskService->ExecuteAsync(
        Command("model/acoustic/12", "{}"), Deadline(),
        [&](execution_contract::ExecutionOutcome result) {
            EXPECT_TRUE(result.IsSucceeded());
            entered.set_value();
            released.wait();
        }
    );
    ASSERT_TRUE(m_runtime.WaitEntered());
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    EXPECT_EQ(
        execution_contract::ExecutionCode::kUnavailable,
        test::Execute(*m_taskService, Command("model/acoustic/12", "{}"), Deadline()).Code()
    );
    m_runtime.Release();
    entered.get_future().wait();
    m_taskService->Close();
    auto stopped = std::async(std::launch::async, [&] { m_taskService->Stop(); });
    EXPECT_EQ(std::future_status::timeout, stopped.wait_for(std::chrono::milliseconds(20)));
    EXPECT_EQ(1U, m_taskService->ActiveTaskCount());
    const auto running = m_directory.Find(test::kTestInstanceId);
    EXPECT_TRUE(running);
    if (running) {
        EXPECT_EQ(running->activeInvocations, 1U);
    }
    release.set_value();
    stopped.get();
    EXPECT_EQ(0U, m_taskService->ActiveTaskCount());
    const auto idle = m_directory.Find(test::kTestInstanceId);
    ASSERT_TRUE(idle);
    if (idle) {
        EXPECT_EQ(idle->activeInvocations, 0U);
    }
}

}  // namespace
}  // namespace dcp

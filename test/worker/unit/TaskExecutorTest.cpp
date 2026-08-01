/**
 * @file TaskExecutorTest.cpp
 * @brief TaskExecutor 单元测试
 *
 * 验证模型 B 下插件注册到 TaskExecutor 后的执行路由：
 * - 通过 PluginDirectory 注册插件实例
 * - TaskExecutor 按 route_key 路由到 fake 插件执行
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Identity/Uuid.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginService.h"
#include "Protocol/StructJson.h"
#include "Task/TaskExecutor.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

// 模拟插件进程提供的 PluginRuntimeService
class FakePluginRuntimeService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_protocol_version(request->protocol_version());
        response->set_instance_id(request->expected_instance_id());
        response->set_contract_digest(request->expected_contract_digest());
    }

    void CalculateExecution(google::protobuf::RpcController* cntl,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastRequest.CopyFrom(*request);
        if (onExecute) {
            onExecute();
        }
        if (failExecute) {
            cntl->SetFailed("插件实例执行失败");
            return;
        }
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("fake-result");
    }

    void HealthCheck(google::protobuf::RpcController*, const dcp::plugin::v1::PluginHealthCheckRequest*,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        if (onHealthCheck) {
            onHealthCheck();
        }
        response->mutable_status()->set_code(healthCode);
    }

    void StartExecution(google::protobuf::RpcController*, const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastStartRequest.CopyFrom(*request);
        startExecutionCount.fetch_add(1);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
    }

    void GetExecution(google::protobuf::RpcController*, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastGetRequest.CopyFrom(*request);
        getExecutionCount.fetch_add(1);
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_OK);
        response->set_job_id(request->job_id());
        response->set_state(dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED);
        response->set_progress_percent(100);
        (*response->mutable_result()->mutable_fields())["value"].set_string_value("async-result");
    }

    dcp::plugin::v1::CalculateExecutionRequest lastRequest;
    std::function<void()> onExecute;
    std::function<void()> onHealthCheck;
    bool failExecute = false;
    dcp::v1::OperationCode healthCode = dcp::v1::OPERATION_CODE_OK;
    dcp::plugin::v1::StartExecutionRequest lastStartRequest;
    dcp::plugin::v1::GetExecutionRequest lastGetRequest;
    std::atomic<int> startExecutionCount{0};
    std::atomic<int> getExecutionCount{0};
};

worker::RegisterPluginCommand MakeCommand(const std::string& instanceId, const std::string& endpoint,
                                          std::int64_t pluginId = 1001)
{
    worker::RegisterPluginCommand command;
    command.instanceId = instanceId;
    command.rpcEndpoint = endpoint;
    command.processId = 12345;
    command.protocolVersion = kPluginProtocolVersion;
    command.descriptor.pluginId = pluginId;
    command.descriptor.kind = worker::PluginKind::kHost;
    command.descriptor.contractDigest = "digest-" + std::to_string(pluginId);
    command.descriptor.capabilities = {"calculate"};
    return command;
}

TEST(TaskExecutorConstructionTest, BorrowsPluginServiceWithoutOwningPluginLifecycle)
{
    PluginDirectory directory;
    PluginClient client;
    PluginServiceOptions options;
    options.probeInterval = std::chrono::milliseconds(60000);
    PluginService service(options, directory, client);
    TaskExecutor taskExecutor(service);

    EXPECT_EQ(0U, taskExecutor.ActiveTaskCount());
    EXPECT_EQ(4U, taskExecutor.MaxTaskCount());
}

class TaskExecutorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_fakePlugin = std::make_unique<FakePluginRuntimeService>();
        m_pluginServer = std::make_unique<brpc::Server>();
        ASSERT_EQ(0, m_pluginServer->AddService(m_fakePlugin.get(), brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions opts;
        opts.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_pluginServer->Start("127.0.0.1:0", &opts));
        m_pluginEndpoint = "127.0.0.1:" + std::to_string(m_pluginServer->listen_address().port);

        PluginServiceOptions serviceOptions;
        serviceOptions.probeInterval = std::chrono::milliseconds(60000);
        serviceOptions.failureThreshold = 3;
        serviceOptions.leaseTtlMs = 30000;
        m_directory = std::make_unique<PluginDirectory>();
        m_client = std::make_unique<PluginClient>();
        m_pluginService = std::make_unique<PluginService>(serviceOptions, *m_directory, *m_client);
        m_taskExecutor = std::make_unique<TaskExecutor>(*m_pluginService);
    }

    void TearDown() override
    {
        m_taskExecutor.reset();
        m_pluginService->Stop();
        m_pluginService.reset();
        m_client.reset();
        m_directory.reset();
        m_pluginServer->Stop(0);
        m_pluginServer->Join();
        m_pluginServer.reset();
        m_fakePlugin.reset();
    }

    void RegisterPlugin(const std::string& instanceId, std::int64_t pluginId = 1001)
    {
        auto command = MakeCommand(instanceId, m_pluginEndpoint, pluginId);
        ASSERT_EQ(RegisterStatus::kRegistered, m_directory->Register(command).status);
    }

    std::unique_ptr<FakePluginRuntimeService> m_fakePlugin;
    std::unique_ptr<brpc::Server> m_pluginServer;
    std::string m_pluginEndpoint;
    std::unique_ptr<PluginDirectory> m_directory;
    std::unique_ptr<PluginClient> m_client;
    std::unique_ptr<PluginService> m_pluginService;
    std::unique_ptr<TaskExecutor> m_taskExecutor;
};

TEST_F(TaskExecutorTest, CalculateByRouteUsesRegisteredInstanceId)
{
    const std::string instanceId = GenerateUuidV4();
    RegisterPlugin(instanceId);

    const TaskCalculateResult result = m_taskExecutor->CalculateTask({"host/1001", R"({"key":"value"})"});

    ASSERT_EQ(ResultCode::kOk, result.status.code);
    google::protobuf::Struct resultStruct;
    ASSERT_TRUE(ParseJsonToStruct(result.resultJson, &resultStruct));
    EXPECT_EQ("fake-result", resultStruct.fields().at("value").string_value());
    EXPECT_EQ(instanceId, m_fakePlugin->lastRequest.instance_id());
}

TEST_F(TaskExecutorTest, CalculateReturnsNotFoundForUnknownRoute)
{
    const TaskCalculateResult result = m_taskExecutor->CalculateTask({"host/9999", R"({"key":"value"})"});

    EXPECT_EQ(ResultCode::kNotFound, result.status.code);
    EXPECT_EQ(WorkerExecutionFailureReason::kRejected, result.failureReason);
}

TEST_F(TaskExecutorTest, SyncAndAsyncExecutionsShareOneCapacityLimit)
{
    TaskExecutorOptions executorOptions;
    executorOptions.maxTasks = 1;
    m_taskExecutor = std::make_unique<TaskExecutor>(*m_pluginService, executorOptions);
    RegisterPlugin("capacity-instance");

    std::mutex executionMutex;
    std::condition_variable executionCondition;
    bool calculateEntered = false;
    bool allowCalculateToReturn = false;
    m_fakePlugin->onExecute = [&]() {
        std::unique_lock<std::mutex> lock(executionMutex);
        calculateEntered = true;
        executionCondition.notify_all();
        executionCondition.wait(lock, [&]() { return allowCalculateToReturn; });
    };

    TaskCalculateResult calculateResult;
    std::thread calculateThread([&]() { calculateResult = m_taskExecutor->CalculateTask({"host/1001", "{}"}); });
    {
        std::unique_lock<std::mutex> lock(executionMutex);
        executionCondition.wait(lock, [&]() { return calculateEntered; });
    }

    const TaskStartResult startResult = m_taskExecutor->StartTask({"job-blocked-by-sync-capacity", "host/1001", "{}"});

    EXPECT_EQ(WorkerExecutionFailureReason::kCapacityExhausted, startResult.failureReason);
    EXPECT_EQ(ResultCode::kUnavailable, startResult.status.code);
    EXPECT_EQ(1U, m_taskExecutor->ActiveTaskCount());
    {
        std::lock_guard<std::mutex> lock(executionMutex);
        allowCalculateToReturn = true;
    }
    executionCondition.notify_all();
    calculateThread.join();
    EXPECT_EQ(ResultCode::kOk, calculateResult.status.code);
    EXPECT_EQ(0U, m_taskExecutor->ActiveTaskCount());
}

TEST_F(TaskExecutorTest, UnregisterImmediatelyFailsTaskBoundToInstance)
{
    const std::string instanceId = GenerateUuidV4();
    RegisterPlugin(instanceId);

    const std::string jobId = "job-unregister-bound-instance";
    const TaskStartResult startResult = m_taskExecutor->StartTask({jobId, "host/1001", "{}"});
    ASSERT_EQ(ResultCode::kOk, startResult.status.code);

    ASSERT_TRUE(m_pluginService->Unregister(instanceId));

    const TaskQueryResult getResponse = m_taskExecutor->GetTask({jobId});
    EXPECT_EQ(TaskExecutionState::kFailed, getResponse.state);
    EXPECT_EQ("Plugin 实例已注销", getResponse.errorMessage);
}

TEST_F(TaskExecutorTest, AsyncTaskRemainsBoundToSelectedInstance)
{
    const std::string instanceId = GenerateUuidV4();
    RegisterPlugin(instanceId);

    m_taskExecutor->Start();
    const TaskStartResult startResult = m_taskExecutor->StartTask({"job-fixed-instance", "host/1001", "{}"});
    ASSERT_EQ(ResultCode::kOk, startResult.status.code);

    TaskQueryResult getResponse;
    for (int attempt = 0; attempt < 100; ++attempt) {
        getResponse = m_taskExecutor->GetTask({"job-fixed-instance"});
        if (getResponse.state == TaskExecutionState::kSucceeded) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    m_taskExecutor->Stop();

    ASSERT_EQ(TaskExecutionState::kSucceeded, getResponse.state);
    EXPECT_EQ(1, m_fakePlugin->startExecutionCount.load());
    EXPECT_GT(m_fakePlugin->getExecutionCount.load(), 0);
    EXPECT_EQ(instanceId, m_fakePlugin->lastGetRequest.instance_id());
}

TEST_F(TaskExecutorTest, EvictRemovesInstanceAndFailsBindings)
{
    const std::string instanceId = GenerateUuidV4();
    RegisterPlugin(instanceId);

    std::vector<worker::PluginRemoved> removedEvents;
    m_pluginService->SetRemovedCallback([&removedEvents](const worker::PluginRemoved& removed) {
        removedEvents.push_back(removed);
    });

    auto removed = m_pluginService->Evict(instanceId, m_pluginEndpoint,
                                          worker::PluginRemovalReason::kExecutionQueryFailed);
    ASSERT_TRUE(removed.has_value());
    EXPECT_EQ(0U, m_pluginService->PluginCount());
    ASSERT_EQ(1U, removedEvents.size());
    EXPECT_EQ(worker::PluginRemovalReason::kExecutionQueryFailed, removedEvents.front().reason);
}

TEST_F(TaskExecutorTest, SelectReturnsNulloptWhenNoPlugins)
{
    EXPECT_FALSE(m_pluginService->Select("host/1001").has_value());
}

}  // namespace
}  // namespace dcp

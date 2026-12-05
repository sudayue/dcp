/** @brief 插件 v13 生命周期 RPC 的实例隔离、只读状态与取消验证。 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "../AbiTestFixture.h"
#include "../PluginTestFixture.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/delivery/PluginRuntimeRpc.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/PluginRegistrationTestSupport.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;

class GatedExecutor final
{
public:
    int32_t Execute(const dcp_plugin_call& call, dcp_plugin_buffer& output)
    {
        ++calls;
        entered.set_value();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_changed.wait(lock, [this] { return !m_blocked; });
        return test_fixture::ReturnBytes(output, std::string(View(call.input)));
    }
    void Block() { m_blocked = true; }
    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = false;
        m_changed.notify_all();
    }
    std::atomic<int> calls{0};
    std::promise<void> entered;

private:
    std::mutex m_mutex;
    std::condition_variable m_changed;
    bool m_blocked = false;
};

class PluginRuntimeRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor = test::TestDescriptor();
        ExecutionRuntimeOptions options;
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.instanceId = GenerateUuidV4();
        });
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.execution.author.maxActiveExecutions = 1;
        });
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.execution.maxQueuedTasks = 1;
        });
        dcp::plugin::test_fixture::ConfigureExecution(options, [&](auto& configuration) {
            configuration.execution.executionTimeout = 0ms;
        });
        auto executor = std::make_shared<GatedExecutor>();
        m_executor = executor.get();
        PluginRuntimeOptions runtime;
        runtime.configuration.execution = test_fixture::Configuration(m_descriptor);
        runtime.configuration.instanceId = options.configuration->instanceId;
        runtime.configuration.instanceName = "echo-test-1";
        runtime.configuration.execution.maxLiveSessions = 2;
        runtime.configuration.execution.maxQueuedTasks = 1;
        runtime.configuration.execution.executionTimeout = 0ms;
        runtime.configuration.execution.maxRetainedInputBytes = 128 * 1024 * 1024;
        runtime.shutdown = options.shutdown;
        runtime.authorize = [](const auto&, auto&) { return std::optional<execution_contract::ExecutionOutcome>{}; };
        m_runtime = std::make_unique<PluginRuntime>(
            test_fixture::MakeAbiPlugin(
                m_descriptor, [executor](auto& call, auto& output) { return executor->Execute(call, output); }
            ),
            std::move(runtime)
        );
        m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime, nullptr);
        ASSERT_TRUE(m_rpc->RegisterServices(m_server));
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        brpc::ChannelOptions channel;
        channel.protocol = "baidu_std";
        channel.timeout_ms = 1000;
        channel.max_retry = 0;
        ASSERT_EQ(m_channel.Init(("127.0.0.1:" + std::to_string(m_server.listen_address().port)).c_str(), &channel), 0);
    }
    void TearDown() override
    {
        m_executor->Release();
        m_runtime->RequestStop();
        m_server.Stop(0);
        m_server.Join();
        EXPECT_TRUE(m_runtime->WaitStopped());
        m_rpc.reset();
        m_runtime.reset();
    }
    dcp::execution::CancelExecutionRequest Control(const std::string& taskId) const
    {
        dcp::execution::CancelExecutionRequest request;

        request.set_task_id(taskId);
        request.set_expected_instance_id(m_runtime->InstanceId());
        request.set_reason(dcp::execution::ExecutionError::CANCELLED);
        return request;
    }
    dcp::execution::ExecutionStateResponse Query(const dcp::execution::CancelExecutionRequest& request)
    {
        dcp::execution::QueryExecutionStateRequest query;
        query.set_task_id(request.task_id());
        query.set_expected_instance_id(request.expected_instance_id());
        dcp::execution::ExecutionStateResponse response;
        brpc::Controller controller;
        dcp::execution::ExecutionControlService_Stub stub(&m_channel);
        stub.QueryExecutionState(&controller, &query, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }
    dcp::execution::ExecutionControlResponse Cancel(const dcp::execution::CancelExecutionRequest& request)
    {
        dcp::execution::ExecutionControlResponse response;
        brpc::Controller controller;
        dcp::execution::ExecutionControlService_Stub stub(&m_channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }
    std::string StartLocal()
    {
        execution_contract::ExecutionAssignment metadata;
        metadata.selection = {m_descriptor.contract.release, "echo.copy"};
        const auto task = GenerateUuidV4();
        metadata.binding = {task, task, GenerateUuidV4(), GenerateUuidV4(), m_runtime->InstanceId()};
        metadata.requestId = GenerateUuidV4();
        metadata.selectedOutputEncoding = m_descriptor.contract.operations.front().outputEncoding;

        m_completed = std::make_shared<std::promise<TaskOutcome>>();
        m_result = m_completed->get_future();
        auto prepared = m_runtime->PrepareTask(std::move(metadata), 6, std::chrono::steady_clock::now() + 3s);
        EXPECT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
        if (auto* failure = std::get_if<TaskOutcome>(&prepared)) {
            m_completed->set_value(std::move(*failure));
        } else {
            std::get<std::shared_ptr<PluginRuntime::Task>>(prepared)->Execute(
                payload::Payload("opaque"),
                [completed = m_completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
            );
        }
        return task;
    }
    PluginAdvertisement m_descriptor;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    GatedExecutor* m_executor = nullptr;
    brpc::Server m_server;
    brpc::Channel m_channel;
    std::shared_ptr<std::promise<TaskOutcome>> m_completed;
    std::future<TaskOutcome> m_result;
};

TEST_F(PluginRuntimeRpcTest, LocalSnapshotAndAdvertisementRemainAvailable)
{
    const auto snapshot = m_runtime->Snapshot();
    EXPECT_TRUE(IsValidUuid(m_runtime->InstanceId()));
    EXPECT_EQ(m_runtime->InstanceName(), "echo-test-1");
    EXPECT_EQ(m_runtime->Advertisement().contract, m_descriptor.contract);
    EXPECT_FALSE(snapshot.stopping);
    EXPECT_EQ(snapshot.activity, 0U);
}

TEST_F(PluginRuntimeRpcTest, ControlServiceSeparatesQueryAndCancelFromDelivery)
{
    const auto* service = dcp::execution::ExecutionControlService::descriptor();
    EXPECT_EQ(service->method_count(), 2);
    EXPECT_EQ(service->FindMethodByName("Execute"), nullptr);
    EXPECT_EQ(service->FindMethodByName("ExecuteStream"), nullptr);
    EXPECT_EQ(service->FindMethodByName("Probe"), nullptr);
    EXPECT_NE(service->FindMethodByName("QueryExecutionState"), nullptr);
    EXPECT_NE(service->FindMethodByName("CancelExecution"), nullptr);
    const auto* delivery = dcp::task::PluginExecutionService::descriptor();
    EXPECT_EQ(delivery->method_count(), 1);
    EXPECT_NE(delivery->FindMethodByName("ExecuteTask"), nullptr);
}

TEST_F(PluginRuntimeRpcTest, UnknownInvalidOrStaleTaskCannotChangeCurrentInstance)
{
    const auto emptyTask = Query(Control(""));
    ASSERT_TRUE(emptyTask.has_error());
    EXPECT_EQ(emptyTask.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
    auto emptyInstance = Control(GenerateUuidV4());
    emptyInstance.clear_expected_instance_id();
    EXPECT_EQ(Query(emptyInstance).error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
    EXPECT_FALSE(Cancel(Control("")).accepted());
    EXPECT_FALSE(Cancel(emptyInstance).accepted());
    for (const auto& taskId : {std::string("非法任务标识"), GenerateUuidV4()}) {
        const auto control = Control(taskId);
        const auto unknown = Query(control);
        EXPECT_TRUE(unknown.has_unknown());
        EXPECT_TRUE(unknown.unknown());
        EXPECT_FALSE(Cancel(control).accepted());
    }
    for (const auto& instanceId : {std::string("非法实例标识"), GenerateUuidV4()}) {
        auto control = Control(GenerateUuidV4());
        control.set_expected_instance_id(instanceId);
        const auto stale = Query(control);
        ASSERT_TRUE(stale.has_error());
        EXPECT_EQ(stale.error().code(), dcp::execution::ExecutionError::INSTANCE_MISMATCH);
        EXPECT_EQ(stale.error().fact(), dcp::execution::ExecutionError::MAY_CONTINUE);
        EXPECT_FALSE(Cancel(control).accepted());
    }
    dcp::execution::ExecutionStateResponse missing;
    m_rpc->QueryExecutionState(nullptr, nullptr, &missing, nullptr);
    ASSERT_TRUE(missing.has_error());
    EXPECT_EQ(missing.error().code(), dcp::execution::ExecutionError::INVALID_ARGUMENT);
    dcp::execution::ExecutionControlResponse missingCancel;
    m_rpc->CancelExecution(nullptr, nullptr, &missingCancel, nullptr);
    EXPECT_FALSE(missingCancel.accepted());
    EXPECT_EQ(m_executor->calls.load(), 0);
}

TEST_F(PluginRuntimeRpcTest, QueryAndCancelSeparateBusinessResultFromActualExecutionExit)
{
    m_executor->Block();
    auto entered = m_executor->entered.get_future();
    const auto task = StartLocal();
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    auto control = Control(task);
    auto stale = control;
    stale.set_expected_instance_id(GenerateUuidV4());
    EXPECT_FALSE(Query(stale).has_state());
    EXPECT_FALSE(Cancel(stale).accepted());
    const auto before = Query(control);
    ASSERT_TRUE(before.has_state());
    EXPECT_EQ(before.state().task_id(), task);
    EXPECT_EQ(before.state().phase(), dcp::execution::ExecutionState::ACCEPTED);
    for (const auto& taskId : {std::string{}, std::string("非法任务标识"), GenerateUuidV4()}) {
        EXPECT_FALSE(Cancel(Control(taskId)).accepted());
    }
    for (const auto reason :
         {dcp::execution::ExecutionError::SUCCEEDED, dcp::execution::ExecutionError::EXECUTION_FAILED}) {
        auto invalidReason = control;
        invalidReason.set_reason(reason);
        EXPECT_FALSE(Cancel(invalidReason).accepted());
    }
    auto unknownReason = control;
    const auto* reasonField = unknownReason.GetDescriptor()->FindFieldByName("reason");
    ASSERT_NE(reasonField, nullptr);
    unknownReason.GetReflection()->SetEnumValue(&unknownReason, reasonField, 999);
    EXPECT_FALSE(Cancel(unknownReason).accepted());
    EXPECT_EQ(Query(control).state().phase(), dcp::execution::ExecutionState::ACCEPTED);
    EXPECT_FALSE(Query(control).state().has_stop_reason());
    EXPECT_TRUE(Cancel(control).accepted());
    ASSERT_EQ(m_result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(m_result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(m_runtime->Snapshot().execution.running, 1U);
    const auto cancelled = Query(control);
    ASSERT_TRUE(cancelled.has_state());
    EXPECT_EQ(cancelled.state().stop_reason(), dcp::execution::ExecutionError::CANCELLED);
    m_executor->Release();
    m_runtime->RequestStop();
    ASSERT_TRUE(m_runtime->WaitStopped());
    const auto drained = Query(control);
    ASSERT_TRUE(drained.has_state());
    EXPECT_EQ(drained.state().phase(), dcp::execution::ExecutionState::DRAINED);
}

TEST_F(PluginRuntimeRpcTest, QueryRemainsReadableAfterRuntimeStops)
{
    m_runtime->RequestStop();
    ASSERT_TRUE(m_runtime->WaitStopped());
    EXPECT_TRUE(m_runtime->Snapshot().stopping);
    const auto response = Query(Control(GenerateUuidV4()));
    EXPECT_TRUE(response.has_unknown());
    EXPECT_TRUE(response.unknown());
}
}  // namespace
}  // namespace dcp::plugin

/** @brief 插件 v9 运维 RPC 的实例隔离、只读状态与取消验证。 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "support/ExecutionFixture.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;

class ProbeExecutor final : public PluginExecutor
{
public:
    ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        ++calls;
        entered.set_value();
        std::unique_lock<std::mutex> lock(m_mutex);
        m_changed.wait(lock, [this] { return !m_blocked; });
        return ExecutorOutcome::Succeeded(request.input.Bytes());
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
        ComputeRuntimeOptions options;
        options.instanceId = GenerateUuidV4();
        options.maxRunning = 1;
        options.maxQueued = 1;
        options.executionTimeout = 0ms;
        auto executor = std::make_unique<ProbeExecutor>();
        m_executor = executor.get();
        m_runtime = std::make_unique<PluginRuntime>(
            std::move(executor), options, m_descriptor, "echo-test-1",
            [](execution_contract::ExecutionAuthorization&) {
                return std::optional<execution_contract::ExecutionOutcome>{};
            }
        );
        m_directory = std::filesystem::temp_directory_path() / ("dcp-probe-" + GenerateUuidV4());
        storage::FileStoreOptions files;
        files.directory = m_directory;
        files.minFreeBytes = 0;
        m_streams = std::make_shared<TaskStream>(TaskStreamOptions{std::make_shared<storage::FileStore>(files)});
        m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime, m_streams);
        ASSERT_EQ(m_server.AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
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
        m_streams->Close();
        EXPECT_TRUE(m_streams->WaitDrained(1s));
        m_server.Stop(0);
        m_server.Join();
        EXPECT_TRUE(m_runtime->WaitStopped());
        m_rpc.reset();
        m_runtime.reset();
        m_streams.reset();
        std::filesystem::remove_all(m_directory);
    }
    v9::ProbeResponse Probe()
    {
        v9::ProbeRequest request;
        request.set_protocol_version(9);
        v9::ProbeResponse response;
        brpc::Controller controller;
        v9::PluginRuntimeService_Stub stub(&m_channel);
        stub.Probe(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }
    execution::v9::ExecutionControlRequest Control(const std::string& taskId) const
    {
        execution::v9::ExecutionControlRequest request;
        request.set_protocol_version(9);
        request.set_task_id(taskId);
        request.set_expected_instance_id(m_runtime->InstanceId());
        request.set_reason(execution::v9::ExecutionError::CANCELLED);
        return request;
    }
    execution::v9::ExecutionStateResponse Query(const execution::v9::ExecutionControlRequest& request)
    {
        execution::v9::ExecutionStateResponse response;
        brpc::Controller controller;
        v9::PluginRuntimeService_Stub stub(&m_channel);
        stub.QueryExecutionState(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }
    execution::v9::ExecutionControlResponse Cancel(const execution::v9::ExecutionControlRequest& request)
    {
        execution::v9::ExecutionControlResponse response;
        brpc::Controller controller;
        v9::PluginRuntimeService_Stub stub(&m_channel);
        stub.CancelExecution(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }
    std::string StartLocal()
    {
        execution_contract::ExecutionAuthorization metadata;
        metadata.selection = {m_descriptor.release, "echo.copy"};
        const auto task = GenerateUuidV4();
        metadata.binding = {task, task, GenerateUuidV4(), GenerateUuidV4(), m_runtime->InstanceId()};
        metadata.requestId = GenerateUuidV4();
        metadata.inputBytes = 6;
        metadata.inputEncoding = PayloadEncoding::kProtobuf;
        metadata.remainingTimeoutMs = 3000;
        metadata.maxResultBytes = 1024;
        metadata.requesterInstanceId = metadata.binding.nodeInstanceId;
        m_completed = std::make_shared<std::promise<TaskOutcome>>();
        m_result = m_completed->get_future();
        m_runtime->ExecuteTask(
            std::move(metadata), payload::Payload("opaque"), std::chrono::steady_clock::now() + 3s,
            [completed = m_completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); }
        );
        return task;
    }
    std::filesystem::path m_directory;
    PluginDefinition m_descriptor;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    std::shared_ptr<TaskStream> m_streams;
    ProbeExecutor* m_executor = nullptr;
    brpc::Server m_server;
    brpc::Channel m_channel;
    std::shared_ptr<std::promise<TaskOutcome>> m_completed;
    std::future<TaskOutcome> m_result;
};

TEST_F(PluginRuntimeRpcTest, ProbeReportsExactDescriptorProcessInstanceAndProtocol)
{
    const auto response = Probe();
    EXPECT_EQ(response.protocol_version(), 9);
    EXPECT_EQ(response.instance_id(), m_runtime->InstanceId());
    EXPECT_EQ(response.instance_name(), "echo-test-1");
    std::string error;
    const auto descriptor = protocol::v9::ReadPublication(response.plugin().definition(), error);
    if (!descriptor) {
        FAIL() << error;
        return;
    }
    EXPECT_EQ(descriptor->release, m_descriptor.release);
    EXPECT_EQ(descriptor->operations, m_descriptor.operations);
    EXPECT_FALSE(response.stopping());
    EXPECT_EQ(response.activity(), 0U);
    EXPECT_EQ(response.live_sessions(), 0U);
    EXPECT_EQ(response.task_transfers(), 0U);
    EXPECT_EQ(response.subscription_transfers(), 0U);
    EXPECT_EQ(response.pending_result_confirmations(), 0U);
    EXPECT_FALSE(response.fetching_task());
}

TEST_F(PluginRuntimeRpcTest, ServiceExposesOnlyProbeQueryAndCancel)
{
    const auto* service = v9::PluginRuntimeService::descriptor();
    EXPECT_EQ(service->method_count(), 3);
    EXPECT_EQ(service->FindMethodByName("Execute"), nullptr);
    EXPECT_EQ(service->FindMethodByName("ExecuteStream"), nullptr);
    EXPECT_NE(service->FindMethodByName("Probe"), nullptr);
    EXPECT_NE(service->FindMethodByName("QueryExecutionState"), nullptr);
    EXPECT_NE(service->FindMethodByName("CancelExecution"), nullptr);
}

TEST_F(PluginRuntimeRpcTest, OldProtocolAndUnknownOrStaleTaskCannotChangeCurrentInstance)
{
    v9::ProbeRequest request;
    request.set_protocol_version(8);
    v9::ProbeResponse response;
    brpc::Controller controller;
    v9::PluginRuntimeService_Stub stub(&m_channel);
    stub.Probe(&controller, &request, &response, nullptr);
    EXPECT_TRUE(controller.Failed());
    auto control = Control(GenerateUuidV4());
    EXPECT_FALSE(Query(control).known());
    EXPECT_FALSE(Cancel(control).accepted());
    control.set_protocol_version(8);
    EXPECT_FALSE(Query(control).known());
    EXPECT_FALSE(Cancel(control).accepted());
    control.set_protocol_version(9);
    control.set_expected_instance_id(GenerateUuidV4());
    EXPECT_FALSE(Query(control).known());
    EXPECT_FALSE(Cancel(control).accepted());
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
    EXPECT_FALSE(Query(stale).known());
    EXPECT_FALSE(Cancel(stale).accepted());
    const auto before = Query(control);
    ASSERT_TRUE(before.known());
    EXPECT_EQ(before.state().task_id(), task);
    EXPECT_EQ(before.state().phase(), execution::v9::ExecutionState::ACCEPTED);
    EXPECT_TRUE(Cancel(control).accepted());
    ASSERT_EQ(m_result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(m_result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(Probe().running(), 1U);
    const auto cancelled = Query(control);
    ASSERT_TRUE(cancelled.known());
    EXPECT_EQ(cancelled.state().stop_reason(), execution::v9::ExecutionError::CANCELLED);
    m_executor->Release();
    m_runtime->RequestStop();
    ASSERT_TRUE(m_runtime->WaitStopped());
    const auto drained = Query(control);
    ASSERT_TRUE(drained.known());
    EXPECT_EQ(drained.state().phase(), execution::v9::ExecutionState::DRAINED);
}

TEST_F(PluginRuntimeRpcTest, StoppingProbeAndSingleObservationRemainReadable)
{
    PluginTaskSubscriptionSnapshot subscription;
    subscription.liveTransfers = 3;
    subscription.pendingConfirmations = 1;
    subscription.fetching = true;
    m_rpc->ConfigureObservation({[] { return 2U; }, [subscription] { return subscription; }});
    EXPECT_THROW(m_rpc->ConfigureObservation({}), std::logic_error);
    m_runtime->RequestStop();
    const auto response = Probe();
    EXPECT_TRUE(response.stopping());
    EXPECT_EQ(response.outbound_rpc_tails(), 2U);
    EXPECT_EQ(response.subscription_transfers(), 3U);
    EXPECT_EQ(response.pending_result_confirmations(), 1U);
    EXPECT_TRUE(response.fetching_task());
    EXPECT_EQ(response.instance_id(), m_runtime->InstanceId());
}
}  // namespace
}  // namespace dcp::plugin

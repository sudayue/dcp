#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginInvocationRpc.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class PluginInvocationRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor.release.pluginId = "test.workflow";
        m_descriptor.displayName = "子调用边界测试";
        m_descriptor.release.version = "1.0.0";
        m_descriptor.release.packageDigest.assign(64, 'a');
        m_descriptor.operations = {
            {"run", execution_contract::PayloadEncoding::kJson, execution_contract::PayloadEncoding::kJson,
             PluginOperationKind::kWorkflow}
        };
        ASSERT_TRUE(m_plugins.Start());
        ASSERT_TRUE(
            m_directory
                .RegisterPlugin(test::EnabledRegistration(PluginInstanceAdvertisement{
                    m_pluginId, "127.0.0.1:9999", "测试", {m_descriptor, test::EnabledCapabilities(m_descriptor)}
                }))
                .IsSuccess()
        );
        m_tasks.ConfigureTasks(
            m_nodeId, [this] { return m_controlId; },
            [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_taskId = GenerateUuidV4();
        execution_contract::BoundExecution invocation;
        auto call = Invocation();
        invocation.target = std::move(call.target);
        invocation.request = std::move(call.request);
        invocation.remainingTimeout = call.remainingTimeout;
        invocation.maxResultSize = call.maxResultSize;
        invocation.binding.taskId = m_taskId;
        invocation.binding.rootTaskId = m_taskId;
        invocation.binding.nodeInstanceId = m_nodeId;
        invocation.binding.controlInstanceId = m_controlId;
        invocation.binding.pluginInstanceId = m_pluginId;
        m_metadata = test::Authorization(invocation);
        auto prepared = m_tasks.PrepareTask(m_metadata, std::chrono::steady_clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        m_parentTask = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(m_tasks.PublishTask(m_parentTask));
        auto offered = m_tasks.FetchTask({"127.0.0.1:9999", m_pluginId}, std::chrono::steady_clock::now() + 1s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(m_tasks.ConnectTask(m_taskId, m_pluginId));
        m_metadata.requesterInstanceId = m_pluginId;
        ASSERT_FALSE(m_tasks.ClaimExecution(m_metadata));
    }
    void TearDown() override
    {
        m_tasks.CancelExecution(m_taskId, ExecutionCode::kCancelled);
        m_parentTask.reset();
        // 测试父状态没有算法线程；显式提供真实退出，取消投递不能替代它。
        EXPECT_TRUE(m_tasks.ReportExecutionState({m_taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}));
        EXPECT_TRUE(m_tasks.Stop());
        m_plugins.Stop();
    }
    execution_contract::BoundExecution Invocation()
    {
        execution_contract::BoundExecution invocation;
        invocation.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        invocation.request.requestId = GenerateUuidV4();
        invocation.request.operation = "run";
        invocation.request.inputEncoding = execution_contract::PayloadEncoding::kJson;
        invocation.request.inputData = {};
        invocation.requesterInstanceId = m_pluginId;
        invocation.remainingTimeout = 2000;
        return invocation;
    }
    execution_contract::ChildCallMetadata ChildMetadata() const
    {
        return {
            {{m_descriptor.release.pluginId, "run"}, GenerateUuidV4(), 0, 2000, 1024, PayloadEncoding::kJson},
            m_taskId,
            m_nodeId,
            m_pluginId,
            m_pluginId,
            m_controlId
        };
    }
    TaskOutcome InvokeStream(
        PluginInvocationRpc::PrepareChildStream prepare,
        std::function<void(execution_contract::ChildCallMetadata&)> change = {},
        const std::string& callerInstanceId = {}
    )
    {
        const auto directory = std::filesystem::temp_directory_path() / ("dcp-child-stream-" + GenerateUuidV4());
        storage::FileStoreOptions options;
        options.directory = directory;
        options.minFreeSize = 0;
        auto files = std::make_shared<storage::FileStore>(options);
        TaskStream streams(TaskStreamOptions{files});
        PluginInvocationRpc service(m_tasks, m_nodeId, 1024, {}, std::move(prepare));
        brpc::Server server;
        EXPECT_TRUE(service.RegisterServices(server));
        EXPECT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
        TaskInvocationClient client(
            "127.0.0.1:" + std::to_string(server.listen_address().port), plugin::BindPluginTaskRpc(),
            callerInstanceId.empty() ? m_pluginId : callerInstanceId, 2000
        );
        auto metadata = ChildMetadata();
        if (change) {
            change(metadata);
        }
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        std::atomic<int> callbacks{0};
        client.InvokeTaskAsync(
            std::move(metadata), payload::Payload(std::string{}), std::chrono::steady_clock::now() + 2s, streams, {},
            [completed, &callbacks](TaskOutcome outcome) {
                if (++callbacks == 1) {
                    completed->set_value(std::move(outcome));
                }
            },
            m_nodeId
        );
        EXPECT_EQ(result.wait_for(3s), std::future_status::ready);
        auto outcome = result.get();
        client.Close();
        EXPECT_TRUE(client.WaitDrained(2s));
        streams.Close();
        EXPECT_TRUE(streams.WaitDrained(2s));
        service.CloseStreams();
        EXPECT_TRUE(service.WaitStreamsDrained(2s));
        server.Stop(0);
        server.Join();
        EXPECT_EQ(callbacks, 1);
        std::filesystem::remove_all(directory);
        return outcome;
    }
    PluginDefinition m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_taskId;
    execution_contract::ExecutionAuthorization m_metadata;
    std::shared_ptr<NodeExecutionService::Task> m_parentTask;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{64}, m_plugins};
};

TEST_F(PluginInvocationRpcTest, ExecutionScopeCanBeClaimedOnlyOnce)
{
    auto first = m_metadata;
    EXPECT_TRUE(m_tasks.ClaimExecution(first));
    auto duplicate = m_metadata;
    EXPECT_TRUE(m_tasks.ClaimExecution(duplicate));
}

TEST_F(PluginInvocationRpcTest, StreamPreparationExceptionCompletesTheZeroByteCallerOnce)
{
    const auto outcome = InvokeStream([](auto, auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        throw std::runtime_error("准备子调用异常");
    });
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(outcome.WasNotStarted());
}

TEST_F(PluginInvocationRpcTest, WrongCallerInstanceOrTaskCannotReachStreamPreparation)
{
    std::atomic<int> calls{0};
    const auto prepare = [&calls](auto, auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        ++calls;
        return TaskReport::Failed(ExecutionCode::kInternal, "不应到达准备端口");
    };
    // 正式客户端固定自己的来源身份，伪造实例须从客户端身份发起，不能修改会被覆盖的元数据。
    auto wrongInstance = InvokeStream(prepare, {}, GenerateUuidV4());
    EXPECT_EQ(wrongInstance.Code(), ExecutionCode::kInvalidArgument) << wrongInstance.message;
    EXPECT_TRUE(wrongInstance.WasNotStarted()) << wrongInstance.message;
    EXPECT_EQ(calls, 0) << wrongInstance.message;
    auto wrongTask = InvokeStream(prepare, [](auto& metadata) { metadata.callerTaskId = GenerateUuidV4(); });
    EXPECT_EQ(wrongTask.Code(), ExecutionCode::kInvalidArgument) << wrongTask.message;
    EXPECT_TRUE(wrongTask.WasNotStarted()) << wrongTask.message;
    EXPECT_EQ(calls, 0) << wrongTask.message;
}

TEST_F(PluginInvocationRpcTest, InlineStreamRejectionThenExceptionCannotCompleteTwice)
{
    std::atomic<int> relayReports{0};
    auto outcome =
        InvokeStream([&](auto, TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
            TaskRelay::Dispatch dispatch;
            dispatch.contract = std::move(child);
            dispatch.callbacks.complete = [&](TaskReport) { ++relayReports; };
            dispatch.open = [](TaskRelay::Session& session) -> std::variant<TaskStreamContract, TaskReport> {
                session.RejectHandshake(TaskReport::Failed(ExecutionCode::kUnavailable, "准备关闭中转"));
                throw std::runtime_error("完成后发起尾部异常");
            };
            return dispatch;
        });
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_LE(relayReports, 1);
}

TEST_F(PluginInvocationRpcTest, ChangedSelectionCannotClaimExecution)
{
    const std::vector<std::function<void(execution_contract::ExecutionAuthorization&)>> changes{
        [](auto& invocation) { invocation.requesterInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.nodeInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.controlInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.pluginInstanceId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.binding.rootTaskId = GenerateUuidV4(); },
        [](auto& invocation) { invocation.selection.release.pluginId = "test.other"; },
        [](auto& invocation) { invocation.selection.release.version = "2.0.0"; },
        [](auto& invocation) { invocation.selection.release.packageDigest.assign(64, 'b'); },
        [](auto& invocation) { invocation.selection.operation = "other"; },
        [](auto& invocation) { invocation.inputEncoding = PayloadEncoding::kUnspecified; },
        [](auto& invocation) { invocation.inputEncoding = PayloadEncoding::kProtobuf; },
    };
    for (const auto& change : changes) {
        auto changed = m_metadata;
        change(changed);
        EXPECT_TRUE(m_tasks.ClaimExecution(changed));
    }
    auto unchanged = m_metadata;
    EXPECT_TRUE(m_tasks.ClaimExecution(unchanged));
}

TEST_F(PluginInvocationRpcTest, UnknownWireEncodingCannotClaimExecution)
{
    task::v10::BoundTaskHeader request;
    protocol::v10::WriteStreamAuthorization(m_metadata, m_nodeId, &request);
    auto* call = request.mutable_call();
    const auto* encoding = call->GetDescriptor()->FindFieldByName("input_encoding");
    ASSERT_NE(encoding, nullptr);
    call->GetReflection()->SetEnumValue(call, encoding, 100);
    task::v10::BoundTaskHeader parsed;
    ASSERT_TRUE(parsed.ParseFromString(request.SerializeAsString()));
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    brpc::Controller controller;
    task::v10::BoundTaskResponse response;
    service.ClaimExecution(&controller, &parsed, &response, nullptr);
    EXPECT_FALSE(controller.Failed());
    EXPECT_NE(response.result_case(), task::v10::BoundTaskResponse::kRemainingTimeout);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), execution::v10::ExecutionError::INVALID_ARGUMENT);
}

TEST_F(PluginInvocationRpcTest, ReportFromAnotherPluginCannotChangeKnownTask)
{
    const execution_contract::ExecutionState state{m_taskId, execution_contract::ExecutionPhase::kReturned, {}, {}, {}};
    EXPECT_FALSE(m_tasks.ReportExecutionState(state, GenerateUuidV4()));
    const auto unchanged = m_tasks.QueryExecutionState(m_taskId);
    ASSERT_TRUE(unchanged);
    if (!unchanged) {
        return;
    }
    EXPECT_EQ(unchanged->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_TRUE(m_tasks.ReportExecutionState(state, m_pluginId));
}

TEST(TaskMonitorTest, SlowQueriesVisitRecordsBeyondFirstBatchAndRetryStop)
{
    PluginDirectory directory;
    const auto pluginId = GenerateUuidV4();
    PluginDefinition descriptor;
    descriptor.release.pluginId = "test.monitor";
    descriptor.displayName = "退出收敛测试";
    descriptor.release.version = "1.0.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.limits.maxQueued = 128;
    descriptor.operations = {{"run", PayloadEncoding::kJson, PayloadEncoding::kJson, PluginOperationKind::kWorkflow}};
    ASSERT_TRUE(directory
                    .RegisterPlugin(test::EnabledRegistration(PluginInstanceAdvertisement{
                        pluginId, "127.0.0.1:9998", "测试", {descriptor, test::EnabledCapabilities(descriptor)}
                    }))
                    .IsSuccess());
    std::vector<std::shared_ptr<NodeExecutionService::Task>> calls;
    PluginService plugins({}, directory);
    ASSERT_TRUE(plugins.Start());
    NodeExecutionService tasks({128}, plugins);
    const auto nodeId = GenerateUuidV4();
    const auto controlId = GenerateUuidV4();
    tasks.ConfigureTasks(
        nodeId, [controlId] { return controlId; },
        [](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> { return std::nullopt; }
    );
    std::atomic<bool> drain{false};
    std::atomic<int> cancellations{0};
    std::mutex mutex;
    std::set<std::string> observed;
    tasks.ConfigureLifecycle(
        [&](const node_execution::RuntimeToken&, const std::string& taskId) {
            std::this_thread::sleep_for(2ms);
            {
                std::lock_guard<std::mutex> lock(mutex);
                observed.insert(taskId);
            }
            return std::optional<execution_contract::ExecutionState>{
                {taskId,
                 drain ? execution_contract::ExecutionPhase::kDrained : execution_contract::ExecutionPhase::kAccepted,
                 {},
                 {},
                 {}}
            };
        },
        [&](const node_execution::RuntimeToken&, const std::string&, ExecutionCode) { return ++cancellations > 1; },
        [](const execution_contract::ExecutionState&, const std::string&) { return true; }
    );
    ASSERT_TRUE(tasks.Start());
    for (std::size_t index = 0; index < 65; ++index) {
        const auto rootId = GenerateUuidV4();
        execution_contract::BoundExecution invocation;
        invocation.target = {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest};
        invocation.request = {GenerateUuidV4(), "run", execution_contract::PayloadEncoding::kJson, {}};
        invocation.binding.taskId = std::string{rootId};
        invocation.binding.pluginInstanceId = pluginId;
        invocation.binding.rootTaskId = rootId;
        invocation.binding.controlInstanceId = controlId;
        invocation.binding.nodeInstanceId = nodeId;
        auto metadata = test::Authorization(invocation);
        auto prepared = tasks.PrepareTask(metadata, node_execution::TimePoint::clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(tasks.PublishTask(task));
        auto offered = tasks.FetchTask({"127.0.0.1:9998", pluginId}, node_execution::TimePoint::clock::now() + 1s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(offered));
        ASSERT_TRUE(tasks.ConnectTask(rootId, pluginId));
        metadata.requesterInstanceId = pluginId;
        ASSERT_FALSE(tasks.ClaimExecution(metadata));
        calls.push_back(std::move(task));
    }
    EXPECT_EQ(calls.size(), 65U);
    tasks.Close();
    const auto deadline = node_execution::TimePoint::clock::now() + 2s;
    std::size_t visited = 0;
    while (node_execution::TimePoint::clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(mutex);
            visited = observed.size();
        }
        if (visited == 65 && cancellations.load() > 65) {
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    EXPECT_EQ(visited, 65U);
    EXPECT_GT(cancellations.load(), 65);
    for (auto& task : calls) {
        task->Complete(TaskReport::Failed(ExecutionCode::kStopping, "测试执行已退出"));
        const auto taskId = task->Metadata().binding.taskId;
        EXPECT_TRUE(tasks.ReportExecutionState(
            {taskId, execution_contract::ExecutionPhase::kDrained, ExecutionCode::kStopping, {}, {}}, pluginId
        ));
        task.reset();
    }
    drain = true;
    EXPECT_TRUE(tasks.Stop());
    plugins.Stop();
}

TEST_F(PluginInvocationRpcTest, DeliveryAndNodeStateQueriesReturnExplicitInputAndInstanceErrors)
{
    PluginInvocationRpc delivery(m_tasks, m_nodeId, 1024);
    task::v10::QueryTaskDeliveryRequest request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    task::v10::QueryTaskDeliveryResponse response;
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state(), task::v10::AUTHORIZED);
    request.set_task_id("非法 UUID");
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), execution::v10::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(response.error().fact(), execution::v10::ExecutionError::MAY_CONTINUE);
    request.set_task_id(m_taskId);
    request.set_expected_node_instance_id(GenerateUuidV4());
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error().code(), execution::v10::ExecutionError::INSTANCE_MISMATCH);
    request.set_expected_node_instance_id(m_nodeId);
    request.set_task_id(GenerateUuidV4());
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.state(), task::v10::UNKNOWN);

    NodeExecutionRpc state(m_tasks, m_nodeId, 1024);
    execution::v10::QueryExecutionStateRequest stateRequest;
    stateRequest.set_task_id(m_taskId);
    stateRequest.set_expected_instance_id(m_nodeId);
    execution::v10::ExecutionStateResponse stateResponse;
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_TRUE(stateResponse.has_state());
    stateRequest.set_expected_instance_id(GenerateUuidV4());
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), execution::v10::ExecutionError::INSTANCE_MISMATCH);
    stateRequest.clear_task_id();
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), execution::v10::ExecutionError::INVALID_ARGUMENT);
}

TEST_F(PluginInvocationRpcTest, InvalidChildCancellationIdsNeverReachBusinessPort)
{
    int cancellations = 0;
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024, [&](const std::string&, const std::string&) {
        ++cancellations;
        return true;
    });
    workflow::v10::CancelChildRequest request;
    request.set_caller_task_id(m_taskId);
    request.set_requester_instance_id(m_pluginId);
    request.set_caller_plugin_instance_id(m_pluginId);
    request.set_expected_instance_id(m_nodeId);
    for (const auto& id :
         std::vector<std::string>{"", std::string(129, 'a'), "has space", "a\nb", std::string("a\0b", 3), "非ASCII"}) {
        request.set_child_request_id(id);
        execution::v10::ExecutionControlResponse response;
        static_cast<workflow::v10::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    EXPECT_EQ(cancellations, 0);
    request.set_child_request_id("valid-child");
    execution::v10::ExecutionControlResponse response;
    static_cast<workflow::v10::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.accepted());
    EXPECT_EQ(cancellations, 1);
}

TEST_F(PluginInvocationRpcTest, RegistrationRejectsInvalidAdvertisementsBeforeUpdatingDirectory)
{
    PluginRegistrationRpc service(m_plugins);
    common::v10::PluginInstanceAdvertisement valid;
    protocol::v10::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.2:9200", "登记测试", {m_descriptor, test::EnabledCapabilities(m_descriptor)}},
        &valid
    );
    const auto initialCount = m_plugins.InstanceAdvertisements().size();
    const std::vector<std::function<void(common::v10::PluginInstanceAdvertisement&)>> changes{
        [](auto& request) { request.clear_plugin(); }, [](auto& request) { request.set_instance_id("invalid"); },
        [](auto& request) { request.set_endpoint("invalid"); },
        [](auto& request) { request.set_instance_name("has\nnewline"); },
        [](auto& request) { request.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not.enabled"); }
    };
    for (const auto& change : changes) {
        auto request = valid;
        change(request);
        common::v10::RegisterPluginResponse response;
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount);
    }
    service.SetAllowedEndpointHosts({"192.0.2.1"});
    common::v10::RegisterPluginResponse denied;
    service.RegisterPlugin(nullptr, &valid, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount);
    service.SetAllowedEndpointHosts({});
    common::v10::RegisterPluginResponse accepted;
    service.RegisterPlugin(nullptr, &valid, &accepted, nullptr);
    EXPECT_TRUE(accepted.success()) << accepted.message();
    EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount + 1);
}
}  // namespace
}  // namespace dcp

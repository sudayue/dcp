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

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <google/protobuf/descriptor.pb.h>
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
#include "support/ScopeExit.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
namespace {
std::optional<execution_contract::ExecutionOutcome> Claim(
    NodeExecutionService& tasks, const execution_contract::ExecutionAssignment& assignment
)
{
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    return tasks.ClaimExecution(
        {assignment.binding.taskId, assignment.binding.pluginInstanceId, assignment.binding.nodeInstanceId}, deadline
    );
}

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
            [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
                return std::nullopt;
            }
        );
        ASSERT_TRUE(m_tasks.Start());
        m_taskId = GenerateUuidV4();
        auto invocation = Invocation();
        invocation.assignment.binding.taskId = m_taskId;
        invocation.assignment.binding.rootTaskId = m_taskId;
        invocation.assignment.binding.nodeInstanceId = m_nodeId;
        invocation.assignment.binding.controlInstanceId = m_controlId;
        invocation.assignment.binding.pluginInstanceId = m_pluginId;
        m_metadata = test::Assignment(invocation);
        auto prepared =
            m_tasks.PrepareTask(m_metadata, invocation.input.ByteSize(), std::chrono::steady_clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        m_parentTask = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(m_tasks.BeginDelivery(m_parentTask));

        ASSERT_FALSE(Claim(m_tasks, m_metadata));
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
    dcp::BoundExecution Invocation()
    {
        dcp::BoundExecution invocation;
        invocation.assignment.selection.release = {m_descriptor.release.pluginId, m_descriptor.release.version};
        invocation.assignment.requestId = GenerateUuidV4();
        invocation.assignment.selection.operation = "run";
        invocation.input = payload::Payload(std::string{});

        invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(2000);
        return invocation;
    }
    dcp::TaskStreamChildRequest ChildMetadata() const
    {
        TaskStreamChildRequest child;
        child.request = {GenerateUuidV4(), 0, 1024, 0, std::chrono::steady_clock::now() + 2s};
        child.operation = {m_descriptor.release.pluginId, "run"};
        child.caller = {m_taskId, m_pluginId, m_nodeId};
        child.controlInstanceId = m_controlId;
        return child;
    }
    TaskOutcome InvokeStream(
        PluginInvocationRpc::PrepareChildStream prepare, std::function<void(dcp::TaskStreamChildRequest&)> change = {},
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
        std::unique_ptr<TaskInvocationClient> client;
        test::ScopeExit cleanup([&] {
            if (client) {
                client->Close();
            }
            streams.Close();
            service.CloseStreams();
            server.Stop(0);
            server.Join();
            if (client) {
                test::RequireTestDrain(client->WaitDrained(2s), "子调用协议测试客户端");
            }
            test::RequireTestDrain(streams.WaitDrained(2s), "子调用协议测试来源流");
            test::RequireTestDrain(service.WaitStreamsDrained(2s), "子调用协议测试中转流");
            std::filesystem::remove_all(directory);
        });
        if (!service.RegisterServices(server) || server.Start("127.0.0.1:0", nullptr) != 0) {
            ADD_FAILURE() << "子调用协议测试服务无法启动";
            return TaskOutcome::Failed(ExecutionCode::kInternal, "测试服务启动失败");
        }
        client = std::make_unique<TaskInvocationClient>(
            "127.0.0.1:" + std::to_string(server.listen_address().port), plugin::BindPluginTaskRpc(),
            callerInstanceId.empty() ? m_pluginId : callerInstanceId, 2000
        );
        auto metadata = ChildMetadata();
        if (change) {
            change(metadata);
        }
        auto completed = std::make_shared<std::promise<TaskOutcome>>();
        auto result = completed->get_future();
        auto callbacks = std::make_shared<std::atomic<int>>(0);
        client->InvokeTaskAsync(
            std::move(metadata), payload::Payload(std::string{}), streams, {},
            [completed, callbacks](TaskOutcome outcome) {
                if (++*callbacks == 1) {
                    completed->set_value(std::move(outcome));
                }
            }
        );
        const auto ready = result.wait_for(3s);
        EXPECT_EQ(ready, std::future_status::ready);
        if (ready != std::future_status::ready) {
            return TaskOutcome::Failed(ExecutionCode::kTimeout, "子调用协议测试未收到完成通知");
        }
        auto outcome = result.get();
        cleanup.Run();
        EXPECT_EQ(callbacks->load(), 1);
        return outcome;
    }
    PluginDefinition m_descriptor;
    std::string m_nodeId = GenerateUuidV4();
    std::string m_controlId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    std::string m_taskId;
    execution_contract::ExecutionAssignment m_metadata;
    std::shared_ptr<NodeExecutionService::Task> m_parentTask;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    NodeExecutionService m_tasks{{64}, m_plugins};
};

TEST_F(PluginInvocationRpcTest, ExecutionScopeCanBeClaimedOnlyOnce)
{
    auto first = m_metadata;
    EXPECT_TRUE(Claim(m_tasks, first));
    auto duplicate = m_metadata;
    EXPECT_TRUE(Claim(m_tasks, duplicate));
}

TEST_F(PluginInvocationRpcTest, StreamPreparationExceptionCompletesTheZeroByteCallerOnce)
{
    const auto outcome = InvokeStream([](auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        throw std::runtime_error("准备子调用异常");
    });
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInternal);
    EXPECT_TRUE(outcome.WasNotStarted());
}

TEST_F(PluginInvocationRpcTest, WrongCallerInstanceOrTaskCannotReachStreamPreparation)
{
    std::atomic<int> calls{0};
    const auto prepare = [&calls](auto) -> std::variant<TaskRelay::Dispatch, TaskReport> {
        ++calls;
        return TaskReport::Failed(ExecutionCode::kInternal, "不应到达准备端口");
    };
    // 正式客户端固定自己的来源身份，伪造实例须从客户端身份发起，不能修改会被覆盖的元数据。
    auto wrongInstance = InvokeStream(prepare, {}, GenerateUuidV4());
    EXPECT_EQ(wrongInstance.Code(), ExecutionCode::kInstanceMismatch) << wrongInstance.message;
    EXPECT_TRUE(wrongInstance.WasNotStarted()) << wrongInstance.message;
    EXPECT_EQ(calls, 0) << wrongInstance.message;
    auto wrongTask = InvokeStream(prepare, [](auto& metadata) { metadata.caller.taskId = GenerateUuidV4(); });
    EXPECT_EQ(wrongTask.Code(), ExecutionCode::kInvalidArgument) << wrongTask.message;
    EXPECT_TRUE(wrongTask.WasNotStarted()) << wrongTask.message;
    EXPECT_EQ(calls, 0) << wrongTask.message;
}

TEST_F(PluginInvocationRpcTest, InlineStreamRejectionThenExceptionCannotCompleteTwice)
{
    std::atomic<int> relayReports{0};
    auto outcome = InvokeStream([&](TaskStreamChildRequest child) -> std::variant<TaskRelay::Dispatch, TaskReport> {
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

TEST_F(PluginInvocationRpcTest, InvalidReferenceCannotClaimExecution)
{
    const std::vector<std::function<void(task::v12::TaskReference&)>> changes{
        [](auto& request) { request.clear_task_id(); },
        [](auto& request) { request.set_task_id(GenerateUuidV4()); },
        [](auto& request) { request.set_plugin_instance_id(GenerateUuidV4()); },
        [](auto& request) { request.set_expected_node_instance_id(GenerateUuidV4()); },
    };
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    for (const auto& change : changes) {
        task::v12::TaskReference request;
        request.set_task_id(m_taskId);
        request.set_plugin_instance_id(m_pluginId);
        request.set_expected_node_instance_id(m_nodeId);
        change(request);
        task::v12::BoundTaskResponse response;
        brpc::Controller controller;
        service.ClaimExecution(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed());
        EXPECT_TRUE(response.has_error());
    }
}

TEST_F(PluginInvocationRpcTest, RetiredV11ServiceCannotReachTaskCommands)
{
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024);
    brpc::Server server;
    ASSERT_TRUE(service.RegisterServices(server));
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    google::protobuf::DescriptorPool descriptors(google::protobuf::DescriptorPool::generated_pool());
    google::protobuf::FileDescriptorProto retired;
    retired.set_name("retired_task_test.proto");
    retired.set_package("dcp.task.v11");
    retired.set_syntax("proto3");
    retired.add_dependency("task_execution.proto");
    auto* method = retired.add_service();
    method->set_name("PluginTaskService");
    auto* claim = method->add_method();
    claim->set_name("ClaimExecution");
    claim->set_input_type(".dcp.task.v12.TaskReference");
    claim->set_output_type(".dcp.task.v12.BoundTaskResponse");
    const auto* file = descriptors.BuildFile(retired);
    ASSERT_NE(file, nullptr);
    brpc::Channel channel;
    ASSERT_EQ(channel.Init(("127.0.0.1:" + std::to_string(server.listen_address().port)).c_str(), nullptr), 0);
    task::v12::TaskReference request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    task::v12::BoundTaskResponse response;
    brpc::Controller controller;
    controller.set_timeout_ms(1000);
    controller.set_max_retry(0);
    channel.CallMethod(file->service(0)->method(0), &controller, &request, &response, nullptr);
    EXPECT_TRUE(controller.Failed());
    EXPECT_FALSE(response.has_remaining_timeout());
    EXPECT_EQ(m_tasks.QueryDelivery(m_taskId, m_pluginId), NodeExecutionService::TaskDeliveryState::kAuthorized);
    server.Stop(0);
    server.Join();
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
        [](const execution_contract::ExecutionAssignment&, auto&) -> std::optional<ExecutionOutcome> {
            return std::nullopt;
        }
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
        dcp::BoundExecution invocation;
        invocation.assignment.selection.release = {descriptor.release.pluginId, descriptor.release.version};
        invocation.assignment.requestId = GenerateUuidV4();
        invocation.assignment.selection.operation = "run";
        invocation.input = payload::Payload(std::string{});
        invocation.assignment.binding.taskId = std::string{rootId};
        invocation.assignment.binding.pluginInstanceId = pluginId;
        invocation.assignment.binding.rootTaskId = rootId;
        invocation.assignment.binding.controlInstanceId = controlId;
        invocation.assignment.binding.nodeInstanceId = nodeId;
        auto metadata = test::Assignment(invocation);
        auto prepared =
            tasks.PrepareTask(metadata, invocation.input.ByteSize(), node_execution::TimePoint::clock::now() + 10s);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<NodeExecutionService::Task>>(prepared));
        auto task = std::get<std::shared_ptr<NodeExecutionService::Task>>(std::move(prepared));
        ASSERT_TRUE(tasks.BeginDelivery(task));

        ASSERT_FALSE(Claim(tasks, metadata));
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
    task::v12::QueryTaskDeliveryRequest request;
    request.set_task_id(m_taskId);
    request.set_plugin_instance_id(m_pluginId);
    request.set_expected_node_instance_id(m_nodeId);
    task::v12::QueryTaskDeliveryResponse response;
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_state());
    EXPECT_EQ(response.state(), task::v12::AUTHORIZED);
    request.set_task_id("非法 UUID");
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    ASSERT_TRUE(response.has_error());
    EXPECT_EQ(response.error().code(), execution::v12::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(response.error().fact(), execution::v12::ExecutionError::MAY_CONTINUE);
    request.set_task_id(m_taskId);
    request.set_expected_node_instance_id(GenerateUuidV4());
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.error().code(), execution::v12::ExecutionError::INSTANCE_MISMATCH);
    request.set_expected_node_instance_id(m_nodeId);
    request.set_task_id(GenerateUuidV4());
    response.Clear();
    delivery.QueryTaskDelivery(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.state(), task::v12::UNKNOWN);

    NodeExecutionRpc state(m_tasks, m_nodeId, 1024);
    execution::v12::QueryExecutionStateRequest stateRequest;
    stateRequest.set_task_id(m_taskId);
    stateRequest.set_expected_instance_id(m_nodeId);
    execution::v12::ExecutionStateResponse stateResponse;
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_TRUE(stateResponse.has_state());
    stateRequest.set_expected_instance_id(GenerateUuidV4());
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), execution::v12::ExecutionError::INSTANCE_MISMATCH);
    stateRequest.clear_task_id();
    stateResponse.Clear();
    state.QueryExecutionState(nullptr, &stateRequest, &stateResponse, nullptr);
    EXPECT_EQ(stateResponse.error().code(), execution::v12::ExecutionError::INVALID_ARGUMENT);
}

TEST_F(PluginInvocationRpcTest, InvalidChildCancellationIdsNeverReachBusinessPort)
{
    int cancellations = 0;
    PluginInvocationRpc service(m_tasks, m_nodeId, 1024, [&](const std::string&, const std::string&) {
        ++cancellations;
        return true;
    });
    workflow::v12::CancelChildRequest request;
    request.set_caller_task_id(m_taskId);
    request.set_requester_instance_id(m_pluginId);
    request.set_caller_plugin_instance_id(m_pluginId);
    request.set_expected_instance_id(m_nodeId);
    for (const auto& id : std::vector<std::string>{"", std::string(129, 'a')}) {
        request.set_child_request_id(id);
        execution::v12::ExecutionControlResponse response;
        static_cast<workflow::v12::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.accepted());
    }
    EXPECT_EQ(cancellations, 0);
    request.set_child_request_id("valid-child");
    execution::v12::ExecutionControlResponse response;
    static_cast<workflow::v12::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
    EXPECT_TRUE(response.accepted());
    EXPECT_EQ(cancellations, 1);
    for (const auto& id : std::vector<std::string>{"has space", std::string("a\0b", 3), "关联编号"}) {
        request.set_child_request_id(id);
        response.Clear();
        static_cast<workflow::v12::WorkflowService&>(service).CancelChild(nullptr, &request, &response, nullptr);
        EXPECT_TRUE(response.accepted());
    }
    EXPECT_EQ(cancellations, 4);
}

TEST_F(PluginInvocationRpcTest, RegistrationRejectsInvalidAdvertisementsBeforeUpdatingDirectory)
{
    PluginRegistrationRpc service(m_plugins);
    common::v12::PluginInstanceAdvertisement valid;
    protocol::v12::WriteInstanceAdvertisement(
        {GenerateUuidV4(), "192.0.2.2:9200", "登记测试", {m_descriptor, test::EnabledCapabilities(m_descriptor)}},
        &valid
    );
    const auto initialCount = m_plugins.InstanceAdvertisements().size();
    const std::vector<std::function<void(common::v12::PluginInstanceAdvertisement&)>> changes{
        [](auto& request) { request.clear_plugin(); }, [](auto& request) { request.set_instance_id("invalid"); },
        [](auto& request) { request.set_endpoint("invalid"); },
        [](auto& request) { request.set_instance_name("has\nnewline"); },
        [](auto& request) { request.mutable_plugin()->mutable_enabled_operations(0)->set_operation("not.enabled"); }
    };
    for (const auto& change : changes) {
        auto request = valid;
        change(request);
        common::v12::RegisterPluginResponse response;
        service.RegisterPlugin(nullptr, &request, &response, nullptr);
        EXPECT_FALSE(response.success());
        EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount);
    }
    service.SetAllowedEndpointHosts({"192.0.2.1"});
    common::v12::RegisterPluginResponse denied;
    service.RegisterPlugin(nullptr, &valid, &denied, nullptr);
    EXPECT_FALSE(denied.success());
    EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount);
    service.SetAllowedEndpointHosts({});
    common::v12::RegisterPluginResponse accepted;
    service.RegisterPlugin(nullptr, &valid, &accepted, nullptr);
    EXPECT_TRUE(accepted.success()) << accepted.message();
    EXPECT_EQ(m_plugins.InstanceAdvertisements().size(), initialCount + 1);
}
}  // namespace
}  // namespace dcp
